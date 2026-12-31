/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/*
 * odh_input.h - physical-button client for head-unit apps.
 *
 * One call per loop tick gives the app the next button, whichever way it reaches us:
 *   1. the key-event socket /tmp/opendh/keys, when a frontend that publishes it runs
 *      (subscription re-sent every 3 s, so a restarted frontend picks us up again).
 *      While our last SUB reached it, it is the ONLY source: the publisher reads the
 *      same nodes, so the other two would deliver every press twice;
 *   2. otherwise the passive MICOM evdev nodes (found by name, never grabbed): they
 *      carry every press while nobody holds the event1 grab;
 *   3. and the installed frontend's run.log [keys] lines (frontends without the socket).
 * Never grabs. HOME and factory buttons are always delivered; knob events only while
 * /tmp/opendh/foreground names this app (or no foreground file exists).
 *
 *   odh_input in;
 *   odh_input_open(&in, "my-app", stdout);
 *   odh_key k;
 *   while (odh_input_poll(&in, &k)) { if (odh_app_key(&app, k.cls, k.code)) ... }
 *   odh_input_close(&in);
 */
#ifndef ODH_INPUT_H
#define ODH_INPUT_H

#include <stdio.h>
#include "odh_hardkeys.h"
#include "odh_push.h"

#define ODH_INPUT_SOCKET_FRESH_S 30.0
#define ODH_INPUT_RESUB_S 3.0
#define ODH_INPUT_STALL_S 2.0   /* presses older than this belonged to another picture */
#define ODH_INPUT_QUEUE 16

typedef struct {
    int cls;          /* HK_KNOB, HK_WHEEL, HK_NAV, HK_HOME */
    int code;         /* evdev code */
    int value;        /* 1 press (run.log and evdev give presses), 0 release, 2 repeat;
                         a dial turn: signed detents, code = its REL axis */
    char source[8];   /* "socket", "evdev", "runlog", "knob" (the helper) */
} odh_key;

typedef struct {
    char id[32];
    FILE *log;
    hk_watch ev;          /* passive evdev only */
    hk_watch rl;          /* run.log only */
    int fd;               /* our subscriber socket, -1 if none */
    char path[96];
    double next_sub, last_socket_event;
    int socket_up;        /* our last SUB reached a publisher: it is the only source */
    unsigned long last_seq, gaps, events;
    int fg_cache, fg_checked_ms;
    int knob;             /* ODH_KNOB_*: what the helper last said */
    odh_push push;        /* one filter: only one source gives knob keys at a time */
    int queued[ODH_INPUT_QUEUE], turns[ODH_INPUT_QUEUE], nqueued;
                          /* completed gestures (turns[i] != 0: a dial turn, queued[i] its axis),
                             cleared on foreground loss */
    int dial_held;        /* the helper said it holds the dial */
    double dial_report;   /* when it last reported */
    double last_poll;
    int require_release;    /* inhibit press-only log fallback on approval screens */
    double log_push;      /* a push run.log told us about, without a release (0: none) */
} odh_input;

int odh_input_open(odh_input *in, const char *app_id, FILE *log);
/* 1 and *k filled when a button arrived since the last call; 0 when none. Call until 0. */
int odh_input_poll(odh_input *in, odh_key *k);
/* 1 when /tmp/opendh/foreground names this app or does not exist. */
int odh_input_foreground(odh_input *in);
void odh_input_close(odh_input *in);
/* Invalidate the previous screen's input, including a still-held push. */
void odh_input_disarm(odh_input *in);
/* Parse one ODHK1 datagram; 0 on success (exposed for tests). */
int odh_input_parse(const char *line, unsigned long *seq, char *source, size_t ns, int *code, int *value,
                    int *cls);

#endif
