/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/* odh_knob_pipe.h - what the knob helper (odh_knob.h) tells the app's odh_input. */
#ifndef ODH_KNOB_PIPE_H
#define ODH_KNOB_PIPE_H

enum {                                               /* kind */
    ODH_KNOB_STATE = 1,
    ODH_KNOB_KEY = 2,       /* a knob key: code, value 1 down / 0 up */
    ODH_KNOB_TURN = 3,      /* the dial, while the helper holds it: code = REL axis, value = detents */
    ODH_KNOB_DIAL = 4       /* sent about every ODH_DIAL_TICK_MS: code 1 while the dial is held */
};
enum {                                               /* code of a STATE message */
    ODH_KNOB_NONE = -1,     /* no helper: evdev and run.log are the only sources */
    ODH_KNOB_IDLE = 0,      /* our window is not in front: the knob is not for us */
    ODH_KNOB_OURS = 1,      /* X gives us the knob's keys and the factory does not get them */
    ODH_KNOB_REFUSED = 2,   /* somebody else holds them in X: as without a helper */
    ODH_KNOB_YIELD = 3      /* a factory pop-up is over part of us: the knob answers it, not us */
};

/* The dial (rotation) is an evdev node X ignores, so only an exclusive grab keeps a turn from
 * moving the factory selection underneath. The app opens the node before the helper is forked,
 * so both hold the same open file and either one can let go for the other: the helper when the
 * app stops asking (its heartbeat), the app when the helper stops reporting. The kernel lets go
 * when both are gone. */
#define ODH_EVIOCGRAB 0x40044590UL      /* _IOW('E', 0x90, int) */
#define ODH_DIAL_TICK_MS 200
#define ODH_DIAL_HB_STALE_MS 1500       /* helper: no heartbeat from the app for this long */
#define ODH_DIAL_HELPER_STALE_S 1.0     /* app: no report from the helper for this long */
#define ODH_DIAL_YIELD_MS 10000         /* after another encoder on the same node turned */
typedef struct { int kind, code, value, ms; } odh_knob_msg;

extern int odh_knob_fd __attribute__((weak));        /* in odh_guard.c; -1 without a helper */
extern int odh_knob_hb_fd __attribute__((weak));     /* the app's heartbeat to the helper */
extern int odh_knob_dial_fd __attribute__((weak));   /* the shared dial node; -1 without one */

#endif
