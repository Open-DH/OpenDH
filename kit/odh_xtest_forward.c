/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/*
 * xtest_forward.c - XTEST re-injection of unconsumed console events.
 * See xtest_forward.h for the design rationale.
 */
#define _GNU_SOURCE

#include "odh_xtest_forward.h"

#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <dlfcn.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The staged headers carry no XTest.h; the ABI is two stable Xlib-style calls. */
typedef int (*xtst_query_fn)(Display *, int *, int *, int *, int *);
typedef int (*xtst_fake_key_fn)(Display *, unsigned int, int, unsigned long);

static void xf_log(xf_t *xf, const char *fmt, ...)
{
    size_t used = strlen(xf->report);
    va_list ap;
    if (used >= sizeof xf->report - 2) return;
    va_start(ap, fmt);
    vsnprintf(xf->report + used, sizeof xf->report - used, fmt, ap);
    va_end(ap);
}

static const char *ks_name(Display *dpy, int kc, int index)
{
    /* XGetKeyboardMapping rather than the deprecated XKeycodeToKeysym: the
     * target headers mark the latter -Wdeprecated and this build is kept
     * warning-free. */
    int nsyms = 0;
    KeySym *map = XGetKeyboardMapping(dpy, (KeyCode)kc, 1, &nsyms);
    KeySym ks = NoSymbol;
    const char *n;
    if (map) {
        if (index >= 0 && index < nsyms) ks = map[index];
        XFree(map);
    }
    if (ks == NoSymbol) return "NoSymbol";
    n = XKeysymToString(ks);
    return n ? n : "?";
}

/* Prefer a keycode that no real device can produce (all keysyms NoSymbol), so
 * the round-trip probe cannot trigger a factory shortcut. */
static int pick_probe_keycode(xf_t *xf)
{
    int kc, step;
    for (step = 0; step < 64; step++) {
        kc = xf->max_kc - step;
        if (kc < xf->min_kc) break;
        {
            int nsyms = 0, i, all_none = 1;
            KeySym *map = XGetKeyboardMapping(xf->dpy, (KeyCode)kc, 1, &nsyms);
            if (map) {
                for (i = 0; i < nsyms; i++)
                    if (map[i] != NoSymbol) all_none = 0;
                XFree(map);
            }
            if (all_none) return kc;
        }
    }
    return xf->max_kc >= xf->min_kc ? xf->max_kc : -1;
}

static int key_down(Display *dpy, int kc)
{
    char keys[32];
    if (kc < 0 || kc > 255) return -1;
    memset(keys, 0, sizeof keys);
    XQueryKeymap(dpy, keys);
    return (keys[kc / 8] >> (kc % 8)) & 1;
}

/* The MICOM codes this frontend knows about must all be injectable, otherwise
 * the factory would silently lose keys it uses today. This runs BEFORE the
 * injection probe so a refusal never injects anything. */
static int require_codes(xf_t *xf, const int *codes, int n)
{
    int i, bad = 0;
    for (i = 0; i < n; i++) {
        int kc = xf_keycode(xf, codes[i]);
        if (kc < 0) {
            xf_log(xf, "  raw %d -> keycode OUT OF RANGE (%d..%d with offset %d)\n",
                   codes[i], xf->min_kc, xf->max_kc, xf->key_offset);
            bad++;
        }
    }
    if (bad) {
        xf_log(xf, "%d code(s) cannot be injected -> grab REFUSED before any "
                   "injection (the factory would lose them while we hold the node)\n",
               bad);
        return -1;
    }
    xf_log(xf, "all %d known MICOM codes map to an in-range keycode\n", n);
    return 0;
}

int xf_init(xf_t *xf, Display *dpy, int key_offset,
            const int *required, int nrequired)
{
    xtst_query_fn query;
    xtst_fake_key_fn fake;
    int was_down;

    memset(xf, 0, sizeof *xf);
    xf->dpy = dpy;
    xf->key_offset = (key_offset > 0) ? key_offset : 8;
    xf->probe_kc = -1;
    xf->min_kc = 8;
    xf->max_kc = 255;

    if (!dpy) {
        xf_log(xf, "no X display -> XTEST cannot be verified\n");
        return -1;
    }

    xf->lib = dlopen("libXtst.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!xf->lib) {
        xf_log(xf, "dlopen(libXtst.so.6) failed: %s\n", dlerror());
        return -1;
    }
    query = (xtst_query_fn)dlsym(xf->lib, "XTestQueryExtension");
    fake  = (xtst_fake_key_fn)dlsym(xf->lib, "XTestFakeKeyEvent");
    if (!query || !fake) {
        xf_log(xf, "libXtst loaded but XTestQueryExtension/XTestFakeKeyEvent "
                   "missing -> refusing\n");
        /* DELIBERATELY no dlclose() - see xf_close(). Xlib keeps the XTEST
         * extension's display state (and its close hook) resident once the
         * extension has been initialised, so unloading libXtst here can crash
         * teardown in a later revision even though these symbols were never
         * called. The handle stays loaded for the process lifetime. */
        return -1;
    }
    xf->query_ext = query;
    xf->fake_key  = fake;
    xf->have_lib  = 1;
    xf_log(xf, "libXtst.so.6 loaded (XTestQueryExtension=%p, XTestFakeKeyEvent=%p)\n",
           (void *)query, (void *)fake);

    xf->ext_ev = xf->ext_err = -1;
    xf->have_ext = query(dpy, &xf->ext_major, &xf->ext_minor,
                         &xf->ext_ev, &xf->ext_err) ? 1 : 0;
    xf_log(xf, "XTestQueryExtension -> %s", xf->have_ext ? "present" : "ABSENT");
    if (xf->have_ext)
        xf_log(xf, " (v%d.%d, event %d, error %d)", xf->ext_major, xf->ext_minor,
               xf->ext_ev, xf->ext_err);
    xf_log(xf, "\n");
    if (!xf->have_ext) return -1;

    XDisplayKeycodes(dpy, &xf->min_kc, &xf->max_kc);
    xf_log(xf, "keycode range %d..%d, evdev->keycode offset +%d\n",
           xf->min_kc, xf->max_kc, xf->key_offset);

    if (required && nrequired > 0 && require_codes(xf, required, nrequired) != 0)
        return -1;

    xf->probe_kc = pick_probe_keycode(xf);
    xf_log(xf, "round-trip probe keycode %d (all keysyms NoSymbol)\n", xf->probe_kc);
    if (xf->probe_kc < xf->min_kc) return -1;

    was_down = key_down(dpy, xf->probe_kc);
    XSync(dpy, False);
    if (fake(dpy, (unsigned int)xf->probe_kc, 1, 0) == 0) {
        xf_log(xf, "XTestFakeKeyEvent(probe,%d,press) rejected -> refusing\n",
               xf->probe_kc);
        return -1;
    }
    XSync(dpy, False);
    xf->rt_press = (key_down(dpy, xf->probe_kc) == 1);
    (void)fake(dpy, (unsigned int)xf->probe_kc, 0, 0);
    XSync(dpy, False);
    xf->rt_release = (key_down(dpy, xf->probe_kc) == 0);
    xf_log(xf, "round-trip: was_down=%d press_seen=%d release_seen=%d -> %s\n",
           was_down, xf->rt_press, xf->rt_release,
           (xf->rt_press && xf->rt_release) ? "PROVEN" : "FAILED");

    xf->verified = (xf->have_lib && xf->have_ext && xf->rt_press && xf->rt_release);
    xf_log(xf, "forward path %s -> %s\n", xf->verified ? "verified" : "NOT verified",
           xf->verified ? "grab allowed" : "grab REFUSED");
    return xf->verified ? 0 : -1;
}

int xf_keycode(const xf_t *xf, int evdev_code)
{
    int kc;
    if (!xf || evdev_code < 0 || evdev_code > XF_MAX_KC - 1) return -1;
    kc = evdev_code + xf->key_offset;
    if (kc < xf->min_kc || kc > xf->max_kc || kc >= XF_MAX_KC) return -1;
    return kc;
}

int xf_forward_key(xf_t *xf, int evdev_code, int value)
{
    int kc, press;
    if (!xf || !xf->verified) return -1;
    kc = xf_keycode(xf, evdev_code);
    if (kc < 0) {
        xf->failed++;
        return -1;
    }
    press = (value == 0) ? 0 : 1;      /* evdev 1 = down, 2 = autorepeat */
    if (xf->fake_key(xf->dpy, (unsigned int)kc, press, 0) == 0) {
        xf->failed++;
        return -1;
    }
    /* PROVEN NECESSARY by the offline proof: without a flush the injected
     * request can sit in Xlib's output buffer until something else flushes it.
     * An X event logger saw the first three forwarded keys only when the app
     * exited (all at t=3453 ms instead of ~1000/1200/1400 ms), because
     * --no-present never flushes. A delayed key is a lost key as far as the
     * factory is concerned, so every injection is flushed. */
    XFlush(xf->dpy);
    xf->held[kc] = press ? 1 : 0;
    xf->injected++;
    return kc;
}

int xf_stroke(xf_t *xf, int evdev_code, void (*before)(void *), void *ctx)
{
    int kc;
    if (!xf || !xf->verified) return -1;
    kc = xf_keycode(xf, evdev_code);
    if (kc < 0) return -1;
    if (before) before(ctx);
    XSync(xf->dpy, False);
    if (xf_forward_key(xf, evdev_code, 1) < 0) return -1;
    XSync(xf->dpy, False);
    if (xf_forward_key(xf, evdev_code, 0) < 0) return -1;
    XSync(xf->dpy, False);
    return 0;
}

void xf_release_all(xf_t *xf)
{
    int kc, n = 0;
    if (!xf || !xf->verified) return;
    for (kc = 0; kc < XF_MAX_KC; kc++) {
        if (!xf->held[kc]) continue;
        (void)xf->fake_key(xf->dpy, (unsigned int)kc, 0, 0);
        xf->held[kc] = 0;
        n++;
    }
    if (n) {
        XSync(xf->dpy, False);
        xf->injected += n;
        fprintf(stdout, "[hu] xtest: released %d key(s) still held\n", n);
    }
}

void xf_print_report(const xf_t *xf, FILE *f)
{
    fprintf(f, "%s", xf->report);
    fprintf(f, "[hu] xtest: injected=%ld failed=%ld verified=%d\n",
            xf->injected, xf->failed, xf->verified);
}

void xf_print_keymap(const xf_t *xf, const int *codes, int n, FILE *f)
{
    int i, j;
    fprintf(f, "[hu] xtest keymap (raw evdev -> keycode -> keysym level0..):\n");
    for (i = 0; i < n; i++) {
        int kc = xf_keycode(xf, codes[i]);
        fprintf(f, "  raw %3d -> kc %3d", codes[i], kc);
        if (kc < 0) {
            fprintf(f, "  OUT OF RANGE\n");
            continue;
        }
        {
            int nsyms = 0;
            KeySym *map = XGetKeyboardMapping(xf->dpy, (KeyCode)kc, 1, &nsyms);
            if (map) {
                for (j = 0; j < nsyms && j < 4; j++)
                    fprintf(f, " [%d]%s", j, ks_name(xf->dpy, kc, j));
                XFree(map);
            } else {
                fprintf(f, " (no keymap)");
            }
        }
        fprintf(f, "\n");
    }
}

const char *xf_keycode_source(void)
{
    return "evdev code + 8 (xf86-input-evdev EVDEV_KEYCODE_OFFSET), "
           "overridable with --xtest-keyoffset";
}

void xf_close(xf_t *xf)
{
    if (!xf) return;
    /*
     * DELIBERATELY NOT dlclose(xf->lib). Do not "clean this up" later.
     *
     * Independent acceptance (task-6, run against the previously frozen
     * e36582e9) reproduced a teardown SIGSEGV three ways: the frontend did
     * everything correctly - including releasing the grab, so no console-key
     * leak - and then died with rc=139. gdb showed the fault at 0xf7b26b10
     * "in ??()" reached from XCloseDisplay() in libX11, i.e. Xlib invoked the
     * XTEST extension's close hook after xf_close() had dlclose()d libXtst, so
     * the call jumped into unmapped memory.
     *
     * Keeping libXtst resident for the process lifetime is the correct trade:
     * the frontend is short-lived, the bounded handle is not a leak that
     * matters, and it removes the ordering contract entirely (this is why
     * swapping the order of excl_close() and XCloseDisplay() was rejected as
     * the fix - it would only protect today's two call sites and would break
     * again on any new one).
     */
    xf->have_lib = xf->have_ext = xf->verified = 0;
}
