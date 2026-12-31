/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ui.h - screens and navigation. Holds only view state; facts about the unit come
 * from backend.cat and every change goes through backend.h.
 */
#ifndef ODH_MANAGER_UI_H
#define ODH_MANAGER_UI_H

#include "backend.h"
#include "canvas.h"
#include "prefs.h"
#include "text.h"

#define MANAGER_VERSION "0.3.10"
#define UI_W 1280
#define UI_H 720
#define UI_MAX_ITEMS 40
#define UI_GUARD_S 0.5      /* confirmations ignore input this long */

typedef enum {
    SC_LOADING = 0, SC_HOME, SC_APPS, SC_DETAIL, SC_APPINFO, SC_FILES, SC_REVIEW,
    SC_PROGRESS, SC_RESULT, SC_UPDATES, SC_RECOVERY, SC_HEALTH, SC_CONFIRM,
    SC_SETTINGS, SC_ADVANCED, SC_HISTORY, SC_ERROR,
    SC_WELCOME, SC_OVERVIEW, SC_READY, SC_WELCOME_BACK,
    SC_STARTUP
} ui_screen;

typedef enum {
    A_NONE = 0, A_BACK, A_EXIT, A_APPS, A_UPDATES, A_RECOVERY, A_SETTINGS,
    A_FILTER, A_APP, A_PICK_MODE, A_PICK_CANCEL, A_REVIEW, A_PREV, A_NEXT,
    A_GET, A_REMOVE, A_APPINFO, A_FILES, A_INSTALL, A_CANCEL, A_DONE, A_DETAILS,
    A_UPDATE_ONE, A_UPDATE_ALL, A_HEALTH, A_REPAIR, A_UNDO, A_REMOVE_PICK,
    A_REMOVE_ALL, A_CONFIRM, A_RESCAN, A_ADVANCED, A_HISTORY, A_REPORT, A_DESKTOP,
    A_RESTORE, A_SETUP, A_GET_STARTED, A_NOT_NOW, A_CHECK_CAR, A_CHOOSE,
    A_CHECK_AGAIN, A_OPEN_APPS, A_RETRY, A_RECHECK, A_REVIEW_PAGE, A_BACK_APPS, A_RECOVERY_GO,
    A_KEPT_PAGE, A_STARTUP, A_ICONS_ON, A_MODE, A_MODE_KEEP, A_MODE_SWITCH
} ui_action;

typedef enum {
    CF_REMOVE_APP = 1, CF_REMOVE_ALL, CF_REMOVE_ALL_2, CF_UNDO, CF_REPAIR, CF_RESTORE,
    CF_INSTALL
} ui_confirm;

typedef struct { ui_action act; int arg, x, y, w, h; } ui_item;

typedef struct {
    backend *be;
    ui_screen scr, stack[10];
    int depth;
    double entered, now;
    int first_load;             /* first catalog: choose Welcome / Welcome back */
    ui_screen load_to;          /* catalog reload target; SC_HOME unless a rescan */

    ui_item items[UI_MAX_ITEMS];
    int n_items;
    ui_action focus_act;
    int focus_arg;

    mg_filter filter;
    int page;
    int picking;
    unsigned char picked[MG_MAX_APPS];
    char app_id[64];

    mg_plan plan;
    char plan_ids[1024];
    int review_page;
    char reviewed_sha[65];
    char requested[MG_MAX_APPS][64];
    int requested_count;
    int checked;                /* review: 0 waiting, 1 passed, -1 refused */
    ui_confirm confirm;
    int kept_page, kept_seen;   /* confirm: pages of "after this" shown */
    int show_details;
    int removing_pick;          /* Apps opened from Recovery to remove one */

    st_state startup;           /* read when the screen opens */
    int wheel;                          /* OpenDH's HOME icons are on screen */
    int icons;                          /* 0, 1 turned off, 2 retry asked, 3 not written */
    int mode_asked;             /* the other mode, plus one; 0: nothing asked */

    int drives;
    char drive[INSTALLER_PATH_MAX];
    char toast[MG_TEXT];
    double toast_until;
    int verified;               /* 1 applied, -1 did not take effect */
    int restart_due;            /* a change of ours still needs a restart */

    /* "Review desktop choices": see prefs.h. */
    int hint_pkg;               /* package with a selection.json; -1 none, -2 several */
    int from_hint;              /* the review on screen came from it */
    int hint_current;           /* asked for and already installed */
    pf_hint hint;
    char hint_why[MG_TEXT];     /* why the choices were refused */

    be_op result_op;            /* the change the Result screen is about */
    be_result post_res;         /* its outcome, kept while the unit is read again */
    int post_check, post_known; /* reading again / read */
    int disp_w, disp_h;         /* this screen, read from X */

    int rescan;                 /* reload the catalog when idle */
    double anim;
    int quit;                   /* leave the app */
    int dirty;
} ui;

void ui_init(ui *u, backend *b);
void ui_draw(ui *u, cv *c);
int ui_guarded(const ui *u);
void ui_tap(ui *u, int x, int y);
void ui_rotate(ui *u, int step);
void ui_press(ui *u);
void ui_back(ui *u);
/* A backend operation finished. */
void ui_op_done(ui *u, be_op op);
/* Once per loop: USB presence, reloads, toasts, animation. */
void ui_tick(ui *u, double now);
const char *ui_screen_name(ui_screen s);

#endif
