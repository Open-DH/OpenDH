/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/* odh_guard.c - see odh_guard.h. Pure Xlib, no allocation besides XQueryTree's. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "odh_knob.h"
#include <stdio.h>
#include <string.h>
#include "odh_guard.h"
#include "odh_cover_rule.h"
#include "odh_platform.h"

void odh_guard_init(odh_guard *g, Display *dpy, Window own)
{
    XWindowAttributes ra;
    Window root = DefaultRootWindow(dpy);
    memset(g, 0, sizeof(*g));
    g->dpy = dpy;
    g->own = own;
    /* Add SubstructureNotify to whatever this client already selects on the root. */
    if (XGetWindowAttributes(dpy, root, &ra))
        XSelectInput(dpy, root, ra.your_event_mask | SubstructureNotifyMask);
    odh_knob_start(dpy, own);
}

int odh_guard_event(odh_guard *g, const XEvent *ev)
{
    Window root = DefaultRootWindow(g->dpy);
    switch (ev->type) {
    case MapNotify:       return ev->xmap.event == root || ev->xmap.window == g->own;
    case UnmapNotify:     return ev->xunmap.event == root || ev->xunmap.window == g->own;
    case ConfigureNotify: return ev->xconfigure.event == root;
    case CirculateNotify: return 1;
    case DestroyNotify:   return ev->xdestroywindow.event == root;
    case VisibilityNotify:return ev->xvisibility.window == g->own;
    default:              return 0;
    }
}

static int on_panel(const XWindowAttributes *a)
{
    return !(a->x >= ODH_DISPLAY_PANEL_W || a->y >= ODH_DISPLAY_PANEL_H ||
             a->x + (int)a->width <= 0 || a->y + (int)a->height <= 0);
}

int odh_guard_check(odh_guard *g, char *detail, size_t n)
{
    Window r, parent, *kids = NULL;
    unsigned int nk = 0, i;
    int above = 0, found = 0, verdict = ODH_GUARD_OK;
    XWindowAttributes a;

    if (detail && n) detail[0] = 0;
    if (!g->own || !XGetWindowAttributes(g->dpy, g->own, &a)) {
        if (detail && n) snprintf(detail, n, "own window gone");
        return g->seen_mapped ? ODH_GUARD_OWN_UNMAPPED : ODH_GUARD_OK;
    }
    if (a.map_state != IsViewable) {
        if (detail && n) snprintf(detail, n, "own window not viewable");
        return g->seen_mapped ? ODH_GUARD_OWN_UNMAPPED : ODH_GUARD_OK;
    }
    g->seen_mapped = 1;
    if (!XQueryTree(g->dpy, DefaultRootWindow(g->dpy), &r, &parent, &kids, &nk))
        return ODH_GUARD_OK;
    for (i = 0; i < nk; i++) {           /* bottom to top */
        char *name = NULL;
        if (kids[i] == g->own) { above = 1; found = 1; continue; }
        if (!XGetWindowAttributes(g->dpy, kids[i], &a) || a.map_state != IsViewable ||
            a.class == InputOnly || !on_panel(&a))
            continue;
        if (XFetchName(g->dpy, kids[i], &name) && name &&
            !strcmp(name, ODH_DISPLAY_CAMERA_WINDOW)) {
            verdict = ODH_GUARD_CAMERA;
            if (detail && n) snprintf(detail, n, "camera window 0x%lx", (unsigned long)kids[i]);
        } else if (above && verdict == ODH_GUARD_OK && odh_front_takeover(&a)) {
            verdict = ODH_GUARD_COVERED;
            if (detail && n) snprintf(detail, n, "window 0x%lx %dx%d+%d+%d covers the front area",
                                      (unsigned long)kids[i], a.width, a.height, a.x, a.y);
        } else if (above && kids[i] != g->last_note) {
            g->last_note = kids[i];   /* tolerated overlay, e.g. the DHAVN_WM OSD strip */
        }
        if (name) XFree(name);
        if (verdict == ODH_GUARD_CAMERA) break;
    }
    if (kids) XFree(kids);
    if (!found && verdict == ODH_GUARD_OK) {
        /* Reparented or not a root child: we cannot see what is above us. */
        if (detail && n) snprintf(detail, n, "own window is not a root child");
    }
    return verdict;
}

int odh_guard_camera_up(Display *dpy)
{
    Window r, parent, *kids = NULL;
    unsigned int nk = 0, i;
    int up = 0;
    XWindowAttributes a;
    if (!XQueryTree(dpy, DefaultRootWindow(dpy), &r, &parent, &kids, &nk)) return 0;
    for (i = 0; i < nk && !up; i++) {
        char *name = NULL;
        if (!XGetWindowAttributes(dpy, kids[i], &a) || a.map_state != IsViewable || !on_panel(&a))
            continue;
        if (XFetchName(dpy, kids[i], &name) && name && !strcmp(name, ODH_DISPLAY_CAMERA_WINDOW)) up = 1;
        if (name) XFree(name);
    }
    if (kids) XFree(kids);
    return up;
}

const char *odh_guard_name(int v)
{
    switch (v) {
    case ODH_GUARD_OK:           return "ok";
    case ODH_GUARD_CAMERA:       return "camera";
    case ODH_GUARD_COVERED:      return "covered";
    case ODH_GUARD_OWN_UNMAPPED: return "unmapped";
    default:                     return "?";
    }
}
