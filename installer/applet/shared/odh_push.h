/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/*
 * odh_push.h - a normal push of the knob, or the start of a long one?
 *
 * Holding the knob sends the push first and the long push while it is still held (measured on
 * the car: 82 goes down, 69 follows about 1 s later). An app that acts on 82 going down has already pressed
 * its button when 69 arrives. So a push counts when the knob comes up, and only if no long
 * push came in between. A long push counts at once.
 *
 * Feed every knob key in order, presses and releases. Header-only, no state but this struct.
 */
#ifndef ODH_PUSH_H
#define ODH_PUSH_H

#define ODH_KEY_PUSH 82
#define ODH_KEY_LONG 69
#define ODH_PUSH_MAX_S 1.5             /* held longer than this it is no normal push, 69 or not */

typedef struct { int down; double at; } odh_push;

/* 1 when the app should get `code` as one press now. t: when the key moved, in seconds. */
static inline int odh_push_key(odh_push *p, int code, int value, double t)
{
    int was = p->down;
    if (code == ODH_KEY_PUSH) {
        if (value == 2) return 0;
        p->down = value == 1;
        if (value == 1) p->at = t;
        return value == 0 && was && t >= p->at && t - p->at < ODH_PUSH_MAX_S;
    }
    if (value != 1) return 0;
    if (code == ODH_KEY_LONG) p->down = 0;
    return 1;
}

/* Touch approval also waits for release. X event times preserve the duration
 * of a held finger even when a slow redraw queued the pair together. */
typedef struct { int armed, x, y; unsigned int ms; } odh_tap;

static inline int odh_tap_event(odh_tap *p, int press, int ready, unsigned int ms, int x, int y)
{
    int armed = p->armed;
    p->armed = 0;
    if (!ready) return 0;
    if (press) {
        if (!armed) {
            p->armed = 1;
            p->ms = ms;
            p->x = x;
            p->y = y;
        }
        return 0;
    }
    return armed && ms - p->ms < 600u &&
           x >= p->x - 18 && x <= p->x + 18 && y >= p->y - 18 && y <= p->y + 18;
}

#endif
