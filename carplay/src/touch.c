/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * touch.c — Genesis factory touchscreen → CPC200 MultiTouch (0x17).
 *
 * Reads the factory touchscreen directly from evdev (/dev/input/event0,
 * "LGE IVI MICOM Touchscreen") with no X11 dependency, converts raw ABS
 * coordinates to the CarPlay display rectangle, normalizes to 0..1, and emits
 * CPC200 MultiTouch messages (action 0=UP, 1=DOWN, 2=MOVE).
 */
#define _POSIX_C_SOURCE 200809L

#include "touch.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int              g_fd = -1;
static pthread_t        g_thread;
static int              g_thread_started = 0;
static volatile int     g_running = 0;
static touch_send_fn    g_send = NULL;
static void            *g_user = NULL;
static unsigned long    g_events = 0;

/* geometry */
static int g_panel_w = 1280, g_panel_h = 1440;
static int g_rx = 0, g_ry = 0, g_rw = 1280, g_rh = 720;

/* axis ranges (probed) */
static int ax_min = 0, ax_max = 1279, ay_min = 0, ay_max = 1439;
static int mx_min = 0, mx_max = 1279, my_min = 0, my_max = 1439;
static int have_mt = 0;

/* current state */
static int cur_raw_x = -1, cur_raw_y = -1;
static int cur_down = 0;
static int sent_down = 0;

static int abs_range(int fd, unsigned code, int *mn, int *mx)
{
    struct input_absinfo ai;
    if (ioctl(fd, EVIOCGABS(code), &ai) < 0) return -1;
    *mn = ai.minimum; *mx = ai.maximum;
    return 0;
}

/* raw -> carplay normalised 0..1 */
static void map_and_send(int action)
{
    float px, py, cx, cy;
    int rx = (have_mt && cur_raw_x >= 0) ? cur_raw_x : cur_raw_x;
    int ry = cur_raw_y;
    int xmin = have_mt ? mx_min : ax_min;
    int xmax = have_mt ? mx_max : ax_max;
    int ymin = have_mt ? my_min : ay_min;
    int ymax = have_mt ? my_max : ay_max;

    if (rx < 0 || ry < 0) return;
    if (xmax <= xmin || ymax <= ymin) return;

    px = (float)(rx - xmin) / (float)(xmax - xmin) * (float)g_panel_w;
    py = (float)(ry - ymin) / (float)(ymax - ymin) * (float)g_panel_h;

    cx = (px - (float)g_rx) / (float)g_rw;
    cy = (py - (float)g_ry) / (float)g_rh;
    if (cx < 0.0f) cx = 0.0f;
    if (cx > 1.0f) cx = 1.0f;
    if (cy < 0.0f) cy = 0.0f;
    if (cy > 1.0f) cy = 1.0f;

    if (g_send) g_send(g_user, cx, cy, action, 0);
    g_events++;
}

static void *reader_thread(void *arg)
{
    struct input_event ev;
    (void)arg;
    while (g_running) {
        ssize_t n = read(g_fd, &ev, sizeof(ev));
        if (n != (ssize_t)sizeof(ev)) {
            if (n < 0 && errno == EAGAIN) {
                /* Idle panel. The node is O_NONBLOCK so touch_stop() can end this
                 * loop; wait in poll() instead of re-reading, which spun one
                 * hardware thread at 100 % for the whole session. */
                struct pollfd pfd;
                pfd.fd = g_fd; pfd.events = POLLIN; pfd.revents = 0;
                poll(&pfd, 1, 100);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) { fprintf(stdout, "[touch] read: %s\n", strerror(errno)); break; }
            continue;
        }
        switch (ev.type) {
        case EV_ABS:
            switch (ev.code) {
            case ABS_MT_POSITION_X: cur_raw_x = ev.value; break;
            case ABS_MT_POSITION_Y: cur_raw_y = ev.value; break;
            case ABS_MT_TRACKING_ID:
                if (ev.value >= 0) cur_down = 1; else cur_down = 0;
                break;
            case ABS_X: if (!have_mt) cur_raw_x = ev.value; break;
            case ABS_Y: if (!have_mt) cur_raw_y = ev.value; break;
            default: break;
            }
            break;
        case EV_KEY:
            if (ev.code == BTN_TOUCH || ev.code == BTN_LEFT)
                cur_down = ev.value ? 1 : 0;
            break;
        case EV_SYN:
            if (ev.code == SYN_REPORT) {
                if (cur_down && !sent_down) { map_and_send(1); sent_down = 1; }
                else if (cur_down && sent_down) { map_and_send(2); }
                else if (!cur_down && sent_down) { map_and_send(0); sent_down = 0; }
            }
            break;
        default: break;
        }
    }
    return NULL;
}

int touch_start(const char *device,
                int panel_w, int panel_h,
                int rect_x, int rect_y, int rect_w, int rect_h,
                touch_send_fn send, void *user)
{
    if (g_fd >= 0 || !device) return -1;

    g_fd = open(device, O_RDONLY | O_NONBLOCK);
    if (g_fd < 0) {
        fprintf(stdout, "[touch] open %s: %s\n", device, strerror(errno));
        return -1;
    }

    g_send = send; g_user = user;
    g_panel_w = panel_w; g_panel_h = panel_h;
    g_rx = rect_x; g_ry = rect_y; g_rw = rect_w; g_rh = rect_h;

    /* probe axis ranges (prefer multitouch axes) */
    if (abs_range(g_fd, ABS_MT_POSITION_X, &mx_min, &mx_max) == 0 &&
        abs_range(g_fd, ABS_MT_POSITION_Y, &my_min, &my_max) == 0) {
        have_mt = 1;
    } else if (abs_range(g_fd, ABS_X, &ax_min, &ax_max) == 0 &&
               abs_range(g_fd, ABS_Y, &ay_min, &ay_max) == 0) {
        have_mt = 0;
    } else {
        fprintf(stdout, "[touch] no absolute axes on %s\n", device);
        close(g_fd); g_fd = -1;
        return -1;
    }

    fprintf(stdout, "[touch] %s  mt=%d  ABS_X=[%d..%d] ABS_Y=[%d..%d]  MT_X=[%d..%d] MT_Y=[%d..%d]\n",
            device, have_mt, ax_min, ax_max, ay_min, ay_max, mx_min, mx_max, my_min, my_max);
    fprintf(stdout, "[touch] panel=%dx%d carplay_rect=%d,%d %dx%d\n",
            g_panel_w, g_panel_h, g_rx, g_ry, g_rw, g_rh);

    g_running = 1;
    if (pthread_create(&g_thread, NULL, reader_thread, NULL) != 0) {
        g_running = 0; close(g_fd); g_fd = -1;
        fprintf(stderr, "[touch] reader worker creation failed\n");
        return -1;
    }
    g_thread_started = 1;
    return 0;
}

void touch_stop(void)
{
    if (g_fd < 0) return;
    g_running = 0;
    if (g_thread_started) { pthread_join(g_thread, NULL); g_thread_started = 0; }
    close(g_fd); g_fd = -1;
}

unsigned long touch_events(void) { return g_events; }
int           touch_active(void) { return g_fd >= 0; }
