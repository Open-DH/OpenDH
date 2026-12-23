/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * odh_guard.h - one factory-takeover verdict for every OpenDH app (App Kit M3).
 *
 * Replaces the per-app copies (Plex screen_guard.c, camera scans in ss_space/sshost,
 * VisibilityFullyObscured checks) with the rule of contracts/lifecycle.md:
 *   CAMERA   a viewable window named AppCamera anywhere on the panel (the reverse
 *            camera always wins, wherever it is stacked);
 *   COVERED  a viewable window stacked ABOVE ours that by itself covers the front
 *            content area (0,93)-(1280,720) (odh_cover_rule.h, from DHAVN_WM's
 *            isFrontWindow()). The 93-pixel OSD strips never count;
 *   OWN_UNMAPPED  our window was mapped and something unmapped it.
 *
 * Event-driven: odh_guard_init() selects SubstructureNotify on the root of the
 * app's own Display, so map/unmap/restack of any top-level window arrives in the
 * app's normal event loop. Pass every event to odh_guard_event(); when it returns
 * 1, call odh_guard_check(). A periodic check (once a second) is still advised,
 * because UISH can restack without a notify our connection sees.
 *
 * Rule for apps that keep themselves on top: call XRaiseWindow only when
 * odh_guard_check() returned ODH_GUARD_OK. Raising over the camera hides it.
 */
#ifndef ODH_GUARD_H
#define ODH_GUARD_H

#include <stddef.h>
#include <X11/Xlib.h>

#define ODH_GUARD_OK           0
#define ODH_GUARD_CAMERA       1
#define ODH_GUARD_COVERED      2
#define ODH_GUARD_OWN_UNMAPPED 3

typedef struct {
    Display *dpy;
    Window own;
    int seen_mapped;          /* own window was viewable at least once */
    unsigned long last_note;  /* last tolerated overlay logged (bounded diagnostics) */
} odh_guard;

void odh_guard_init(odh_guard *g, Display *dpy, Window own);
/* 1 when ev may change the verdict (a top-level map, unmap, restack, configure). */
int odh_guard_event(odh_guard *g, const XEvent *ev);
/* The verdict now. detail (may be NULL) receives a short reason for the log. */
int odh_guard_check(odh_guard *g, char *detail, size_t n);
/* 1 when the reverse camera is up now, before our window exists (start check). */
int odh_guard_camera_up(Display *dpy);
/* "ok", "camera", "covered", "unmapped": the lifecycle leave reasons. */
const char *odh_guard_name(int verdict);

#endif
