/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/* Does this window cover the whole front content area?
 *
 * The factory draws status strips over the top of every window, so a strip alone
 * is not a takeover. A window stacked above ours that by itself covers the area
 * below the strip is. The camera window always wins; callers check it separately. */
#ifndef ODH_COVER_RULE_H
#define ODH_COVER_RULE_H
#include <X11/Xlib.h>
#define ODH_COVER_FRONT_X 0
#define ODH_COVER_FRONT_Y 93
#define ODH_COVER_FRONT_R 1280
#define ODH_COVER_FRONT_B 720
static int odh_front_takeover(const XWindowAttributes *a)
{
    return a->x <= ODH_COVER_FRONT_X && a->y <= ODH_COVER_FRONT_Y &&
           a->x + (int)a->width >= ODH_COVER_FRONT_R &&
           a->y + (int)a->height >= ODH_COVER_FRONT_B;
}
#endif
