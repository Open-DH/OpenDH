/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Shared factory-takeover rule for the Plex browser guard and playback coordinator.
 *
 * Recovered DHAVN_WM source (dhavnwm.cpp) re-raises its X11BypassWindowManager
 * front/rear OSD strips (1280x93 at y=0 / y=720) above EVERY window on each
 * MapNotify and ConfigureNotify, and treats a window as "the current front screen"
 * only when it covers the front content area (0,93)-(1280,720) (isFrontWindow()).
 * The native AO Drive dashboard and Pac-Man yield only on VisibilityFullyObscured
 * and so already tolerate that strip. A partial overlay is therefore NOT a factory
 * takeover; a window stacked above ours that by itself covers the front content
 * area is. AppCamera anywhere on the panel always wins (checked by the callers). */
#ifndef PLEX_COVER_RULE_H
#define PLEX_COVER_RULE_H
#include <X11/Xlib.h>
#define PLEX_FRONT_X 0
#define PLEX_FRONT_Y 93
#define PLEX_FRONT_R 1280
#define PLEX_FRONT_B 720
static int plex_front_takeover(const XWindowAttributes *a)
{
    return a->x <= PLEX_FRONT_X && a->y <= PLEX_FRONT_Y &&
           a->x + (int)a->width >= PLEX_FRONT_R &&
           a->y + (int)a->height >= PLEX_FRONT_B;
}
#endif
