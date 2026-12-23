/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * keys_xtest.h — XTEST-backed grab forward, and the safe pre-flight probe.
 *
 * The steering-wheel takeover grabs /dev/input/event1 so the factory stops
 * reacting to the keys we consume, then hands every unconsumed event back.
 * Measured in the car: the uinput relay is NOT hot-added by the head unit's
 * X server, so it cannot be the forward path. XTEST injects into the
 * running X server instead — no /dev/uinput, no udev, no hot-plug.
 *
 * This adapter keeps all X11/XTEST code out of keys.c, so the offline tests can
 * substitute their own keys_forward_ops table without linking Xlib.
 */
#ifndef GENESIS_KEYS_XTEST_H
#define GENESIS_KEYS_XTEST_H

#include <stdio.h>
#include <X11/Xlib.h>

/* Verify libXtst + the XTEST extension + the keycode mapping + a round-trip
 * injection against this display, then register the forward path for keys.c.
 * `key_offset` <= 0 means the measured default (evdev code + 8).
 * Returns 0 when verified (grab allowed); never grabs, never takes input. */
int  keys_xtest_init(Display *dpy, int key_offset);

void keys_xtest_shutdown(void);

/* Human-readable verification transcript / raw-code table for the self-test. */
void keys_xtest_print(FILE *f);
const char *keys_xtest_summary(void);
int  keys_xtest_active(void);

#endif /* GENESIS_KEYS_XTEST_H */
