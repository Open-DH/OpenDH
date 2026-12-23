/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * keys_xtest.c — XTEST forward adapter for keys.c (see keys_xtest.h).
 *
 * Wraps the xtest_forward module. Every raw code the
 * MICOM hard-key node has ever been observed to emit is range-checked
 * before the grab is allowed, so a refusal happens before any injection and
 * before any key is taken away from the factory.
 */
#define _POSIX_C_SOURCE 200809L

#include "keys_xtest.h"
#include "keys.h"
#include "xtest_forward.h"

#include <string.h>

/* Codes observed on /dev/input/event1 of the development car. 582
 * (KEY_VOICECOMMAND) is deliberately NOT listed: X keycodes stop at 255 and it
 * has never been seen on this node. */
static const int g_codes[] = {
    37,                                   /* HOME                            */
    59, 62, 63, 64, 65, 76,               /* steering wheel and console keys */
    69, 72, 75, 77, 80, 82,               /* knob push and nudges            */
};
#define G_CODES_N ((int)(sizeof(g_codes) / sizeof(g_codes[0])))

static xf_t g_xf;
static int  g_active;

static int ops_verify(const int *codes, int ncodes)
{
    (void)codes; (void)ncodes;   /* the full list was checked in keys_xtest_init */
    return g_active ? 0 : -1;
}

static int ops_key(int evdev_code, int value)
{
    if (!g_active) return -1;
    return xf_forward_key(&g_xf, evdev_code, value) >= 0 ? 0 : -1;
}

static void ops_flush(void)
{
    if (g_active) XFlush(g_xf.dpy);
}

static void ops_release_all(void)
{
    if (g_active) xf_release_all(&g_xf);
}

static const keys_forward_ops g_xtest_ops = {
    ops_verify, ops_key, ops_flush, ops_release_all, "xtest"
};

int keys_xtest_init(Display *dpy, int key_offset)
{
    if (!dpy) return -1;
    if (g_active) return 0;
    memset(&g_xf, 0, sizeof(g_xf));
    if (xf_init(&g_xf, dpy, key_offset, g_codes, G_CODES_N) != 0) {
        g_active = 0;
        return -1;
    }
    g_active = 1;
    keys_set_forward_ops(&g_xtest_ops);
    return 0;
}

void keys_xtest_shutdown(void)
{
    if (g_active) {
        xf_release_all(&g_xf);
        xf_close(&g_xf);
    }
    g_active = 0;
}

void keys_xtest_print(FILE *f)
{
    xf_print_report(&g_xf, f);
    xf_print_keymap(&g_xf, g_codes, G_CODES_N, f);
}

const char *keys_xtest_summary(void)
{
    return g_active ? "xtest verified" : "xtest NOT verified";
}

int keys_xtest_active(void) { return g_active; }
