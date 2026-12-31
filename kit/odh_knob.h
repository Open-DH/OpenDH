/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/*
 * odh_knob.h - keep the knob's push and nudges for the app that is on screen.
 *
 * Included by odh_guard.c only: odh_guard_init() starts it, so every App Kit app has it
 * without a call of its own.
 *
 * WHY: UIStateManagerDaemon (UISH) holds X's active keyboard grab on the root for good and
 * gives each hard key to the factory screen it thinks is in front. It knows nothing of our
 * windows, so a push meant for our button also pressed the icon selected on the factory
 * HOME underneath (seen: factory FM opening over the Manager). Its grab is on the master
 * keyboard. This one is on the slave devices under it, which the server serves first.
 *
 * WHAT: a small process of its own asks X for the knob's six keys, and no others, on the
 * "Hard Keys" device and on X's XTEST keyboard (the CarPlay frontend passes keys on through
 * that), while our window is on screen. HOME, the source buttons and the wheel are never
 * involved, so nothing here can lose them.
 *
 * For the keys, unlike EVIOCGRAB, this leaves the evdev node alone: DHAVN_MOSTManager,
 * odh_input and the CarPlay frontend keep reading it.
 *
 * ROTATION: X ignores the dial and the factory reads it from evdev, so a turn over our window
 * would move the selection on the factory screen underneath. While the keys are ours and the
 * app is alive and polling odh_input, the helper therefore takes the dial node exclusively
 * (odh_knob_pipe.h says how each of the two processes lets go for the other). Only the dial
 * node: HOME, every hard key and the touchscreen are never grabbed. A turn of any axis other
 * than the knob's gives the node straight back. An app that does not use odh_input (no
 * heartbeat) never has the dial taken for it.
 *
 * It tells the app about each of those keys through a pipe (odh_input reads it), so the app
 * acts on exactly the presses the factory does not get, and also learns of the release.
 *
 * LETTING GO: when our window is unmapped or gone (hide, exit, crash, kill), when a factory
 * screen, the camera or CarPlay covers it (the rule of odh_guard_check; the app may hang and
 * never leave), when a factory pop-up is drawn over part of it (odh_popup.h), or when another
 * OpenDH app becomes the foreground one. The dial alone also goes back when the app is
 * suspended or has not polled for ODH_DIAL_HB_STALE_MS. A key still held down
 * then stays ours up to its release, so the rest of a long push that closed the app does not
 * reach the factory. X drops everything if this process dies.
 *
 * No libXi: the few requests are written out here, so app Makefiles stay as they are.
 */
#ifndef ODH_KNOB_H
#define ODH_KNOB_H

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <X11/Xlibint.h>
#undef min
#undef max
#include "odh_guard.h"
#include "odh_hardkeys.h"
#include "odh_knob_pipe.h"
#include "odh_popup.h"

#define ODH_KNOB_TICK_MS 50
#define ODH_KNOB_MAX_DEV 4
#define ODH_KNOB_LINGER_MS 10000       /* longest wait for a held key after the app is gone */
#define ODH_XI_VERSION 47              /* XI2 minor opcodes */
#define ODH_XI_QUERY 48
#define ODH_XI_GRAB_KEY 54
#define ODH_XI_UNGRAB_KEY 55
#define ODH_XI_SLAVE_KEYBOARD 4
#define ODH_XI_BY_KEYCODE 1
#define ODH_XI_ANY_MODIFIER 0x80000000u
#define ODH_XI_KEYCODE 8               /* X keycode = evdev code + 8 */

typedef struct { CARD8 op, xi; CARD16 length, major, minor; } odh_xi_version_req;
typedef struct { CARD8 op, xi; CARD16 length, device, pad; } odh_xi_query_req;
typedef struct {
    CARD8 op, xi; CARD16 length;
    CARD32 time, window, cursor, keycode;
    CARD16 device, modifiers, mask_len;
    CARD8 type, mode, paired, owner_events; CARD16 pad;
    CARD32 mask, modifier;
} odh_xi_grab_req;
typedef struct {
    CARD8 op, xi; CARD16 length;
    CARD32 window, keycode;
    CARD16 device, modifiers; CARD8 type, pad[3];
    CARD32 modifier;
} odh_xi_ungrab_req;

int odh_knob_fd = -1;                    /* the app's end of the pipe */
int odh_knob_hb_fd = -1;
int odh_knob_dial_fd = -1;               /* shared by app and helper */
static int odh_knob_out = -1;            /* the helper's */
static int odh_knob_hb_in = -1;
static pid_t odh_knob_app;
static int odh_dial_held;
static unsigned char odh_knob_down[256];

static int odh_knob_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int)((unsigned)ts.tv_sec * 1000u + (unsigned)(ts.tv_nsec / 1000000));
}

static void odh_knob_tell(int kind, int code, int value, int ms)
{
    odh_knob_msg m = { kind, code, value, ms };
    if (write(odh_knob_out, &m, sizeof(m)) < 0) { }     /* a hung app: it only misses keys */
}

/* A grabbed key: pass it to the app. X's own repeats of a held key are not news. */
static Bool odh_knob_key(Display *d, XGenericEventCookie *c, xEvent *wire)
{
    const char *e = (const char *)wire;
    CARD16 type;
    CARD32 ms, key;
    (void)d; (void)c;
    memcpy(&type, e + 8, 2);
    memcpy(&ms, e + 12, 4);
    memcpy(&key, e + 16, 4);
    if ((type == KeyPress || type == KeyRelease) && key < 256 &&
        odh_knob_down[key] != (type == KeyPress)) {
        odh_knob_down[key] = type == KeyPress;
        odh_knob_tell(ODH_KNOB_KEY, (int)key - ODH_XI_KEYCODE, type == KeyPress, (int)ms);
    }
    return False;
}

/* Wait for X or the next tick, and take what X sent. 1 when the windows may have changed. */
static int odh_knob_wait(Display *dpy, odh_guard *g)
{
    struct timeval tv = { 0, ODH_KNOB_TICK_MS * 1000 };
    int fd = ConnectionNumber(dpy), moved = 0;
    fd_set fds;
    int top = fd;
    FD_ZERO(&fds);
    FD_SET(fd, &fds);
    if (odh_dial_held) {                 /* wake for a turn */
        FD_SET(odh_knob_dial_fd, &fds);
        if (odh_knob_dial_fd > top) top = odh_knob_dial_fd;
    }
    if (!XPending(dpy)) select(top + 1, &fds, NULL, NULL, &tv);
    while (XPending(dpy)) {
        XEvent ev;
        XNextEvent(dpy, &ev);
        moved |= odh_guard_event(g, &ev);
    }
    return moved;
}

static int odh_knob_error(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }
static int odh_knob_gone(Display *d) { (void)d; _exit(0); }

static void *odh_xi_req(Display *dpy, int op, int minor, int bytes)
{
    odh_xi_query_req *r;                 /* every request starts alike */
    if (dpy->bufptr + bytes > dpy->bufmax) _XFlush(dpy);
    r = (odh_xi_query_req *)(dpy->last_req = dpy->bufptr);
    memset(r, 0, (size_t)bytes);
    r->op = (CARD8)op;
    r->xi = (CARD8)minor;
    r->length = (CARD16)(bytes / 4);
    dpy->bufptr += bytes;
    dpy->request++;
    return r;
}

static int odh_xi_ready(Display *dpy, int op)
{
    xReply rep;
    odh_xi_version_req *r;
    int ok;
    LockDisplay(dpy);
    r = odh_xi_req(dpy, op, ODH_XI_VERSION, sizeof(*r));
    r->major = 2;
    ok = _XReply(dpy, &rep, 0, xTrue);
    UnlockDisplay(dpy);
    SyncHandle();
    return ok && *(CARD16 *)((char *)&rep + 8) >= 2;
}

/* The ids of the slave keyboards the knob's keys come from. 0 without a "Hard Keys" one. */
static int odh_xi_devices(Display *dpy, int op, int *out)
{
    xReply rep;
    char *data = NULL;
    size_t size = 0, at = 0;
    int count = 0, n = 0, hard = 0;
    LockDisplay(dpy);
    odh_xi_req(dpy, op, ODH_XI_QUERY, sizeof(odh_xi_query_req));
    if (_XReply(dpy, &rep, 0, xFalse)) {
        size = (size_t)rep.generic.length * 4;
        count = *(CARD16 *)((char *)&rep + 8);
        data = malloc(size + 1);
        if (data) _XRead(dpy, data, (long)size);
        else _XEatData(dpy, size);
    }
    UnlockDisplay(dpy);
    SyncHandle();
    while (data && count-- > 0 && at + 12 <= size) {
        CARD16 h[5];                      /* id, use, attachment, classes, name length */
        char name[96];
        size_t len;
        int c;
        memcpy(h, data + at, sizeof(h));
        at += 12;
        if (at + h[4] > size) break;
        len = h[4] < sizeof(name) - 1 ? h[4] : sizeof(name) - 1;
        memcpy(name, data + at, len);
        name[len] = 0;
        at += (h[4] + 3u) & ~3u;
        for (c = 0; c < h[3] && at + 4 <= size; c++) {
            CARD16 words;
            memcpy(&words, data + at + 2, 2);
            if (!words) { at = size; break; }
            at += words * 4u;
        }
        if (h[1] != ODH_XI_SLAVE_KEYBOARD || n >= ODH_KNOB_MAX_DEV) continue;
        if (strstr(name, "Hard Keys")) hard = 1;
        else if (!strstr(name, "XTEST keyboard")) continue;
        out[n++] = h[0];
    }
    free(data);
    return hard ? n : 0;
}

/* 1 when the key is ours: the reply lists the modifiers that failed. */
static int odh_xi_grab_key(Display *dpy, int op, int device, int keycode)
{
    xReply rep;
    odh_xi_grab_req *r;
    int ok;
    LockDisplay(dpy);
    r = odh_xi_req(dpy, op, ODH_XI_GRAB_KEY, sizeof(*r));
    r->window = (CARD32)DefaultRootWindow(dpy);
    r->keycode = (CARD32)keycode;
    r->device = (CARD16)device;
    r->modifiers = r->mask_len = 1;
    r->type = ODH_XI_BY_KEYCODE;
    r->mode = r->paired = GrabModeAsync;
    r->mask = 1u << KeyPress | 1u << KeyRelease;
    r->modifier = ODH_XI_ANY_MODIFIER;
    ok = _XReply(dpy, &rep, 0, xFalse);
    if (ok) {
        if (rep.generic.length) _XEatData(dpy, rep.generic.length * 4u);
        ok = *(CARD16 *)((char *)&rep + 8) == 0;
    }
    UnlockDisplay(dpy);
    SyncHandle();
    return ok;
}

static void odh_xi_ungrab_key(Display *dpy, int op, int device, int keycode)
{
    odh_xi_ungrab_req *r;
    LockDisplay(dpy);
    r = odh_xi_req(dpy, op, ODH_XI_UNGRAB_KEY, sizeof(*r));
    r->window = (CARD32)DefaultRootWindow(dpy);
    r->keycode = (CARD32)keycode;
    r->device = (CARD16)device;
    r->modifiers = 1;
    r->type = ODH_XI_BY_KEYCODE;
    r->modifier = ODH_XI_ANY_MODIFIER;
    UnlockDisplay(dpy);
    SyncHandle();
}

static void odh_knob_fg(char *out, size_t n)
{
    FILE *f = fopen("/tmp/opendh/foreground", "r");
    out[0] = 0;
    if (!f) return;
    if (!fgets(out, (int)n, f)) out[0] = 0;
    fclose(f);
    out[strcspn(out, " \r\n")] = 0;
}

/* Suspended (SIGSTOP, a debugger): it cannot act on anything it holds. */
static int odh_knob_stopped(pid_t pid)
{
    char path[32], buf[128], *p;
    FILE *f;
    size_t n;
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    f = fopen(path, "r");
    if (!f) return 1;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    p = strrchr(buf, ')');
    return !p || p[1] != ' ' || p[2] == 'T' || p[2] == 't' || p[2] == 'Z' || p[2] == 'X';
}

/* The node name may differ in number, never in this. */
static int odh_knob_dial_open(void)
{
    int i;
    for (i = 0; i < 16; i++) {
        char path[64], name[96];
        FILE *f;
        snprintf(path, sizeof(path), "/sys/class/input/event%d/device/name", i);
        f = fopen(path, "r");
        if (!f) continue;
        if (!fgets(name, sizeof(name), f)) name[0] = 0;
        fclose(f);
        if (!strstr(name, ODH_KEYS_DIAL_DEVICE_NAME)) continue;
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        return open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    }
    return -1;
}

static void odh_dial_set(int on)
{
    struct hk_input_event ev[16];
    if (on == odh_dial_held) return;
    if (on) while (read(odh_knob_dial_fd, ev, sizeof(ev)) > 0) ;    /* the factory had those */
    if (ioctl(odh_knob_dial_fd, ODH_EVIOCGRAB, on) != 0 && on) return;   /* someone else has it */
    odh_dial_held = on;
    printf("[odh] knob: dial %s\n", on ? "ours" : "back to the factory");
    fflush(stdout);
}

/* Asking again for a grab we still have fails, and the turns waiting are then ours. When it
 * succeeds the app had given the dial back, so the factory saw them: drop them. */
static void odh_dial_reclaim(void)
{
    struct hk_input_event ev[16];
    if (!odh_dial_held || ioctl(odh_knob_dial_fd, ODH_EVIOCGRAB, 1) != 0) return;
    while (read(odh_knob_dial_fd, ev, sizeof(ev)) > 0) ;
}

/* Pass on turns while the dial is ours. 1 when some other encoder on the node moved. */
static int odh_dial_read(void)
{
    struct hk_input_event ev[16];
    ssize_t n;
    int i, turns = 0, other = 0;
    while ((n = read(odh_knob_dial_fd, ev, sizeof(ev))) > 0)
        for (i = 0; i < (int)(n / (ssize_t)sizeof(ev[0])); i++) {
            if (ev[i].type != 2 || !ev[i].value) continue;           /* EV_REL */
            if (ev[i].code == 1) turns += ev[i].value;               /* REL_Y, the knob */
            else other = 1;
        }
    if (odh_dial_held && turns) odh_knob_tell(ODH_KNOB_TURN, 1, turns, odh_knob_ms());
    return odh_dial_held && other;
}

static void odh_knob_run(const char *display, Window own)
{
    const int keys = (int)(sizeof(hk_knob_codes) / sizeof(hk_knob_codes[0]));
    char mine[64], now[64];
    int op, ev, er, n = 0, held = 0, told = -1, refused = 0, i, dev[ODH_KNOB_MAX_DEV];
    int verdict = ODH_GUARD_OK, moved = 1, checked = 0, popup = 0;
    int beat = 0, looped = 0, reported = 0, yield = 0, had_dial = 0;
    odh_guard g;
    Display *dpy = XOpenDisplay(display);

    if (!dpy) return;
    XSetErrorHandler(odh_knob_error);
    XSetIOErrorHandler(odh_knob_gone);
    odh_knob_fg(mine, sizeof(mine));
    if (XQueryExtension(dpy, "XInputExtension", &op, &ev, &er) && odh_xi_ready(dpy, op))
        n = odh_xi_devices(dpy, op, dev);
    if (!n) {
        printf("[odh] knob: no hard-key device in X; the factory sees pushes too\n");
        fflush(stdout);
        return;
    }
    XESetWireToEventCookie(dpy, op, odh_knob_key);
    memset(&g, 0, sizeof(g));
    g.dpy = dpy;
    g.own = own;
    XSelectInput(dpy, DefaultRootWindow(dpy), SubstructureNotifyMask);

    for (;;) {
        XWindowAttributes a;
        int alive = XGetWindowAttributes(dpy, own, &a) != 0, want, got = 0, ms = odh_knob_ms();
        char bytes[64];

        /* We were held up ourselves: the app may have taken the dial back meanwhile. */
        if (looped && ms - looped > 800) odh_dial_reclaim();
        looped = ms;
        while (odh_knob_hb_in >= 0 && read(odh_knob_hb_in, bytes, sizeof(bytes)) > 0) beat = ms ? ms : 1;

        odh_knob_fg(now, sizeof(now));
        if (!mine[0]) strcpy(mine, now);        /* a launcher that names the app after starting it */
        if (moved || odh_knob_ms() - checked >= 1000) {
            verdict = odh_guard_check(&g, NULL, 0);
            popup = odh_popup_above(dpy, own);
            checked = odh_knob_ms();
        }
        want = alive && a.map_state == IsViewable && (!now[0] || !strcmp(now, mine)) &&
               verdict != ODH_GUARD_COVERED && verdict != ODH_GUARD_CAMERA && !popup;
        if (!want) refused = 0;
        if (want != held) {
            for (i = 0; want && i < n * keys; i++)
                got += odh_xi_grab_key(dpy, op, dev[i / keys], hk_knob_codes[i % keys] + ODH_XI_KEYCODE);
            if (want && got < n * keys) {      /* another OpenDH app has not let go yet */
                if (!refused++) printf("[odh] knob: waiting for another app to let go\n");
                want = 0;
            }
            for (i = 0; !want && i < n * keys; i++)
                odh_xi_ungrab_key(dpy, op, dev[i / keys], hk_knob_codes[i % keys] + ODH_XI_KEYCODE);
            XSync(dpy, False);
            if (want != held) {
                held = want;
                refused = 0;
                printf("[odh] knob: %s\n", held ? "ours" : "back to the factory");
            }
            fflush(stdout);
        }
        i = held ? ODH_KNOB_OURS : popup ? ODH_KNOB_YIELD : refused ? ODH_KNOB_REFUSED : ODH_KNOB_IDLE;
        if (i != told) odh_knob_tell(ODH_KNOB_STATE, told = i, 0, 0);
        if (odh_knob_dial_fd >= 0) {
            /* With a key publisher in front the app takes the dial from its socket. */
            want = held && beat && ms - beat < ODH_DIAL_HB_STALE_MS && ms >= yield &&
                   !odh_knob_stopped(odh_knob_app) && access(ODH_PATHS_KEY_SOCKET, F_OK) != 0;
            odh_dial_set(want);
            if (odh_dial_read()) {
                odh_dial_set(0);
                yield = ms + ODH_DIAL_YIELD_MS;
            }
            if (odh_dial_held != had_dial || ms - reported >= ODH_DIAL_TICK_MS) {
                had_dial = odh_dial_held;
                reported = ms;
                odh_knob_tell(ODH_KNOB_DIAL, odh_dial_held, 0, ms);
            }
        }
        if (!alive) break;
        moved = odh_knob_wait(dpy, &g);
    }
    if (odh_knob_dial_fd >= 0) odh_dial_set(0);
    checked = odh_knob_ms();
    while (memchr(odh_knob_down, 1, sizeof(odh_knob_down)) && odh_knob_ms() - checked < ODH_KNOB_LINGER_MS)
        odh_knob_wait(dpy, &g);
}

static void odh_knob_start(Display *dpy, Window own)
{
    static const int quiet[] = { SIGTERM, SIGINT, SIGHUP, SIGPIPE };
    pid_t pid;
    int i, p[2], hb[2] = { -1, -1 };

    XSync(dpy, False);                    /* the window must exist for another client */
    fflush(NULL);
    if (pipe(p) != 0) return;
    if (odh_knob_dial_fd < 0) odh_knob_dial_fd = odh_knob_dial_open();
    if (odh_knob_dial_fd >= 0 && pipe(hb) == 0) {
        fcntl(hb[0], F_SETFL, O_NONBLOCK);
        fcntl(hb[1], F_SETFL, O_NONBLOCK);
        fcntl(hb[1], F_SETFD, FD_CLOEXEC);
    }
    odh_knob_app = getpid();
    pid = fork();
    if (pid != 0) {
        close(p[1]);
        if (hb[0] >= 0) close(hb[0]);
        if (odh_knob_hb_fd >= 0) close(odh_knob_hb_fd);
        odh_knob_hb_fd = hb[1];
        fcntl(p[0], F_SETFD, FD_CLOEXEC);
        fcntl(p[0], F_SETFL, O_NONBLOCK);
        if (odh_knob_fd >= 0) close(odh_knob_fd);
        odh_knob_fd = p[0];
        while (pid > 0 && waitpid(pid, NULL, 0) < 0 && errno == EINTR) ;
        return;
    }
    if (fork() != 0) _exit(0);            /* the app must never have to wait for us */
    for (i = 0; i < (int)(sizeof(quiet) / sizeof(quiet[0])); i++) signal(quiet[i], SIG_IGN);
    {
        /* Out of the way first: the three we keep may sit on each other's final numbers. */
        int out = fcntl(p[1], F_DUPFD, 16);
        int dial = odh_knob_dial_fd >= 0 ? fcntl(odh_knob_dial_fd, F_DUPFD, 16) : -1;
        int heart = hb[0] >= 0 ? fcntl(hb[0], F_DUPFD, 16) : -1;
        odh_knob_out = dup2(out, 3) == 3 ? 3 : -1;
        odh_knob_dial_fd = dial >= 0 && dup2(dial, 4) == 4 ? 4 : -1;
        odh_knob_hb_in = heart >= 0 && dup2(heart, 5) == 5 ? 5 : -1;
        if (odh_knob_hb_in < 0) odh_knob_dial_fd = -1;
    }
    for (i = 6; i < 1024; i++) close(i);  /* the app's lock, sockets and X connection */
    if (odh_knob_dial_fd != 4) close(4);
    if (odh_knob_hb_in != 5) close(5);
    fcntl(odh_knob_out, F_SETFL, O_NONBLOCK);
    prctl(PR_SET_NAME, "odh-knob", 0, 0, 0);
    /* Our own command line too: whoever looks for the app by it must find one process. */
    i = (int)strlen(program_invocation_name);
    memset(program_invocation_name, 0, (size_t)i);
    memcpy(program_invocation_name, "odh-knob", i < 8 ? (size_t)i : 8);
    odh_knob_run(DisplayString(dpy), own);
    _exit(0);
}

#endif
