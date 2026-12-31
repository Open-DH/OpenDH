/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* ss_keys.h - any button or knob action ends a screensaver.
 *
 * Through odh_input, not the raw nodes: its helper keeps the push AND the turn that ends the
 * screensaver from the factory screen underneath, and a push counts when the knob comes up,
 * so the rest of a held knob does not act on the picker behind.
 */
#ifndef SS_KEYS_H
#define SS_KEYS_H

#include <stdio.h>
#include <string.h>
#include "odh_input.h"

static odh_input ss_in;

static void ss_keys_open(void)
{
    char id[32] = "screensavers";
    FILE *f = fopen("/tmp/opendh/foreground", "r");
    if (f) {                       /* the knob goes by the name the launcher gave this screen */
        if (fscanf(f, "%31s", id) != 1) strcpy(id, "screensavers");
        fclose(f);
    }
    odh_input_open(&ss_in, id, stdout);
}

/* The class of the strongest button or knob action since the last call; *code -1 for a turn. */
static int ss_keys_poll(int *code)
{
    odh_key k;
    int best = HK_NONE;
    *code = -1;
    while (odh_input_poll(&ss_in, &k))
        if (k.cls > best) {
            best = k.cls;
            *code = k.cls == HK_KNOB && k.code < 16 ? -1 : k.code;
        }
    return best;
}

static inline void ss_keys_close(void) { odh_input_close(&ss_in); }

#endif
