/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ss_rules.h - when a screensaver must leave, and how it lives beside CarPlay.
 *
 * The window is override-redirect and full-screen, so the factory screens never stack above
 * it and it never gets keyboard focus. When somebody presses a factory button, the factory
 * acts on it UNDER the window and the picture does not change: the program must notice the
 * press itself and leave. Two passive sources, never grabbed:
 *   - the "Hard Keys" and "Dial Encoders" input devices, silent while the CarPlay frontend
 *     holds its key grab;
 *   - the frontend's run.log, where its key thread writes every press it sees.
 * Volume goes to the vehicle controller in hardware and reaches neither.
 *
 * Classes:
 *   HK_KNOB   console knob: nudges 72/80/75/77, push 82, long push 69, rotation
 *   HK_WHEEL  steering-wheel media and voice: 59 (and 74/76 while held), mute 63,
 *             next 64, previous 65; Linux volume and mute codes 113-115
 *   HK_HOME   the HOME button, 37
 *   HK_NAV    every other key: a factory screen or source button
 *
 * The rest is the reverse-camera and covered-window check and the frontend's request files.
 * The camera check follows a window name. It is not a safety function.
 */
#ifndef SS_RULES_H
#define SS_RULES_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <X11/Xlib.h>

#ifndef SS_TMP                       /* the tests use their own directories */
#define SS_TMP      "/tmp"
#define SS_FRONTEND "/home/meego/genesis_carplay"
#define SS_HOME     "/home/meego/genesis_space"
#endif
#define CP_STATE  SS_TMP "/genesis_carplay_state"
#define CP_HIDE   SS_TMP "/genesis_carplay_hide"
#define CP_SHOW   SS_TMP "/genesis_carplay_show"
#define SS_RUNLOG SS_FRONTEND "/run.log"

/* exit codes a program that starts screensavers can act on */
#define RC_FACTORY  20               /* the factory has the screen: do not come back over it */
#define RC_SETTINGS 30               /* held for HOLD_SECS: show this screensaver's settings  */
#define HOLD_SECS   0.7

enum { HK_NONE = 0, HK_KNOB = 1, HK_WHEEL = 2, HK_NAV = 3, HK_HOME = 4 };

#define HK_MAX_FD 4

/* Key codes as measured on one US car. */
static const int hk_knob_codes[] = { 72, 80, 75, 77, 82, 69 };
static const int hk_wheel_codes[] = { 59, 63, 64, 65, 74, 76, 113, 114, 115 };
static const int hk_home_code = 37;

static inline int hk_class(int code)
{
    size_t i;
    if (code == hk_home_code) return HK_HOME;
    for (i = 0; i < sizeof(hk_knob_codes) / sizeof(hk_knob_codes[0]); i++)
        if (code == hk_knob_codes[i]) return HK_KNOB;
    for (i = 0; i < sizeof(hk_wheel_codes) / sizeof(hk_wheel_codes[0]); i++)
        if (code == hk_wheel_codes[i]) return HK_WHEEL;
    return code > 0 ? HK_NAV : HK_NONE;
}

static inline const char *hk_name(int cls)
{
    switch (cls) {
    case HK_KNOB: return "knob";
    case HK_WHEEL: return "wheel";
    case HK_NAV: return "factory button";
    case HK_HOME: return "HOME";
    default: return "none";
    }
}

/* Class of one line of the frontend's run.log (written by carplay/src/keys.c), or HK_NONE. */
static inline int hk_log_line(const char *l)
{
    const char *k = strstr(l, "[keys] ");
    int code;
    if (!k) return HK_NONE;
    k += 7;
    if (!strncmp(k, "physical HOME", 13)) return HK_HOME;
    if (!strncmp(k, "SIRI button down", 16) || !strncmp(k, "mute ", 5)) return HK_WHEEL;
    if (sscanf(k, "unmapped key code %d", &code) == 1) return hk_class(code);
    if (sscanf(k, "key %d", &code) == 1) {
        /* "key N (native UI in control - forwarded)": raw press the factory got */
        if (strstr(k, "native UI in control")) return hk_class(code);
        /* "key N -> SHOW CARPLAY": CarPlay is coming to the front */
        if (strstr(k, "SHOW CARPLAY")) return HK_NAV;
        /* keymap actions, swallowed voice phases, media commands */
        return hk_class(code) == HK_NAV ? HK_WHEEL : hk_class(code);
    }
    return HK_NONE;
}

typedef struct {
    int fd[HK_MAX_FD], nfd, logfd, len;
    char buf[512];
} hk_watch;

struct hk_input_event { struct timeval tv; unsigned short type, code; int value; };

static inline void hk_open(hk_watch *w, FILE *log)
{
    int i;
    struct stat st;
    memset(w, 0, sizeof(*w));
    w->logfd = -1;
    for (i = 0; i < 16 && w->nfd < HK_MAX_FD; i++) {
        char path[96], name[128];
        FILE *f;
        snprintf(path, sizeof(path), "/sys/class/input/event%d/device/name", i);
        f = fopen(path, "r");
        if (!f) continue;
        name[0] = 0;
        if (!fgets(name, sizeof(name), f)) name[0] = 0;
        fclose(f);
        if (strstr(name, "Hard Keys") || strstr(name, "Dial Encoders")) {
            int fd;
            snprintf(path, sizeof(path), "/dev/input/event%d", i);
            fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (log) fprintf(log, "hardkeys: %s (%.*s) %s\n", path, (int)strcspn(name, "\n"),
                             name, fd >= 0 ? "open" : strerror(errno));
            if (fd >= 0) w->fd[w->nfd++] = fd;
        }
    }
    w->logfd = open(SS_RUNLOG, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (w->logfd >= 0 && fstat(w->logfd, &st) == 0) lseek(w->logfd, st.st_size, SEEK_SET);
    if (log) fprintf(log, "hardkeys: run.log %s\n", w->logfd >= 0 ? "followed" : "not available");
}

/* Highest class pressed since the last call; *code gets its raw code (-1 if none). */
static inline int hk_poll(hk_watch *w, int *code)
{
    int i, best = HK_NONE, best_code = -1;
    for (i = 0; i < w->nfd; i++) {
        struct hk_input_event ev[16];
        ssize_t n;
        while ((n = read(w->fd[i], ev, sizeof(ev))) > 0) {
            int k;
            for (k = 0; k < (int)(n / (ssize_t)sizeof(ev[0])); k++) {
                int c = HK_NONE;
                if (ev[k].type == 1 && ev[k].value == 1) c = hk_class(ev[k].code);  /* EV_KEY press */
                if (ev[k].type == 2 && ev[k].value != 0) c = HK_KNOB;               /* EV_REL turn  */
                if (c > best) { best = c; best_code = ev[k].type == 1 ? ev[k].code : -1; }
            }
        }
    }
    if (w->logfd >= 0) {
        for (;;) {
            ssize_t n = read(w->logfd, w->buf + w->len, sizeof(w->buf) - 1 - (size_t)w->len);
            char *nl;
            if (n <= 0) break;
            w->len += (int)n;
            w->buf[w->len] = 0;
            while ((nl = strchr(w->buf, '\n')) != NULL) {
                int c;
                *nl = 0;
                c = hk_log_line(w->buf);
                if (c > best) {
                    const char *k = strstr(w->buf, "[keys] key ");
                    best = c;
                    best_code = c == HK_HOME ? hk_home_code : (k ? atoi(k + 11) : -1);
                }
                w->len -= (int)(nl + 1 - w->buf);
                memmove(w->buf, nl + 1, (size_t)w->len + 1);
            }
            if (w->len >= (int)sizeof(w->buf) - 1) w->len = 0;          /* overlong line */
        }
    }
    if (code) *code = best_code;
    return best;
}

static inline void hk_close(hk_watch *w)
{
    int i;
    for (i = 0; i < w->nfd; i++) close(w->fd[i]);
    if (w->logfd >= 0) close(w->logfd);
    w->nfd = 0;
    w->logfd = -1;
}

static inline void touch_file(const char *p)
{
    FILE *f = fopen(p, "a");
    if (f) fclose(f);
}

/* Value of "key=" in the CarPlay frontend's state file, or -1. */
static inline int state_flag(const char *key)
{
    char line[128];
    size_t kl = strlen(key);
    int v = -1;
    FILE *f = fopen(CP_STATE, "r");
    if (!f) return -1;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, key, kl) && line[kl] == '=') { v = atoi(line + kl + 1); break; }
    fclose(f);
    return v;
}

/* 0 = ours is on top; 1 = reverse camera is up (anywhere in the stack);
   2 = another viewable window covers a quarter of the panel above ours. */
static inline int stack_check(Display *dpy, Window self, int W, int H, char *who, size_t wl)
{
    Window rr, pr, *kids = NULL;
    unsigned n = 0, i;
    int above = 0, res = 0;
    who[0] = 0;
    if (!XQueryTree(dpy, DefaultRootWindow(dpy), &rr, &pr, &kids, &n)) return 0;
    for (i = 0; i < n && res != 1; i++) {      /* bottom to top */
        XWindowAttributes ka;
        char *nm = NULL;
        long ix, iy;
        if (kids[i] == self) { above = 1; continue; }
        if (!XGetWindowAttributes(dpy, kids[i], &ka) || ka.map_state != IsViewable) continue;
        if (XFetchName(dpy, kids[i], &nm) && nm) {
            if (strstr(nm, "AppCamera")) { res = 1; snprintf(who, wl, "%s", nm); }
            else if (above && res == 0) snprintf(who, wl, "%s", nm);
            XFree(nm);
        }
        if (res == 1 || !above || res == 2) continue;
        ix = (long)(ka.x + ka.width < W ? ka.x + ka.width : W) - (ka.x > 0 ? ka.x : 0);
        iy = (long)(ka.y + ka.height < H ? ka.y + ka.height : H) - (ka.y > 0 ? ka.y : 0);
        if (ix > 0 && iy > 0 && ix * iy * 4 >= (long)W * H) {
            res = 2;
            if (!who[0]) snprintf(who, wl, "0x%lx", (unsigned long)kids[i]);
        } else {
            who[0] = 0;
        }
    }
    if (kids) XFree(kids);
    return res;
}

/* Started by a program that comes back afterwards: SS_APP=1 (a picker) or AO_DRIVE=1 (an apps
   dashboard). Neither is in this repository. */
static inline int ss_launched(void)
{
    const char *a = getenv("SS_APP"), *b = getenv("AO_DRIVE");
    return (a && !strcmp(a, "1")) || (b && !strcmp(b, "1"));
}

/* The picture could not start. Bring CarPlay back if we had just hidden it. */
static inline int ss_fail(int restore_carplay, int rc)
{
    if (restore_carplay) touch_file(CP_SHOW);
    return rc;
}

#endif
