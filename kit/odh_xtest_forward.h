/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/*
 * xtest_forward.h - leak-free re-injection of unconsumed input through XTEST.
 *
 * WHY THIS EXISTS (measured on a car):
 *   /dev/input/event1 "LGE IVI MICOM Hard Keys" is the factory's console key
 *   node. X claims it as its core keyboard (90-micom.conf, CoreKeyboard) and a
 *   factory daemon (DHAVN_MOSTManager) also reads it through the
 *   /dev/input/micom/buttons udev symlink. Merely READING the node therefore
 *   leaks every press to the factory: one knob push added our game credit AND
 *   switched the factory to Radio.
 *
 *   EVIOCGRAB is the only whole-device takeover Linux 2.6.37 offers, so the
 *   events we do not consume must be handed back. The uinput relay that was
 *   supposed to do that needs udev + a runtime X hot-add, and it was NOT added
 *   by the installed X server. XTEST
 *   needs none of that: it injects into the RUNNING X server, which every X
 *   consumer (including any factory passive key grab) already listens to.
 *
 * This module is deliberately self-contained: it dlopen()s libXtst.so.6 rather
 * than linking it, so a unit without it simply fails verification and the
 * caller refuses to grab instead of the binary failing to start.
 *
 * KEYCODE TRAP (from the Lead's read-only findings, and the reason for
 * xf_keycode()): XTestFakeKeyEvent takes an X *keycode*, not the raw evdev
 * code. The installed evdev driver maps keycode = evdev_code + 8
 * (xf86-input-evdev EVDEV_KEYCODE_OFFSET). The offset is overridable at runtime
 * (--xtest-keyoffset) and every code is range- and keymap-checked before use.
 */
#ifndef XTEST_FORWARD_H
#define XTEST_FORWARD_H

#include <X11/Xlib.h>
#include <stdio.h>

#define XF_MAX_KC 1024

typedef struct {
    Display *dpy;              /* borrowed, not owned */
    void    *lib;              /* dlopen handle for libXtst */
    int    (*query_ext)(Display *, int *, int *, int *, int *);
    int    (*fake_key)(Display *, unsigned int, int, unsigned long);

    int      have_lib;
    int      have_ext;
    int      ext_major, ext_minor, ext_ev, ext_err;
    int      min_kc, max_kc;
    int      key_offset;       /* evdev code -> X keycode (default 8) */
    int      probe_kc;
    int      rt_press;         /* XQueryKeymap saw our injected press */
    int      rt_release;       /* ... and the release */
    int      verified;         /* 1 = safe to grab: every check passed */

    long     injected;
    long     failed;
    unsigned char held[XF_MAX_KC];   /* forwarded keys currently down in X */

    char     report[1024];     /* human-readable verification transcript */
} xf_t;

/* Open libXtst, query the extension, check that every code in `required` can be
 * mapped, and prove injection with a round-trip probe. The range check runs
 * BEFORE the probe, so a build that cannot give the factory its codes back
 * refuses without injecting anything at all. Returns 0 when xf->verified is 1.
 * Never grabs anything. */
int  xf_init(xf_t *xf, Display *dpy, int key_offset,
             const int *required, int nrequired);

/* Map a raw evdev code to an X keycode, or -1 when it cannot be used safely. */
int  xf_keycode(const xf_t *xf, int evdev_code);

/* Inject one key state change. value follows evdev: 0=up, 1=down, 2=repeat
 * (treated as another down; the server ignores a redundant press). */
int  xf_forward_key(xf_t *xf, int evdev_code, int value);

/* Push a complete stroke for one raw code: before() runs first (used to unmap
 * our window and drop the grabs so the factory's focused/passive-grab client
 * owns the event), then down, sync, up, sync. Used to hand HOME back to the
 * factory on the way out. */
int  xf_stroke(xf_t *xf, int evdev_code, void (*before)(void *), void *ctx);

/* Inject key-up for every key we are still holding down in X. Safe to call
 * repeatedly; without it a kill during a press can leave a key stuck. */
void xf_release_all(xf_t *xf);

/* Print the full verification transcript (for --xtest-selftest). */
void xf_print_report(const xf_t *xf, FILE *f);

/* Print the raw-code -> keycode -> keysym table for the MICOM codes. */
void xf_print_keymap(const xf_t *xf, const int *codes, int n, FILE *f);

const char *xf_keycode_source(void);
void xf_close(xf_t *xf);

#endif /* XTEST_FORWARD_H */
