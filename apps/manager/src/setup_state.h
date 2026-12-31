/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * setup_state.h - what an install or recovery screen has to tell the owner, and the
 * small text form other software can use to ask for one of these screens. Pure:
 * host-tested, no drawing. Contract: ../SETUP_PRESENTATION.md.
 */
#ifndef ODH_SETUP_STATE_H
#define ODH_SETUP_STATE_H

#include <stddef.h>

typedef enum {
    SV_PREPARING = 0, SV_COMPATIBILITY, SV_INSTALLING, SV_VERIFYING, SV_SUCCESS,
    SV_RESTART, SV_FAILED, SV_RECOVERY, SV_WELCOME_BACK, SV_STAGES
} sv_stage;

typedef enum { SV_USB_UNSTATED = 0, SV_USB_KEEP, SV_USB_REMOVE, SV_USB_NOT_NEEDED } sv_usb;

typedef enum {
    SV_RESTART_UNKNOWN = 0, SV_RESTART_NO, SV_RESTART_NOW, SV_RESTART_LATER, SV_RESTART_DONE
} sv_restart;

typedef enum {
    SV_FIND_UNSTATED = 0,   /* no card */
    SV_FIND_HOME,           /* the Home shortcut is there now */
    SV_FIND_AFTER_RESTART,  /* it appears at the next start */
    SV_FIND_AFTER_SETUP,    /* nothing to open until setup is finished */
    SV_FIND_UNKNOWN         /* no Home shortcut could be confirmed */
} sv_find;

typedef enum {
    SV_CHANGE_UNKNOWN = 0,
    SV_CHANGE_NONE,         /* nothing on the car was changed */
    SV_CHANGE_ROLLED_BACK,  /* the previous software was put back */
    SV_CHANGE_PARTIAL       /* part is done, part is still outstanding */
} sv_change;

#define SV_TEXT 240

typedef struct {
    sv_stage stage;
    char title[96], happening[SV_TEXT], todo[SV_TEXT];  /* "" = the stage's words */
    sv_usb usb;
    sv_restart restart;
    sv_find find;
    sv_change change;
    int percent;            /* -1: not known, so none is shown */
    int verified;           /* success screens require it */
    int demo;               /* a UI fixture: labelled on screen */
} sv_state;

/* Empty state for a stage: percent -1, everything unstated or unknown. */
void sv_init(sv_state *s, sv_stage stage);
/* Fills empty title/happening/todo from the stage and what is known. Success that
 * has not been verified becomes SV_VERIFYING. */
void sv_complete(sv_state *s);
/* "key=value" lines. 1 on success; 0 (and `why`) for a missing or unknown stage,
 * an unknown key or a bad value. */
int sv_parse(const char *text, sv_state *s, char *why, size_t n);

const char *sv_stage_name(sv_stage stage);
const char *sv_usb_text(sv_usb usb);
const char *sv_restart_text(sv_restart restart);
const char *sv_find_text(sv_find find);

#endif
