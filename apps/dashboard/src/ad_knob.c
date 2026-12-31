/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ad_knob.c - the console knob decoder, from values measured on a car:
 *
 *   rotate CW/CCW     EV_REL REL_Y  +1 / -1  per detent   /dev/input/event2
 *   fast spin         one event with |value| > 1
 *   nudge up/dn/l/r   EV_KEY 72 / 80 / 75 / 77            /dev/input/event1
 */
#include "ad.h"

ADAction ad_knob_decode(int type, int code, int value, int *steps)
{
    if (steps) *steps = 0;

    if (type == EV_REL) {
        /* REL_Y is the dial on this unit; Z/WHEEL kept as portability aliases. */
        if (code == REL_Y || code == REL_Z || code == REL_WHEEL) {
            if (steps) *steps = value;
            return value == 0 ? AD_ACT_NONE : AD_ACT_ROTATE;
        }
        return AD_ACT_OTHER;
    }
    if (type != EV_KEY) return AD_ACT_NONE;
    if (value != 0 && value != 1) return AD_ACT_NONE;   /* ignore autorepeat */
    if (value == 0) return AD_ACT_NONE;                 /* releases carry no action */

    switch (code) {
    case AD_KEY_NUDGE_UP:    return AD_ACT_UP;
    case AD_KEY_NUDGE_DOWN:  return AD_ACT_DOWN;
    case AD_KEY_NUDGE_LEFT:  return AD_ACT_LEFT;
    case AD_KEY_NUDGE_RIGHT: return AD_ACT_RIGHT;
    case AD_KEY_PUSH:        return AD_ACT_PUSH;
    case AD_KEY_LONG_PUSH:   return AD_ACT_LONG_PUSH;
    case AD_KEY_HOME:        return AD_ACT_HOME;
    default:                 return AD_ACT_OTHER;
    }
}

const char *ad_action_name(ADAction a)
{
    switch (a) {
    case AD_ACT_ROTATE:    return "rotate";
    case AD_ACT_UP:        return "nudge-up(72)";
    case AD_ACT_DOWN:      return "nudge-down(80)";
    case AD_ACT_LEFT:      return "nudge-left(75)";
    case AD_ACT_RIGHT:     return "nudge-right(77)";
    case AD_ACT_PUSH:      return "push(82)";
    case AD_ACT_LONG_PUSH: return "long-push(69)";
    case AD_ACT_HOME:      return "home(37)";
    case AD_ACT_OTHER:     return "other-key";
    default:               return "none";
    }
}

int ad_knob_open(const char *path)
{
    int fd;
    if (!path || !strcmp(path, "none")) return -1;
    fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        fprintf(stderr, "[ad] knob %s: %s (continuing without it)\n",
                path, strerror(errno));
    return fd;
}

void ad_knob_close(int fd) { if (fd >= 0) close(fd); }

/* ------------------------------------------------------------------ timing */

long long ad_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

void ad_sleep_ms(int ms)
{
    struct timespec ts;
    if (ms <= 0) return;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}
