/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * main.c - OpenDH Manager: window, input and the App Kit lifecycle. Screens are in
 * ui.c, every change goes through backend.c to gdh.
 */
#include <poll.h>
#include <time.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include "odh_app.h"
#include "odh_guard.h"
#include "odh_input.h"
#include "odh_push.h"
#include "ui.h"

#define APP_ID "manager"
#define APP_WINDOW "OpenDH Manager"

static backend be;
static ui screen;
static uint32_t frame[UI_W * UI_H], shown[UI_W * UI_H];

static double monotonic(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* Send only the rows that changed since the last frame. */
static void present(Display *dpy, Window win, GC gc, XImage *img, int all)
{
    int top = 0, bottom = UI_H - 1;
    if (!all) {
        while (top < UI_H && !memcmp(frame + top * UI_W, shown + top * UI_W, UI_W * 4)) top++;
        if (top == UI_H) return;
        while (bottom > top && !memcmp(frame + bottom * UI_W, shown + bottom * UI_W, UI_W * 4))
            bottom--;
    }
    XPutImage(dpy, win, gc, img, 0, top, 0, top, UI_W, (unsigned)(bottom - top + 1));
    XFlush(dpy);
    memcpy(shown + top * UI_W, frame + top * UI_W, (size_t)(bottom - top + 1) * UI_W * 4);
}

static void render(cv *c)
{
    int pass;
    for (pass = 0; pass < 2; pass++) {
        ui_draw(&screen, c);
        if (screen.dirty != 2) break;
    }
    screen.dirty = 0;
}

static void handle_key(const odh_key *k)
{
    int step = 0;
    if (k->cls != HK_KNOB) return;
    if (k->code == 69) { ui_back(&screen); return; }      /* long push is Back */
    if (k->code == 82) { ui_press(&screen); return; }
    if (k->code < 16) step = k->value > 0 ? 1 : (k->value < 0 ? -1 : 0);
    else if (k->code == 72 || k->code == 75) step = -1;
    else if (k->code == 77 || k->code == 80) step = 1;
    if (step && k->code < 16)                             /* a fast spin: every detent */
        for (step = k->value % 64; step; step += step > 0 ? -1 : 1) ui_rotate(&screen, step);
    else if (step)
        ui_rotate(&screen, step);
}

int main(int argc, char **argv)
{
    static odh_app app;
    static odh_guard guard;
    static odh_input in;
    odh_tap tap = {0};
    double presented = -1;
    int shown_scr = -1;                  /* the screen on the glass */
    double shown_at = -1;
    Display *dpy;
    Window win;
    XImage *img;
    GC gc;
    cv canvas;
    int screen_no, expose = 1;
    double next_check = 0;

    /* The installer's health probe: the program and its libraries load here. */
    if (argc > 1 && !strcmp(argv[1], "--selfcheck")) {
        printf("manager %s\n", MANAGER_VERSION);
        return 0;
    }
    if (odh_app_init(&app, APP_ID, ODH_APP_SINGLE | ODH_APP_PDEATHSIG, stdout) != 0)
        return ODH_EXIT_ERROR;
    if (geteuid() == 0) {
        /* gdh refuses to change anything as root, and the Manager must never be root. */
        printf("[odh] %s: refusing to run as root\n", APP_ID);
        odh_app_leave(&app, ODH_LEAVE_ERROR, "root");
        return odh_app_finish(&app);
    }
    XInitThreads();
    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        odh_app_leave(&app, ODH_LEAVE_ERROR, "no X display");
        return odh_app_finish(&app);
    }
    screen_no = DefaultScreen(dpy);
    if (DefaultDepth(dpy, screen_no) < 24) {
        odh_app_leave(&app, ODH_LEAVE_ERROR, "display depth");
        XCloseDisplay(dpy);
        return odh_app_finish(&app);
    }
    if (odh_guard_camera_up(dpy)) {
        odh_app_leave(&app, ODH_LEAVE_CAMERA, "camera up at start");
        XCloseDisplay(dpy);
        return odh_app_finish(&app);
    }
    {
        XSetWindowAttributes swa;
        memset(&swa, 0, sizeof(swa));
        swa.override_redirect = True;
        swa.background_pixel = 0x0B0F14;
        swa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | StructureNotifyMask;
        win = XCreateWindow(dpy, DefaultRootWindow(dpy), 0, 0, UI_W, UI_H, 0, CopyFromParent,
                            InputOutput, CopyFromParent,
                            CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
    }
    XStoreName(dpy, win, APP_WINDOW);
    gc = XCreateGC(dpy, win, 0, NULL);
    XMapRaised(dpy, win);
    XSync(dpy, False);
    img = XCreateImage(dpy, DefaultVisual(dpy, screen_no), (unsigned)DefaultDepth(dpy, screen_no),
                       ZPixmap, 0, (char *)frame, UI_W, UI_H, 32, UI_W * 4);
    if (!img || text_init(dpy, screen_no) != 0) {
        odh_app_leave(&app, ODH_LEAVE_ERROR, "cannot draw");
        XCloseDisplay(dpy);
        return odh_app_finish(&app);
    }
    canvas.px = frame;
    canvas.w = UI_W;
    canvas.h = UI_H;
    odh_guard_init(&guard, dpy, win);
    odh_input_open(&in, APP_ID, stdout);
    in.require_release = 1;

    be_init(&be);
    printf("[odh] %s %s gdh=%s status=%s\n", APP_ID, MANAGER_VERSION, be.gdh, be.status);
    fflush(stdout);
    ui_init(&screen, &be);
    screen.disp_w = DisplayWidth(dpy, screen_no);
    screen.disp_h = DisplayHeight(dpy, screen_no);
    screen.entered = screen.now = monotonic();

    while (!odh_app_should_stop(&app) && !screen.quit) {
        struct pollfd pfd[2];
        odh_key k;
        int nfds = 1, recheck = 0, changed = 0;
        double now = monotonic();
        be_op done;
        static int logged = -1;

        ui_tick(&screen, now);
        if (screen.dirty || expose) {
            double t = monotonic(), drawn;
            render(&canvas);
            drawn = monotonic();
            present(dpy, win, gc, img, expose);
            /* Start the approval guard after the first visible frame, including
             * the second Remove All prompt and a review becoming ready. */
            if ((screen.scr == SC_CONFIRM || screen.scr == SC_REVIEW || screen.scr == SC_RESULT) &&
                presented != screen.entered) {
                XEvent stale;
                XSync(dpy, False);
                while (XCheckWindowEvent(dpy, win, ButtonPressMask | ButtonReleaseMask, &stale)) {}
                tap.armed = 0;
                odh_input_disarm(&in);
                presented = screen.entered = monotonic();
            }
            shown_scr = (int)screen.scr;
            shown_at = screen.entered;
            expose = 0;
            if ((int)screen.scr != logged) {       /* one line per screen, after it is drawn */
                logged = (int)screen.scr;
                printf("[odh] %s screen=%s draw_ms=%d show_ms=%d\n", APP_ID,
                       ui_screen_name(screen.scr), (int)((drawn - t) * 1000),
                       (int)((monotonic() - drawn) * 1000));
                fflush(stdout);
            }
        }

        pfd[0].fd = ConnectionNumber(dpy);
        pfd[0].events = POLLIN;
        pfd[0].revents = 0;
        if (be_fd(&be) >= 0) {
            pfd[1].fd = be_fd(&be);
            pfd[1].events = POLLIN;
            pfd[1].revents = 0;
            nfds = 2;
        }
        if (!XPending(dpy)) (void)poll(pfd, (nfds_t)nfds, 50);
        screen.now = monotonic();

        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (odh_guard_event(&guard, &ev)) recheck = 1;
            if (ev.type == Expose) expose = 1;
            else if ((ev.type == ButtonPress || ev.type == ButtonRelease) && ev.xbutton.button == Button1) {
                if (odh_tap_event(&tap, ev.type == ButtonPress,
                                  !screen.dirty && !recheck && !ui_guarded(&screen),
                                  ev.xbutton.time, ev.xbutton.x, ev.xbutton.y))
                    ui_tap(&screen, tap.x, tap.y);
            }
        }

        done = be_poll(&be, screen.now, &changed);
        if (done != OP_NONE) {
            printf("[odh] %s op=%d outcome=%d\n", APP_ID, (int)done, (int)be.res.outcome);
            fflush(stdout);
            ui_op_done(&screen, done);
        }
        if (changed) screen.dirty = 1;

        /* Drain the burst against the screen it was meant for: turns for as long as that screen
         * is up, one press, and only on what has been drawn. Always honor HOME. */
        {
            int may_press = !screen.dirty && !recheck;
            while (!app.reason && odh_input_poll(&in, &k)) {
                int press = k.code == 82 || k.code == 69;
                if (odh_app_key(&app, k.cls, k.code) || (int)screen.scr != shown_scr ||
                    screen.entered != shown_at || (press && !may_press))
                    continue;
                handle_key(&k);
                if (press) may_press = 0;
            }
        }
        if (screen.dirty || recheck || ui_guarded(&screen)) tap.armed = 0;
        /* A knob held down stays ours through a repaint; only another screen forgets it. */
        if ((int)screen.scr != shown_scr || screen.entered != shown_at || recheck || ui_guarded(&screen))
            odh_input_disarm(&in);
        if (app.reason) break;

        if (recheck || monotonic() >= next_check) {
            char detail[96];
            int v = odh_guard_check(&guard, detail, sizeof(detail));
            next_check = monotonic() + 1.0;
            if (v != ODH_GUARD_OK) {
                odh_app_leave(&app, odh_guard_name(v), detail);
                break;
            }
        }
    }
    if (screen.quit) odh_app_leave(&app, ODH_LEAVE_BACK, "back");

    odh_app_hide(&app, NULL, NULL, dpy, win);   /* HOME answers first, whatever gdh does */

    if (be.op != OP_NONE && be.op != OP_CATALOG && be.op != OP_CHECK && be.op != OP_PREVIEW) {
        printf("[odh] %s: a change is still running and will finish on its own\n", APP_ID);
        fflush(stdout);
        gdh_proc_finish_background(&be.proc);
    }
    be_close(&be);
    odh_input_close(&in);
    text_free();
    img->data = NULL;
    XDestroyImage(img);
    XFreeGC(dpy, gc);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    return odh_app_finish(&app);
}
