/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/*
 * exclusive_input.h - bounded, self-releasing console takeover.
 *
 * One place owns the three decisions that must never depend on a human being
 * present:
 *   1. the forward path is verified BEFORE anything is grabbed;
 *   2. the grab is bounded (finite --grab-secs by default) and every release
 *      path logs why it happened;
 *   3. HOME is handed back to the factory as a complete stroke, after our own
 *      window is out of the way and the grabs are dropped.
 *
 * WHY BOUNDED IS A SAFETY REQUIREMENT, not a nicety: DHAVN_MOSTManager reads
 * /dev/input/micom/buttons directly (proven in the installed rootfs), and
 * EVIOCGRAB blinds every other reader of the node. XTEST re-injection reaches X
 * consumers only, never that daemon. An unbounded grab would therefore hold the
 * console's hard keys away from the factory for as long as the game ran.
 *
 * The grab/release calls go through function pointers so --grab-selftest can
 * drive the real code on every release path with a recording backend and no
 * X server, kernel device or root.
 */
#ifndef EXCLUSIVE_INPUT_H
#define EXCLUSIVE_INPUT_H

#include "odh_xtest_forward.h"

typedef struct {
    xf_t  xf;
    int   dial_fd, key_fd;
    int   dial_grabbed, key_grabbed;
    int   active;
    int   forward_ok;           /* XTEST path verified: the gate that allows a grab */
    long  deadline_ms;          /* 0 = no deadline (only with an explicit override) */
    long  release_count;
    long  arm_count;

    int   (*grab_ioctl)(int fd, int on, void *ctx);
    void  *grab_ctx;
    int   (*inject_key)(void *ctx, int raw_code, int value);
    void  *inject_ctx;
    void  (*sync)(void *ctx);
    void  *sync_ctx;
    int   (*unmap_window)(void *ctx);
    void  *unmap_ctx;
    long  (*now_ms)(void *ctx);
    void  *now_ctx;

    FILE  *log;
    char   last_release[96];
} excl_t;

void excl_init(excl_t *e, FILE *log);

/* Verify the XTEST forward path; 0 only when xf.verified is set. No grab. */
int  excl_verify(excl_t *e, Display *dpy, int key_offset);

/* Arm the grabs. `secs` must be > 0 unless allow_unbounded is set (explicit
 * operator override); returns 0 only when every requested grab succeeded.
 * A partially successful arm is rolled back completely. */
int  excl_arm(excl_t *e, int dial_fd, int key_fd, long secs, int allow_unbounded);

/* Idempotent release; logs "<tag>: released (<why>)" once. */
int  excl_release(excl_t *e, const char *why);

/* Call every frame: releases on the --grab-secs deadline. Returns 1 if it
 * released this tick. */
int  excl_tick(excl_t *e);

/* Hand a complete HOME stroke to the factory: unmap our window, release the
 * grabs, inject down+up. No-op when we are not holding anything. */
int  excl_home_deliver(excl_t *e, int home_code);

int  excl_active(const excl_t *e);
void excl_print_report(const excl_t *e, FILE *f);
void excl_close(excl_t *e);

/* Exercise the four release paths (normal exit, HOME, signal, --grab-secs) with
 * a recording backend. 0 = all PASS. Needs no X, no device and no root. */
int  excl_selftest(FILE *f);

#endif /* EXCLUSIVE_INPUT_H */
