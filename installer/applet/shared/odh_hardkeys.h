/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * hu_hardkeys.h - one rule for physical buttons in every aftermarket screen.
 *
 * Our windows are override-redirect and full-screen, so the factory UI never
 * stacks above them and they never get keyboard focus. When the owner presses
 * a factory button (HOME, a source or map button, SETUP...), the factory acts on
 * it UNDER our window and the screen does not change. Each app must notice the
 * press itself and get out of the way.
 *
 * Classes (codes measured on this car; see the project's key-code notes):
 *   HK_KNOB   console knob: nudges 72/80/75/77, push 82, long push 69, rotation
 *   HK_WHEEL  steering-wheel media/voice: voice 59 (hold phases 74/76), mute 63,
 *             next 64, prev 65; Linux volume/mute codes 113-115
 *   HK_HOME   physical HOME 37
 *   HK_NAV    every other hard key: a factory screen/source button. The face
 *             button codes are not all measured, so "not knob, not wheel" is
 *             the definition, the same rule Space v2 shipped with.
 *
 * Policy: HOME and NAV always leave our screen and do NOT come back to the
 * dashboard (an applet started by AO Drive exits with AD_RC_FACTORY, 20, so the
 * dashboard exits too). KNOB and WHEEL are the app's to use.
 *
 * Two passive sources, never grabbed:
 *   - the MICOM "Hard Keys" / "Dial Encoders" evdev nodes (silent while the
 *     CarPlay frontend holds its event1 grab);
 *   - the CarPlay frontend's run.log, whose keys thread logs every press it sees.
 *
 * Header-only C99 so the dashboard, Space and AirPlay share it without a library.
 * plex_native/hardkeys.py mirrors hk_class(); test_hardkeys.py checks they agree.
 */
#ifndef HU_HARDKEYS_H
#define HU_HARDKEYS_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

enum { HK_NONE = 0, HK_KNOB = 1, HK_WHEEL = 2, HK_NAV = 3, HK_HOME = 4 };

#define AD_RC_FACTORY 20               /* applet exit code: leave to the factory */
#define HK_RUNLOG "/home/meego/genesis_carplay/run.log"
#define HK_MAX_FD 4

/* HK-TABLE-BEGIN (parsed by plex_native/test_hardkeys.py) */
static const int hk_knob_codes[] = { 72, 80, 75, 77, 82, 69 };
static const int hk_wheel_codes[] = { 59, 63, 64, 65, 74, 76, 113, 114, 115 };
static const int hk_home_code = 37;
/* HK-TABLE-END */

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

/* Class of one frontend run.log line (genesis_full/keys.c wording), or HK_NONE. */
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

/* evdev: also read the MICOM nodes; runlog: path or NULL for HK_RUNLOG, "" for none */
static inline void hk_open(hk_watch *w, int evdev, const char *runlog, FILE *log)
{
    int i;
    struct stat st;
    memset(w, 0, sizeof(*w));
    w->logfd = -1;
    for (i = 0; evdev && i < 16 && w->nfd < HK_MAX_FD; i++) {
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
    if (!runlog) runlog = HK_RUNLOG;
    if (*runlog) {
        w->logfd = open(runlog, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (w->logfd >= 0 && fstat(w->logfd, &st) == 0) lseek(w->logfd, st.st_size, SEEK_SET);
        if (log) fprintf(log, "hardkeys: run.log %s\n", w->logfd >= 0 ? "tailing" : "not available");
    }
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

#endif
