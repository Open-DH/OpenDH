/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/* odh_knob_pipe.h - what the knob helper (odh_knob.h) tells the app's odh_input. */
#ifndef ODH_KNOB_PIPE_H
#define ODH_KNOB_PIPE_H

enum { ODH_KNOB_STATE = 1, ODH_KNOB_KEY = 2 };       /* kind */
enum {                                               /* code of a STATE message */
    ODH_KNOB_NONE = -1,     /* no helper: evdev and run.log are the only sources */
    ODH_KNOB_IDLE = 0,      /* our window is not in front: the knob is not for us */
    ODH_KNOB_OURS = 1,      /* X gives us the knob's keys and the factory does not get them */
    ODH_KNOB_REFUSED = 2    /* somebody else holds them in X: as without a helper */
};
typedef struct { int kind, code, value, ms; } odh_knob_msg;

extern int odh_knob_fd __attribute__((weak));        /* in odh_guard.c; -1 without a helper */

#endif
