/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Does the touch reader spin while the panel is idle? touch.c is compiled with -Dioctl=
 * and -Dread= below, otherwise unmodified; only ioctl() (EVIOCGABS) is faked and read()
 * is counted. The device is a FIFO with a writer held open and nothing written:
 * like an idle evdev node opened O_NONBLOCK, read() returns -1/EAGAIN. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "touch.h"

volatile unsigned long g_reads, g_eagain;
int fake_ioctl(int fd, unsigned long req, ...) {
    va_list ap; struct input_absinfo *ai; (void)fd; (void)req;
    va_start(ap, req); ai = va_arg(ap, struct input_absinfo *); va_end(ap);
    memset(ai, 0, sizeof(*ai)); ai->maximum = 4095; return 0;
}
ssize_t fake_read(int fd, void *b, size_t n) {
    long r = syscall(SYS_read, fd, b, n);
    g_reads++;
    if (r < 0 && errno == EAGAIN) g_eagain++;
    return r;
}
static volatile int g_sent, g_last_action = -1; static double g_sent_at;
static double mono(void);
static void sendfn(void *u, float x, float y, int a, int f) { (void)u;(void)x;(void)y;(void)f; g_sent++; g_last_action = a; g_sent_at = mono(); }
static double cpu(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static double mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

/* usage: test FIFO_PATH SECONDS. Prints the idle CPU share, then one tap's latency and touch_stop's. */
int main(int argc, char **argv) {
    const char *fifo = argc > 1 ? argv[1] : "touch.fifo";
    double secs = argc > 2 ? atof(argv[2]) : 3.0, c0, w0, c1, w1;
    unlink(fifo);
    if (mkfifo(fifo, 0600)) { perror("mkfifo"); return 2; }
    c0 = cpu(); w0 = mono();
    if (touch_start(fifo, 1280, 720, 0, 0, 1280, 720, (touch_send_fn)sendfn, NULL)) return 2;
    int w = open(fifo, O_WRONLY);          /* writer present, nothing written: EAGAIN */
    struct timespec s = { (time_t)secs, (long)((secs - (long)secs) * 1e9) };
    nanosleep(&s, NULL);                   /* main thread sleeps: all CPU is the reader */
    c1 = cpu(); w1 = mono();
    printf("touch reader idle %.1f s: cpu=%.2f s (%.0f %% of one thread), read() calls=%lu (EAGAIN %lu), %.0f reads/s\n",
           w1 - w0, c1 - c0, 100 * (c1 - c0) / (w1 - w0), g_reads, g_eagain, g_reads / (w1 - w0));
    {   /* a tap after the idle stretch must still arrive promptly */
        struct input_event ev[4]; double t0;
        memset(ev, 0, sizeof(ev));
        ev[0].type = EV_ABS; ev[0].code = ABS_MT_TRACKING_ID; ev[0].value = 1;
        ev[1].type = EV_ABS; ev[1].code = ABS_MT_POSITION_X; ev[1].value = 2000;
        ev[2].type = EV_ABS; ev[2].code = ABS_MT_POSITION_Y; ev[2].value = 2000;
        ev[3].type = EV_SYN; ev[3].code = SYN_REPORT;
        t0 = mono();
        if (write(w, ev, sizeof(ev)) != (ssize_t)sizeof(ev)) return 3;
        while (!g_sent && mono() - t0 < 1.0) { struct timespec q = {0, 1000000}; nanosleep(&q, NULL); }
        printf("tap: delivered=%d action=%d latency=%.1f ms\n", g_sent, g_last_action, g_sent ? (g_sent_at - t0) * 1e3 : -1.0);
        t0 = mono(); touch_stop();
        printf("touch_stop latency=%.1f ms\n", (mono() - t0) * 1e3);
    }
    close(w); unlink(fifo);
    return 0;
}
