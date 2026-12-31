/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/* odh_popup.h - is something that may want the knob drawn over part of our window?
 *
 * odh_cover_rule.h decides when a factory screen has taken over (the app leaves). That is too
 * narrow for the knob: a factory pop-up smaller than the whole front area is drawn above us,
 * the owner turns the knob to answer it, and an app that still holds the knob eats that. Any
 * viewable window above ours that is taller and wider than one OSD strip counts; the strips
 * (clock, volume) never do.
 */
#ifndef ODH_POPUP_H
#define ODH_POPUP_H

#include <X11/Xlib.h>
#include "odh_platform.h"

static int odh_popup_above(Display *dpy, Window own)
{
    Window r, parent, *kids = NULL;
    unsigned int n = 0, i;
    int above = 0, up = 0;
    if (!XQueryTree(dpy, DefaultRootWindow(dpy), &r, &parent, &kids, &n)) return 0;
    for (i = 0; i < n && !up; i++) {                   /* bottom to top */
        XWindowAttributes a;
        if (kids[i] == own) { above = 1; continue; }
        if (!above || !XGetWindowAttributes(dpy, kids[i], &a)) continue;
        up = a.map_state == IsViewable && a.class == InputOutput &&
             a.width > ODH_DISPLAY_OSD_H && a.height > ODH_DISPLAY_OSD_H &&
             a.x < ODH_DISPLAY_PANEL_W && a.y < ODH_DISPLAY_PANEL_H &&
             a.x + a.width > 0 && a.y + a.height > ODH_DISPLAY_OSD_H;
    }
    if (kids) XFree(kids);
    return up;
}

#endif
