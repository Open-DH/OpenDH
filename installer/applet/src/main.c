/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * installer - the OpenDH on-device installer applet (App Kit 0.2).
 *
 * Public, data-only USB update UI for an ALREADY-PROVISIONED unit. It never
 * implements first install or root access, never executes anything
 * from the media and never passes gdh override flags. The only child commands
 * are fixed-argv fork/execve calls to the installed `gdh`:
 *
 *     gdh scan-media
 *     gdh check BUNDLE                       (read-only)
 *     gdh update --bundle BUNDLE --yes       (gdh's consumer flow)
 *
 * Lifecycle: odh_app (single copy, signals/stop file, HOME and factory buttons
 * leave with 20, Back exits 0), odh_guard (reverse camera / factory cover),
 * odh_input (key-event socket or passive evdev/run.log; never grabs), odh_gl
 *
 * Drawing is Manager's Heritage look (opendh_apps/look), built into this binary:
 * recovery loads nothing from Manager, Dashboard or any shared OpenDH file.
 *
 * There is no reliable parking signal for an unprivileged app; the app shows a
 * PARKED ONLY warning and requires two separate confirmations. It is a warning
 * only: no automatic park interlock is implemented (see README.md).
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include "odh_app.h"
#include "odh_guard.h"
#include "odh_input.h"
#include "odh_push.h"
#include "odh_ui.h"
#include "look.h"
#include "installer_core.h"
#include "gdh_proc.h"

#define APP_ID     "installer"
#define APP_WINDOW "OpenDH Installer"

/* ---- layout (1280x720 panel; nothing important above y=93, the OSD strip) -- */
#define PANEL_W 1280
#define PANEL_H 720
#define MARGIN  44
#define CONTENT_W (PANEL_W - 2 * MARGIN)
#define BANNER_Y 120
#define PANEL_X 44
#define PANEL_Y 192
#define PANEL_W_IN 1192
#define PANEL_H_IN 412
#define BTN_Y 628
#define BTN_H 62
#define BTN_SCAN_X 44
#define BTN_SCAN_W 200
#define BTN_EXIT_X 256
#define BTN_EXIT_W 180
#define BTN_CONT_X 920
#define BTN_CONT_W 316
#define BTN_CANCEL_X 636
#define BTN_CANCEL_W 280
#define BTN_INSTALL_X 936
#define BTN_INSTALL_W 300
#define CAND_X 44
#define CAND_Y 192
#define CAND_W 430
#define CAND_H 56
#define CAND_STEP 64
#define INFO_X 500
#define INFO_Y 192
#define INFO_W 736
#define INFO_H 412
#define BTN_REPAIR_X 460
#define BTN_REPAIR_W 140
#define BTN_ROLLBACK_X 614
#define BTN_ROLLBACK_W 140
#define BTN_REMOVE_X 768
#define BTN_REMOVE_W 140

#define SCAN_TIMEOUT_S  30.0
#define CHECK_TIMEOUT_S 300.0
#define STATUS_POLL_S   0.15
#define ACTION_GUARD_S  0.50
#define PREVIEW_TIMEOUT_S 120.0
#define RETAIN_COLS     80     /* one retained-list line across the panel, at T_SMALL */
#define CONFIRM_ROWS    5
#define LIFECYCLE_ROWS  4

typedef enum {
    SCR_VIEW = 0,          /* scanning / candidates / read-only check result */
    SCR_CONFIRM,           /* step 1 done: second explicit confirmation */
    SCR_UPDATING,          /* gdh update child running (or status reported) */
    SCR_RESULT,            /* installed / restart / already up to date / failed */
    SCR_LIFECYCLE_CONFIRM, /* repair or remove: second explicit confirmation */
    SCR_LIFECYCLE_RUNNING, /* gdh rollback/uninstall child running */
    SCR_LIFECYCLE_RESULT,  /* repair/remove outcome */
    SCR_PAUSED,            /* --paused: safe mode after missed boots */
    SCR_PAUSED_DONE        /* the request is written (or could not be) */
} AppScreen;

typedef enum {
    IT_NONE = 0,
    IT_CANDIDATE,
    IT_CONTINUE,
    IT_SCAN,
    IT_EXIT,
    IT_INSTALL_NOW,
    IT_CANCEL,
    IT_REPAIR,
    IT_ROLLBACK,
    IT_REMOVE,
    IT_LIFECYCLE_RUN,
    IT_LIFECYCLE_CANCEL,
    IT_RESUME,
    IT_MORE                /* next page of what stays on the car */
} ItemKind;

typedef struct {
    ItemKind kind;
    int index;
    int x, y, w, h;
} Item;

typedef struct {
    Display *dpy;
    Window win;
    int screen;
    look ui;

    odh_app app;
    odh_guard guard;
    odh_input in;
    odh_frame fr;

    char gdh_path[INSTALLER_PATH_MAX];
    char status_path[INSTALLER_PATH_MAX];
    int env_ok;
    char env_storage[4096];
    char *envp[16];

    AppScreen scr;
    odh_tap tap;
    double screen_entered;
    int dirty;

    /* read-only scan */
    installer_candidate candidates[INSTALLER_MAX_CANDIDATES];
    int candidate_count;
    int candidate_total;
    int selected;
    int scanning;
    int scan_error;
    char scan_message[INSTALLER_TEXT_MAX];
    double scan_started;
    gdh_proc scan_proc;
    char scan_buf[32768];

    /* read-only check, cached per candidate for this session */
    installer_check checks[INSTALLER_MAX_CANDIDATES];
    int checked[INSTALLER_MAX_CANDIDATES];   /* 0 none, 1 ok, 2 refused */
    int checking;
    int check_index;
    double check_started;
    gdh_proc check_proc;
    char check_buf[32768];

    /* focus */
    ItemKind focus_kind;
    int focus_cand;

    /* update */
    int updating;
    double update_started;
    gdh_proc update_proc;
    char status_initial[INSTALLER_STATUS_MAX];
    int status_initial_exists;
    char status_read[INSTALLER_STATUS_MAX];
    char status_last_raw[INSTALLER_STATUS_MAX];
    int status_have_last;
    installer_status status;
    int have_status;
    char logged_phase[40];
    double next_status_poll;

    /* result */
    installer_result_kind result_kind;
    installer_status result;
    int result_valid;
    int result_exit;
    int result_signaled;
    char result_error[INSTALLER_TEXT_MAX];

    /* repair (rollback) / remove (uninstall) */
    int resume_written;                /* --paused: 1 written, 0 could not be */
    double last_input;                 /* --paused: idle time-out */
    int lifecycle_action;              /* 0 none, 1 rollback (repair), 2 uninstall (remove) */
    gdh_proc lifecycle_proc;
    char lifecycle_buf[8192];
    installer_lifecycle lifecycle_result;
    int lifecycle_have_result;

    /* what a repair, roll back or remove leaves: `gdh preview`, read only */
    gdh_proc preview_proc;
    char preview_buf[16384];
    installer_retained preview;
    int preview_state;                 /* 0 none, 1 reading, 2 listed, 3 failed */
    double preview_started;
    char preview_error[INSTALLER_TEXT_MAX];

    int retain_page, retain_seen;      /* every page must be shown before approval */
} App;

/* ---------------------------------------------------------------- logging --- */

static void logf_(App *a, const char *fmt, ...)
{
    va_list ap;
    FILE *out = a->app.log ? a->app.log : stdout;
    fprintf(out, "[installer] ");
    va_start(ap, fmt);
    vfprintf(out, fmt, ap);
    va_end(ap);
    fputc('\n', out);
    fflush(out);
}

static void copy_text(char *dst, size_t n, const char *src)
{
    size_t i = 0;
    if (!n) return;
    if (!src) { dst[0] = 0; return; }
    while (i + 1 < n && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

/* ------------------------------------------------------------- drawing ------ */

static void draw_text(App *a, int x, int y, const char *s, text_style st, uint32_t c)
{
    text_draw(&a->ui.c, x, y, st, s, c);
}

/* Word-wrapped text; y is the baseline of the first line. Returns the next
 * baseline y. Never draws below `bottom`. */
static int draw_wrapped(App *a, int x, int y, const char *text, text_style st, uint32_t c,
                        int width, int line_h, int max_lines, int bottom)
{
    int room = y > bottom ? 0 : (bottom - y) / line_h + 1;
    if (!text || !text[0] || !room) return y;
    return y + line_h * text_wrap(&a->ui.c, x, y, st, text, c, width, line_h,
                                  max_lines < room ? max_lines : room, 0);
}

static int draw_centred(App *a, int y, const char *text, text_style st, uint32_t c,
                        int max_lines, int line_h)
{
    if (!text || !text[0]) return y;
    return y + line_h * text_wrap(&a->ui.c, PANEL_W / 2, y, st, text, c, 1040, line_h, max_lines, 1);
}

/* Manager's full-screen state: an icon and one headline; details go below. */
static void hero(App *a, const char *art, const char *title, uint32_t colour)
{
    cv_light(&a->ui.c, PANEL_W / 2, 250, 220, colour == C_SNOW ? C_AMBER : colour, 44);
    look_art(&a->ui, art, PANEL_W / 2 - 52, 196, 104, 255);
    text_center(&a->ui.c, PANEL_W / 2, 354, T_TITLE, title, colour, 1160);
}

static void draw_button(App *a, const Item *it, const char *label, int focused, int danger)
{
    look_button(&a->ui, it->x, it->y, it->w, it->h, label,
                danger ? LOOK_DANGER : it->kind == IT_CONTINUE ? LOOK_PRIMARY : LOOK_PLAIN, focused);
}

static void draw_header(App *a)
{
    look_background(&a->ui);
    look_art(&a->ui, "mark", 40, 40, 64, 255);
    draw_text(a, 124, 84, "OpenDH Installer", T_TITLE, C_SNOW);
    if (a->scr == SCR_PAUSED || a->scr == SCR_PAUSED_DONE)
        look_chip(&a->ui, 1240, 54, "Paused", C_AMBER_HI);
    else if (a->scr == SCR_VIEW && !a->scanning && !a->scan_error)
        look_chip(&a->ui, 1240, 54, a->candidate_count ? "Update on USB drive" : "No update drive",
                  a->candidate_count ? C_OK : C_FAINT);
    if (a->scr != SCR_PAUSED && a->scr != SCR_PAUSED_DONE)
        look_banner(&a->ui, BANNER_Y,
                    "PARKED ONLY. Do not drive. Engine off or accessory, with stable power.", 0);
}

/* -------------------------------------------------------------- retained ----- */

static char retain_text[INSTALLER_RETAIN_LINES][INSTALLER_LINE_MAX];

/* Lines and pages for the confirmation on screen; -1 when there is no complete
 * list, which leaves no approval button. */
static int retained_layout(const App *a, int *rows)
{
    const installer_retained *r = NULL;
    int n;
    if (a->scr == SCR_CONFIRM && a->candidate_count > 0) {
        r = &a->checks[a->selected].retained;
        *rows = CONFIRM_ROWS;
        if (!r->count) return -1;
    } else {
        *rows = LIFECYCLE_ROWS;
        if (a->scr != SCR_LIFECYCLE_CONFIRM || a->preview_state != 2) return -1;
        r = &a->preview;
    }
    if (!r->count) {
        snprintf(retain_text[0], INSTALLER_LINE_MAX, "OpenDH has no components on this car.");
        return 1;
    }
    n = installer_retained_lines(r, RETAIN_COLS, retain_text, INSTALLER_RETAIN_LINES);
    return n;
}

static int retained_pages(const App *a)
{
    int rows, n = retained_layout(a, &rows);
    return n < 0 ? 0 : (n + rows - 1) / rows;
}

static int may_approve(const App *a)
{
    int pages = retained_pages(a);
    return pages > 0 && a->retain_seen >= pages - 1;
}

/* ------------------------------------------------------------- items -------- */

static int can_continue(const App *a)
{
    int i = a->selected;
    return a->candidate_count > 0 && i >= 0 && i < a->candidate_count &&
           !a->checking && a->checked[i] == 1 && a->checks[i].ok;
}

static int screen_items(const App *a, Item *items, int max)
{
    int n = 0, i;
    if (a->scr == SCR_VIEW) {
        for (i = 0; i < a->candidate_count && n < max; i++) {
            items[n].kind = IT_CANDIDATE;
            items[n].index = i;
            items[n].x = CAND_X;
            items[n].y = CAND_Y + i * CAND_STEP;
            items[n].w = CAND_W;
            items[n].h = CAND_H;
            n++;
        }
        if (can_continue(a) && n < max) {
            items[n].kind = IT_CONTINUE;
            items[n].index = 0;
            items[n].x = BTN_CONT_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_CONT_W;
            items[n].h = BTN_H;
            n++;
        }
        if (n < max) {
            items[n].kind = IT_SCAN;
            items[n].index = 0;
            items[n].x = BTN_SCAN_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_SCAN_W;
            items[n].h = BTN_H;
            n++;
        }
        if (n < max) {
            items[n].kind = IT_EXIT;
            items[n].index = 0;
            items[n].x = BTN_EXIT_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_EXIT_W;
            items[n].h = BTN_H;
            n++;
        }
        if (n < max) {
            items[n].kind = IT_REPAIR;
            items[n].index = 0;
            items[n].x = BTN_REPAIR_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_REPAIR_W;
            items[n].h = BTN_H;
            n++;
        }
        if (n < max) {
            items[n].kind = IT_ROLLBACK;
            items[n].index = 0;
            items[n].x = BTN_ROLLBACK_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_ROLLBACK_W;
            items[n].h = BTN_H;
            n++;
        }
        if (n < max) {
            items[n].kind = IT_REMOVE;
            items[n].index = 0;
            items[n].x = BTN_REMOVE_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_REMOVE_W;
            items[n].h = BTN_H;
            n++;
        }
    } else if (a->scr == SCR_CONFIRM) {
        if (retained_pages(a) > 1 && n < max) {
            items[n].kind = IT_MORE;
            items[n].index = 0;
            items[n].x = BTN_SCAN_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_SCAN_W;
            items[n].h = BTN_H;
            n++;
        }
        if (may_approve(a) && n < max) {
            items[n].kind = IT_INSTALL_NOW;
            items[n].index = 0;
            items[n].x = BTN_INSTALL_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_INSTALL_W;
            items[n].h = BTN_H;
            n++;
        }
        if (n < max) {
            items[n].kind = IT_CANCEL;
            items[n].index = 1;
            items[n].x = BTN_CANCEL_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_CANCEL_W;
            items[n].h = BTN_H;
            n++;
        }
    } else if (a->scr == SCR_RESULT) {
        if (n < max) {
            items[n].kind = IT_SCAN;
            items[n].index = 0;
            items[n].x = BTN_SCAN_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_SCAN_W;
            items[n].h = BTN_H;
            n++;
        }
        if (n < max) {
            items[n].kind = IT_EXIT;
            items[n].index = 0;
            items[n].x = BTN_EXIT_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_EXIT_W;
            items[n].h = BTN_H;
            n++;
        }
    } else if (a->scr == SCR_LIFECYCLE_CONFIRM) {
        if (retained_pages(a) > 1 && n < max) {
            items[n].kind = IT_MORE;
            items[n].index = 0;
            items[n].x = BTN_SCAN_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_SCAN_W;
            items[n].h = BTN_H;
            n++;
        }
        if (may_approve(a) && n < max) {
            items[n].kind = IT_LIFECYCLE_RUN;
            items[n].index = 0;
            items[n].x = BTN_INSTALL_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_INSTALL_W;
            items[n].h = BTN_H;
            n++;
        }
        if (n < max) {
            items[n].kind = IT_LIFECYCLE_CANCEL;
            items[n].index = 1;
            items[n].x = BTN_CANCEL_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_CANCEL_W;
            items[n].h = BTN_H;
            n++;
        }
    } else if (a->scr == SCR_LIFECYCLE_RESULT) {
        if (n < max) {
            items[n].kind = IT_SCAN;
            items[n].index = 0;
            items[n].x = BTN_SCAN_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_SCAN_W;
            items[n].h = BTN_H;
            n++;
        }
        if (n < max) {
            items[n].kind = IT_EXIT;
            items[n].index = 0;
            items[n].x = BTN_EXIT_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_EXIT_W;
            items[n].h = BTN_H;
            n++;
        }
    } else if (a->scr == SCR_PAUSED) {
        if (n < max) {
            items[n].kind = IT_RESUME;
            items[n].index = 0;
            items[n].x = BTN_CONT_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_CONT_W;
            items[n].h = BTN_H;
            n++;
        }
        if (n < max) {
            items[n].kind = IT_EXIT;
            items[n].index = 0;
            items[n].x = BTN_CANCEL_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_CANCEL_W;
            items[n].h = BTN_H;
            n++;
        }
    } else if (a->scr == SCR_PAUSED_DONE) {
        if (n < max) {
            items[n].kind = IT_EXIT;
            items[n].index = 0;
            items[n].x = BTN_CANCEL_X;
            items[n].y = BTN_Y;
            items[n].w = BTN_CANCEL_W;
            items[n].h = BTN_H;
            n++;
        }
    }
    /* SCR_LIFECYCLE_RUNNING offers no items: locked like SCR_UPDATING. */
    return n;
}

static int focus_matches(const Item *it, const App *a)
{
    return it->kind == a->focus_kind &&
           (it->kind != IT_CANDIDATE || it->index == a->focus_cand);
}

static void focus_default(App *a)
{
    if (a->scr == SCR_VIEW)
        a->focus_kind = (a->candidate_count > 0) ? IT_CANDIDATE : IT_SCAN;
    else if (a->scr == SCR_CONFIRM)
        a->focus_kind = IT_CANCEL;          /* safe default: an accidental push cancels */
    else if (a->scr == SCR_RESULT)
        a->focus_kind = IT_EXIT;
    else if (a->scr == SCR_LIFECYCLE_CONFIRM)
        a->focus_kind = IT_LIFECYCLE_CANCEL; /* safe default: an accidental push cancels */
    else if (a->scr == SCR_LIFECYCLE_RESULT || a->scr == SCR_PAUSED ||
             a->scr == SCR_PAUSED_DONE)
        a->focus_kind = IT_EXIT;          /* an accidental push changes nothing */
    else
        a->focus_kind = IT_NONE;
    a->focus_cand = a->selected;
}

/* ------------------------------------------------------------ state flow ---- */

static void start_scan(App *a);
static void start_check(App *a, int idx);
static void start_update(App *a);
static void start_lifecycle(App *a);

static void enter_screen(App *a, AppScreen s)
{
    a->scr = s;
    a->screen_entered = odh_ui_now();
    a->retain_page = a->retain_seen = 0;
    focus_default(a);
    a->dirty = 1;
}

static void go_confirm(App *a)
{
    if (!can_continue(a)) return;
    enter_screen(a, SCR_CONFIRM);
    logf_(a, "confirmation screen for %s %s (key %s)", a->checks[a->selected].bundle.id,
          a->checks[a->selected].bundle.version, a->checks[a->selected].bundle.key_id);
}

static void cancel_confirm(App *a)
{
    enter_screen(a, SCR_VIEW);
    a->focus_kind = IT_CANDIDATE;
    a->focus_cand = a->selected;
    a->dirty = 1;
}

/* ------------------------------------------------------ repair / remove ---- */

static void preview_failed(App *a, const char *msg)
{
    a->preview_state = 3;
    copy_text(a->preview_error, sizeof(a->preview_error), msg);
    a->dirty = 1;
    logf_(a, "preview failed: %s", msg);
}

static void start_preview(App *a)
{
    const char *argv[8];
    const char *what = a->lifecycle_action == 1 ? "rollback" :
                       a->lifecycle_action == 2 ? "remove" : "recover";
    if (a->preview_proc.running) gdh_proc_terminate(&a->preview_proc);
    memset(&a->preview, 0, sizeof(a->preview));
    a->preview_error[0] = 0;
    a->preview_state = 1;
    a->preview_started = odh_ui_now();
    if (installer_engine_legacy(a->gdh_path)) {
        installer_legacy_retained(&a->preview);
        a->preview_state = 2;
        a->screen_entered = odh_ui_now();
        a->dirty = 1;
        return;
    }
    if (installer_argv_preview(a->gdh_path, what, argv, 8) < 0 ||
        access(a->gdh_path, X_OK) != 0 ||
        gdh_proc_spawn(&a->preview_proc, a->gdh_path, argv, a->envp, 1,
                       a->preview_buf, sizeof(a->preview_buf)) != 0)
        preview_failed(a, "What this would change could not be read.");
}

static void first_error_line(const char *buf, char *out, size_t n);

static void finish_preview(App *a)
{
    char msg[INSTALLER_TEXT_MAX];
    installer_parse_retained(a->preview_buf, &a->preview);
    if (a->preview_proc.exit_code == 0 && !a->preview_proc.signaled &&
        !a->preview.dropped && a->preview.installed[0]) {
        a->preview_state = 2;
        a->screen_entered = odh_ui_now();      /* guard the moment approval appears */
        logf_(a, "preview ready: %d component(s)", a->preview.count);
    } else {
        first_error_line(a->preview_buf, msg, sizeof(msg));
        preview_failed(a, msg[0] ? msg : "What this would change could not be read.");
    }
    gdh_proc_close(&a->preview_proc);
    a->dirty = 1;
}

static void go_lifecycle_confirm(App *a, int action)
{
    if (a->scan_proc.running) gdh_proc_terminate(&a->scan_proc);
    if (a->check_proc.running) gdh_proc_terminate(&a->check_proc);
    a->scanning = 0;
    a->checking = 0;
    a->lifecycle_action = action;
    a->lifecycle_have_result = 0;
    memset(&a->lifecycle_result, 0, sizeof(a->lifecycle_result));
    enter_screen(a, SCR_LIFECYCLE_CONFIRM);
    start_preview(a);
    logf_(a, "%s confirmation screen",
          action == 3 ? "repair" : (action == 1 ? "roll back" : "remove"));
}

static void cancel_lifecycle_confirm(App *a)
{
    if (a->preview_proc.running) gdh_proc_terminate(&a->preview_proc);
    a->preview_state = 0;
    enter_screen(a, SCR_VIEW);
}

static void lifecycle_finish_error(App *a, const char *msg)
{
    memset(&a->lifecycle_result, 0, sizeof(a->lifecycle_result));
    a->lifecycle_result.kind = INSTALLER_LIFECYCLE_FAILED;
    copy_text(a->lifecycle_result.message, sizeof(a->lifecycle_result.message), msg);
    a->lifecycle_have_result = 1;
    enter_screen(a, SCR_LIFECYCLE_RESULT);
    logf_(a, "repair/remove error: %s", msg);
}

static void start_lifecycle(App *a)
{
    const char *argv[8];
    int argc;
    char msg[INSTALLER_TEXT_MAX];
    if (a->scr != SCR_LIFECYCLE_CONFIRM || !may_approve(a)) return;
    if (a->lifecycle_proc.running) return;
    if (a->lifecycle_action == 1)
        argc = installer_argv_rollback(a->gdh_path, a->preview.installed, argv, 8);
    else if (a->lifecycle_action == 2)
        argc = installer_argv_uninstall(a->gdh_path, a->preview.installed, argv, 8);
    else if (a->lifecycle_action == 3)
        argc = installer_argv_recover(a->gdh_path, argv, 8);
    else
        argc = -1;
    if (argc < 0) {
        lifecycle_finish_error(a, "That command is not safe to run; nothing was started.");
        return;
    }
    if (access(a->gdh_path, X_OK) != 0) {
        snprintf(msg, sizeof(msg), "Installer not available at %s (%s).", a->gdh_path,
                 strerror(errno));
        lifecycle_finish_error(a, msg);
        return;
    }
    if (gdh_proc_spawn(&a->lifecycle_proc, a->gdh_path, argv, a->envp, 1,
                       a->lifecycle_buf, sizeof(a->lifecycle_buf)) != 0) {
        snprintf(msg, sizeof(msg), "Could not start the installer (%s).", strerror(errno));
        lifecycle_finish_error(a, msg);
        return;
    }
    enter_screen(a, SCR_LIFECYCLE_RUNNING);
    logf_(a, "started %s (pid %d)",
          a->lifecycle_action == 1 ? "rollback --yes" :
          (a->lifecycle_action == 2 ? "uninstall --all --yes" : "recover"),
          (int)a->lifecycle_proc.pid);
}

static void finish_lifecycle(App *a)
{
    if (a->lifecycle_action == 3)
        installer_parse_recover(a->lifecycle_buf, a->lifecycle_proc.exit_code,
                                a->lifecycle_proc.signaled, &a->lifecycle_result);
    else
        installer_parse_lifecycle(a->lifecycle_buf, a->lifecycle_proc.exit_code,
                                  a->lifecycle_proc.signaled, &a->lifecycle_result);
    a->lifecycle_have_result = 1;
    logf_(a, "%s finished exit=%d signal=%d kind=%d msg=%s",
          a->lifecycle_action == 1 ? "rollback" : (a->lifecycle_action == 2 ? "uninstall" : "recover"),
          a->lifecycle_proc.exit_code, a->lifecycle_proc.signaled,
          (int)a->lifecycle_result.kind, a->lifecycle_result.message);
    gdh_proc_close(&a->lifecycle_proc);
    enter_screen(a, SCR_LIFECYCLE_RESULT);
}

static void first_error_line(const char *buf, char *out, size_t n)
{
    const char *p = buf ? buf : "";
    out[0] = 0;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 5 && !strncmp(p, "gdh: ", 5)) {
            size_t i;
            if (len >= n) len = n - 1;
            for (i = 0; i < len; i++) out[i] = p[i];
            out[len] = 0;
            while (len > 0 && (out[len - 1] == '\r' || out[len - 1] == ' ')) out[--len] = 0;
            return;
        }
        if (!nl) break;
        p = nl + 1;
    }
}

static void scan_error_show(App *a, const char *msg)
{
    a->scanning = 0;
    a->scan_error = 1;
    copy_text(a->scan_message, sizeof(a->scan_message), msg);
    a->dirty = 1;
    logf_(a, "scan error: %s", msg);
}

static void start_scan(App *a)
{
    const char *argv[8];
    int argc;
    char msg[INSTALLER_TEXT_MAX];
    if (a->scan_proc.running) gdh_proc_terminate(&a->scan_proc);
    if (a->check_proc.running) gdh_proc_terminate(&a->check_proc);
    a->checking = 0;
    a->candidate_count = 0;
    a->candidate_total = 0;
    a->selected = 0;
    a->scanning = 0;
    a->scan_error = 0;
    a->scan_message[0] = 0;
    memset(a->checks, 0, sizeof(a->checks));
    memset(a->checked, 0, sizeof(a->checked));
    enter_screen(a, SCR_VIEW);
    if (!a->env_ok) {
        scan_error_show(a, "Could not prepare the installer environment; no update can be started.");
        return;
    }
    if (!installer_gdh_path_valid(a->gdh_path)) {
        snprintf(msg, sizeof(msg), "The installer path is not safe: %s", a->gdh_path);
        scan_error_show(a, msg);
        return;
    }
    argc = installer_argv_scan(a->gdh_path, argv, 8);
    if (argc < 0) {
        scan_error_show(a, "Could not build the read-only scan command.");
        return;
    }
    if (access(a->gdh_path, X_OK) != 0) {
        snprintf(msg, sizeof(msg), "Installer not available at %s (%s).", a->gdh_path,
                 strerror(errno));
        scan_error_show(a, msg);
        return;
    }
    if (gdh_proc_spawn(&a->scan_proc, a->gdh_path, argv, a->envp, 1,
                       a->scan_buf, sizeof(a->scan_buf)) != 0) {
        snprintf(msg, sizeof(msg), "Could not start the installer (%s).", strerror(errno));
        scan_error_show(a, msg);
        return;
    }
    a->scanning = 1;
    a->scan_started = odh_ui_now();
    logf_(a, "started scan-media (pid %d)", (int)a->scan_proc.pid);
}

static void finish_scan(App *a)
{
    char msg[INSTALLER_TEXT_MAX];
    int total = 0;
    a->scanning = 0;
    if (a->scan_proc.signaled || a->scan_proc.exit_code != 0) {
        first_error_line(a->scan_buf, msg, sizeof(msg));
        if (!msg[0]) {
            if (a->scan_proc.signaled)
                snprintf(msg, sizeof(msg), "The installer stopped (signal %d).",
                         a->scan_proc.signaled);
            else
                snprintf(msg, sizeof(msg), "Could not read removable media (exit %d).",
                         a->scan_proc.exit_code);
        }
        scan_error_show(a, msg);
        return;
    }
    a->candidate_count = installer_parse_scan(a->scan_buf, a->candidates,
                                              INSTALLER_MAX_CANDIDATES, &total);
    a->candidate_total = total;
    a->selected = 0;
    logf_(a, "scan-media found %d candidate(s) (%d stored)", total, a->candidate_count);
    if (a->candidate_count <= 0) {
        a->focus_kind = IT_SCAN;
        a->dirty = 1;
        return;
    }
    a->focus_kind = IT_CANDIDATE;
    a->focus_cand = 0;
    start_check(a, 0);
}

static void check_error_show(App *a, int idx, const char *msg)
{
    memset(&a->checks[idx], 0, sizeof(a->checks[idx]));
    a->checks[idx].exit_code = -1;
    a->checks[idx].ok = 0;
    copy_text(a->checks[idx].error, sizeof(a->checks[idx].error), msg);
    a->checked[idx] = 2;
    a->checking = 0;
    a->dirty = 1;
    logf_(a, "check error: %s", msg);
}

static void start_check(App *a, int idx)
{
    const char *argv[8];
    int argc;
    char msg[INSTALLER_TEXT_MAX];
    if (idx < 0 || idx >= a->candidate_count) return;
    if (a->check_proc.running) gdh_proc_terminate(&a->check_proc);
    a->selected = idx;
    a->check_index = idx;
    a->checked[idx] = 0;
    memset(&a->checks[idx], 0, sizeof(a->checks[idx]));
    a->checking = 1;
    a->focus_kind = IT_CANDIDATE;
    a->focus_cand = idx;
    a->dirty = 1;
    argc = installer_argv_check(a->gdh_path, a->candidates[idx].path, argv, 8);
    if (argc < 0) {
        check_error_show(a, idx, "The update path is not safe; it was not checked.");
        return;
    }
    if (access(a->gdh_path, X_OK) != 0) {
        snprintf(msg, sizeof(msg), "Installer not available at %s (%s).", a->gdh_path,
                 strerror(errno));
        check_error_show(a, idx, msg);
        return;
    }
    if (gdh_proc_spawn(&a->check_proc, a->gdh_path, argv, a->envp, 1,
                       a->check_buf, sizeof(a->check_buf)) != 0) {
        snprintf(msg, sizeof(msg), "Could not start the installer (%s).", strerror(errno));
        check_error_show(a, idx, msg);
        return;
    }
    a->check_started = odh_ui_now();
    logf_(a, "started read-only check of %s (pid %d)", a->candidates[idx].path,
          (int)a->check_proc.pid);
}

static void finish_check(App *a)
{
    int idx = a->check_index;
    if (idx < 0 || idx >= a->candidate_count) { a->checking = 0; return; }
    installer_parse_check(a->check_buf, a->check_proc.exit_code, a->check_proc.signaled,
                          &a->checks[idx]);
    a->checked[idx] = a->checks[idx].ok ? 1 : 2;
    a->checking = 0;
    logf_(a, "check #%d exit=%d signal=%d ok=%d bundle=%s %s key=%s reasons=%d plan=%d",
          idx, a->check_proc.exit_code, a->check_proc.signaled, a->checks[idx].ok,
          a->checks[idx].bundle.id, a->checks[idx].bundle.version, a->checks[idx].bundle.key_id,
          a->checks[idx].reason_count, a->checks[idx].plan_total);
    if (a->checks[idx].gate_line[0]) logf_(a, "check #%d %s", idx, a->checks[idx].gate_line);
    {
        int i;
        for (i = 0; i < a->checks[idx].plan_count; i++)
            logf_(a, "check #%d plan: %s", idx, a->checks[idx].plan[i]);
    }
    a->dirty = 1;
}

/* ----------------------------------------------------------- update flow ---- */

static void poll_update_status(App *a)
{
    int exists = 0, r;
    installer_status st;
    r = installer_read_status_file(a->status_path, a->status_read, sizeof(a->status_read), &exists);
    if (r != 1) return;
    if (a->status_initial_exists && !strcmp(a->status_read, a->status_initial)) return;
    if (a->status_have_last && !strcmp(a->status_read, a->status_last_raw)) return;
    copy_text(a->status_last_raw, sizeof(a->status_last_raw), a->status_read);
    a->status_have_last = 1;
    if (!installer_parse_status(a->status_read, &st)) return;
    if (st.writer_pid != a->update_proc.pid) return;
    a->status = st;
    a->have_status = 1;
    if (strcmp(a->logged_phase, st.phase) != 0) {
        copy_text(a->logged_phase, sizeof(a->logged_phase), st.phase);
        logf_(a, "update status phase=%s percent=%d done=%d ok=%d safe_to_remove=%d pending=%d",
              st.phase, st.percent, st.done, st.ok, st.safe_to_remove, st.pending);
    }
    a->dirty = 1;
}

static void update_finish_error(App *a, const char *msg)
{
    a->updating = 0;
    a->result_kind = INSTALLER_RESULT_FAILED;
    a->result_valid = 0;
    a->result_exit = -1;
    a->result_signaled = 0;
    copy_text(a->result_error, sizeof(a->result_error), msg);
    enter_screen(a, SCR_RESULT);
    logf_(a, "update error: %s", msg);
}

static void start_update(App *a)
{
    const char *argv[11];
    int argc, exists = 0;
    char msg[INSTALLER_TEXT_MAX];
    if (a->scr != SCR_CONFIRM || !can_continue(a) || !may_approve(a)) return;
    if (a->updating) return;
    a->status_initial_exists = 0;
    a->status_initial[0] = 0;
    if (installer_read_status_file(a->status_path, a->status_initial,
                                   sizeof(a->status_initial), &exists) == 1)
        a->status_initial_exists = 1;
    a->status_last_raw[0] = 0;
    a->status_have_last = 0;
    a->status_read[0] = 0;
    a->have_status = 0;
    memset(&a->status, 0, sizeof(a->status));
    a->status.ok = -1;
    a->logged_phase[0] = 0;
    a->result_error[0] = 0;
    a->result_kind = INSTALLER_RESULT_NONE;
    a->result_valid = 0;
    argc = installer_argv_update(a->gdh_path, a->candidates[a->selected].path,
                                 a->checks[a->selected].archive_sha256,
                                 a->checks[a->selected].selection_sha256, argv, 11);
    if (argc < 0) {
        update_finish_error(a, "The update path is not safe; nothing was started.");
        return;
    }
    if (access(a->gdh_path, X_OK) != 0) {
        snprintf(msg, sizeof(msg), "Installer not available at %s (%s).", a->gdh_path,
                 strerror(errno));
        update_finish_error(a, msg);
        return;
    }
    if (gdh_proc_spawn(&a->update_proc, a->gdh_path, argv, a->envp, 0, NULL, 0) != 0) {
        snprintf(msg, sizeof(msg), "Could not start the installer (%s).", strerror(errno));
        update_finish_error(a, msg);
        return;
    }
    a->updating = 1;
    a->update_started = odh_ui_now();
    a->next_status_poll = 0;
    enter_screen(a, SCR_UPDATING);
    logf_(a, "started update --bundle %s --yes (pid %d); status %s",
          a->candidates[a->selected].path, (int)a->update_proc.pid, a->status_path);
}

static void finish_update(App *a)
{
    int code = a->update_proc.exit_code;
    int sig = a->update_proc.signaled;
    gdh_proc_close(&a->update_proc);
    poll_update_status(a);
    a->updating = 0;
    a->result_exit = code;
    a->result_signaled = sig;
    a->result_valid = a->have_status && a->status.done &&
                      (a->status.ok == 0 || (!sig && !code && a->status.ok == 1));
    a->result_error[0] = 0;
    if (a->result_valid) a->result = a->status;
    a->result_kind = a->result_valid ? installer_status_result(&a->status)
                                     : INSTALLER_RESULT_NONE;
    if (a->result_kind == INSTALLER_RESULT_NONE) {
        if (a->result_valid && a->status.done && a->status.ok == 1) {
            a->result_kind = INSTALLER_RESULT_INSTALLED;   /* terminal, already successful */
        } else {
            a->result_kind = INSTALLER_RESULT_FAILED;
            if (sig) {
                snprintf(a->result_error, sizeof(a->result_error),
                         "The installer stopped (signal %d).", sig);
            } else if (code != 0) {
                snprintf(a->result_error, sizeof(a->result_error),
                         "The installer did not finish (exit %d).", code);
            } else {
                copy_text(a->result_error, sizeof(a->result_error),
                          "The installer ended without reporting a result.");
            }
        }
    }
    enter_screen(a, SCR_RESULT);
    logf_(a, "update finished exit=%d signal=%d status_valid=%d kind=%d phase=%s",
          code, sig, a->result_valid, (int)a->result_kind,
          a->result_valid ? a->status.phase : "(none)");
    if (a->result_valid && a->status.detail[0]) logf_(a, "update detail: %s", a->status.detail);
}

/* ----------------------------------------------------------- user actions --- */

static void leave_back(App *a, const char *why)
{
    odh_app_leave(&a->app, ODH_LEAVE_BACK, why);
}

static void activate_item(App *a, const Item *it)
{
    switch (it->kind) {
    case IT_CANDIDATE:
        start_check(a, it->index);
        break;
    case IT_CONTINUE:
        go_confirm(a);
        break;
    case IT_SCAN:
        start_scan(a);
        break;
    case IT_EXIT:
        leave_back(a, "exit");
        break;
    case IT_RESUME: {
        const char *path = getenv("ODH_RESUME_REQUEST");
        if (!path || !path[0]) path = INSTALLER_RESUME_REQUEST;
        a->resume_written = installer_request_resume(path) == 0;
        logf_(a, "resume request %s", a->resume_written ? "written" : "not written");
        enter_screen(a, SCR_PAUSED_DONE);
        break;
    }
    case IT_INSTALL_NOW:
        start_update(a);
        break;
    case IT_CANCEL:
        cancel_confirm(a);
        break;
    case IT_REPAIR:
        go_lifecycle_confirm(a, 3);
        break;
    case IT_ROLLBACK:
        go_lifecycle_confirm(a, 1);
        break;
    case IT_REMOVE:
        go_lifecycle_confirm(a, 2);
        break;
    case IT_LIFECYCLE_RUN:
        start_lifecycle(a);
        break;
    case IT_LIFECYCLE_CANCEL:
        cancel_lifecycle_confirm(a);
        break;
    case IT_MORE: {
        int pages = retained_pages(a);
        if (pages > 1) {
            a->retain_page = (a->retain_page + 1) % pages;
            if (a->retain_page > a->retain_seen) a->retain_seen = a->retain_page;
            a->screen_entered = odh_ui_now();
            a->dirty = 1;
        }
        break;
    }
    default:
        break;
    }
}

static void move_focus(App *a, int step)
{
    Item items[16];
    int n, i, pos = -1;
    if (a->scr == SCR_UPDATING || a->scr == SCR_LIFECYCLE_RUNNING || step == 0) return;
    n = screen_items(a, items, 16);
    if (n <= 0) return;
    for (i = 0; i < n; i++)
        if (focus_matches(&items[i], a)) { pos = i; break; }
    if (pos < 0) pos = 0;
    pos = (pos + step) % n;
    if (pos < 0) pos += n;
    a->focus_kind = items[pos].kind;
    a->focus_cand = items[pos].index;
    if (a->scr == SCR_VIEW && items[pos].kind == IT_CANDIDATE) {
        int idx = items[pos].index;
        a->selected = idx;
        if (!a->checking || a->check_index != idx) {
            if (a->checked[idx] == 0) start_check(a, idx);
        }
    }
    a->dirty = 1;
}

static void activate_focus(App *a)
{
    Item items[16];
    int n, i;
    n = screen_items(a, items, 16);
    for (i = 0; i < n; i++) {
        if (focus_matches(&items[i], a)) {
            activate_item(a, &items[i]);
            return;
        }
    }
}

static void handle_key(App *a, const odh_key *k)
{
    int step = 0;
    double now = odh_ui_now();
    a->last_input = now;
    if (k->cls != HK_KNOB) return;
    if (a->scr == SCR_UPDATING || a->scr == SCR_LIFECYCLE_RUNNING) return;
    if ((a->scr == SCR_CONFIRM || a->scr == SCR_LIFECYCLE_CONFIRM ||
         a->scr == SCR_RESULT || a->scr == SCR_LIFECYCLE_RESULT ||
         a->scr == SCR_PAUSED || a->scr == SCR_PAUSED_DONE) &&
        now - a->screen_entered < ACTION_GUARD_S) return;
    if (k->code == 82 || k->code == 69) {          /* push / long push */
        if (k->code == 69) {                       /* long push is Back */
            if (a->scr == SCR_CONFIRM) cancel_confirm(a);
            else if (a->scr == SCR_LIFECYCLE_CONFIRM) cancel_lifecycle_confirm(a);
            else leave_back(a, "long push");
            return;
        }
        activate_focus(a);
        return;
    }
    if (k->code < 16) step = k->value;           /* every detent of a fast spin */
    else if (k->code == 72 || k->code == 75) step = -1;
    else if (k->code == 77 || k->code == 80) step = 1;
    if (step) move_focus(a, step);
}

static int tap_blocked(const App *a)
{
    if (a->scr == SCR_UPDATING || a->scr == SCR_LIFECYCLE_RUNNING) return 1;
    return (a->scr == SCR_CONFIRM || a->scr == SCR_LIFECYCLE_CONFIRM ||
            a->scr == SCR_RESULT || a->scr == SCR_LIFECYCLE_RESULT ||
            a->scr == SCR_PAUSED || a->scr == SCR_PAUSED_DONE) &&
           odh_ui_now() - a->screen_entered < ACTION_GUARD_S;
}

static void handle_tap(App *a, int x, int y)
{
    Item items[16];
    int n, i;
    a->last_input = odh_ui_now();
    if (tap_blocked(a)) return;
    n = screen_items(a, items, 16);
    for (i = 0; i < n; i++) {
        Item *it = &items[i];
        if (x < it->x || x >= it->x + it->w || y < it->y || y >= it->y + it->h) continue;
        if (it->kind == IT_CANDIDATE) {
            int idx = it->index;
            a->focus_kind = IT_CANDIDATE;
            a->focus_cand = idx;
            a->selected = idx;
            if (!a->checking || a->check_index != idx) {
                if (a->checked[idx] == 0) start_check(a, idx);
            }
            a->dirty = 1;
            return;
        }
        a->focus_kind = it->kind;
        a->focus_cand = it->index;
        activate_item(a, it);
        return;
    }
}

/* -------------------------------------------------------------- drawing ----- */

static void fmt_size(long long sz, char *out, size_t n)
{
    if (sz >= 1024LL * 1024LL)
        snprintf(out, n, "%.1f MB", (double)sz / (1024.0 * 1024.0));
    else if (sz >= 1024LL)
        snprintf(out, n, "%.1f KB", (double)sz / 1024.0);
    else
        snprintf(out, n, "%lld B", sz);
}

static void draw_buttons_view(App *a, const Item *items, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        const Item *it = &items[i];
        if (it->kind == IT_CONTINUE)
            draw_button(a, it, "Continue", focus_matches(it, a), 0);
        else if (it->kind == IT_SCAN)
            draw_button(a, it, a->scan_error ? "Try again" : "Scan again", focus_matches(it, a), 0);
        else if (it->kind == IT_EXIT)
            draw_button(a, it, "Exit", focus_matches(it, a), 0);
        else if (it->kind == IT_REPAIR)
            draw_button(a, it, "Repair", focus_matches(it, a), 0);
        else if (it->kind == IT_ROLLBACK)
            draw_button(a, it, "Roll back", focus_matches(it, a), 0);
        else if (it->kind == IT_REMOVE)
            draw_button(a, it, "Remove", focus_matches(it, a), 0);
    }
}

static void draw_candidate_rows(App *a)
{
    int i;
    for (i = 0; i < a->candidate_count; i++) {
        int y = CAND_Y + i * CAND_STEP;
        int focused = (a->focus_kind == IT_CANDIDATE && a->focus_cand == i);
        const installer_candidate *c = &a->candidates[i];
        char size[32], line[128];
        const char *status = "";
        look_card(&a->ui, CAND_X, y, CAND_W, CAND_H, 14);
        if (i == a->selected) cv_round(&a->ui.c, CAND_X + CAND_W - 18, y + 14, 6, CAND_H - 28, 3,
                                       C_AMBER, C_AMBER, 255);
        if (focused) look_focus(&a->ui, CAND_X, y, CAND_W, CAND_H, 14);
        text_fit(&a->ui.c, CAND_X + 20, y + 24, T_SMALL_B, installer_basename(c->path), C_SNOW,
                 CAND_W - 56);
        fmt_size(c->size, size, sizeof(size));
        if (a->checking && a->check_index == i) status = "checking...";
        else if (a->checked[i] == 1) status = "ready";
        else if (a->checked[i] == 2) status = "refused";
        snprintf(line, sizeof(line), status[0] ? "%s  -  %s" : "%s", size, status);
        draw_text(a, CAND_X + 20, y + 48, line, T_SMALL,
                  a->checked[i] == 1 ? C_OK : (a->checked[i] == 2 ? C_BAD : C_DIM));
    }
    if (a->candidate_total > a->candidate_count) {
        char more[96];
        snprintf(more, sizeof(more), "Only the first %d of %d updates are shown.",
                 a->candidate_count, a->candidate_total);
        draw_text(a, CAND_X, CAND_Y + a->candidate_count * CAND_STEP + 24, more, T_SMALL, C_DIM);
    }
}

static void draw_view_no_candidates(App *a)
{
    int y;
    if (a->scanning) {
        hero(a, "usb", "Looking for an update...", C_SNOW);
        draw_centred(a, 408,
                     "Insert the USB drive with the .gdhb update in an OpenDH folder. It is checked "
                     "before anything can be installed.", T_BODY, C_DIM, 3, 36);
    } else if (a->scan_error) {
        hero(a, "warning", "Installer not available", C_BAD);
        y = draw_centred(a, 404, a->scan_message, T_BODY, C_SILVER, 3, 36);
        draw_centred(a, y + 16,
                     "Nothing was started or changed. Try again. Repair and Remove are below.",
                     T_BODY, C_DIM, 2, 36);
    } else {
        hero(a, "usb", "No update on the USB drive", C_SNOW);
        y = draw_centred(a, 408, "Nothing on your car was changed.", T_BODY, C_SILVER, 2, 36);
        draw_centred(a, y + 8,
                     "To update, put the .gdhb file in a folder named OpenDH on the drive, then scan "
                     "again while parked.", T_BODY, C_DIM, 3, 36);
    }
}

static void draw_view_info(App *a)
{
    int x = INFO_X + 30, y = INFO_Y + 52;
    int w = INFO_W - 60;
    int idx = a->selected;
    const installer_check *c = &a->checks[idx];
    look_card(&a->ui, INFO_X, INFO_Y, INFO_W, INFO_H, 26);
    if (a->checking && a->check_index == idx) {
        draw_text(a, x, y, "Checking the update...", T_LARGE, C_SNOW);
        draw_wrapped(a, x, y + 50,
                     "The signature, this car's software version and the install plan are checked. "
                     "Nothing is written.", T_BODY, C_DIM, w, 36, 4, INFO_Y + INFO_H - 20);
        return;
    }
    if (a->checked[idx] == 0) {
        draw_text(a, x, y, "Not checked yet", T_LARGE, C_SNOW);
        draw_wrapped(a, x, y + 50, "Tap this file or push the knob on it to check it.",
                     T_BODY, C_DIM, w, 36, 4, INFO_Y + INFO_H - 20);
        return;
    }
    /* Key id, gate line, verdicts and plan are in the installer log, not on screen. */
    if (c->ok) {
        char meta[96];
        draw_text(a, x, y, "Update ready to install", T_LARGE, C_OK);
        snprintf(meta, sizeof(meta), "Version %s", c->bundle.version);
        text_fit(&a->ui.c, x, y + 52, T_BODY_B, meta, C_SNOW, w);
        y = draw_wrapped(a, x, y + 98, "Signed, and made for this car's software.", T_BODY,
                         C_SILVER, w, 36, 2, INFO_Y + INFO_H - 20);
        draw_wrapped(a, x, y + 16, "Nothing is written yet. Continue shows what will change.",
                     T_BODY, C_DIM, w, 36, 3, INFO_Y + INFO_H - 20);
        return;
    }
    /* Refused / error: reasons only; there is no install action for this file. */
    draw_text(a, x, y, c->have_bundle ? "Update refused" : "Check failed", T_LARGE, C_BAD);
    y += 46;
    if (c->have_bundle) {
        char meta[256];
        snprintf(meta, sizeof(meta), "Version %s", c->bundle.version);
        text_fit(&a->ui.c, x, y, T_BODY_B, meta, C_SNOW, w);
        y += 34;
    }
    {
        int i;
        for (i = 0; i < c->reason_count && y <= INFO_Y + INFO_H - 46; i++)
            y = draw_wrapped(a, x, y, c->reasons[i], T_BODY, C_SNOW, w, 32, 2,
                             INFO_Y + INFO_H - 44) + 4;
        if (c->reasons_more > 0 && y <= INFO_Y + INFO_H - 44) {
            draw_text(a, x, y, "More reasons are in the installer log.", T_SMALL, C_DIM);
            y += 28;
        }
    }
    if (c->error[0] && y <= INFO_Y + INFO_H - 44)
        draw_wrapped(a, x, y, c->error, T_SMALL, C_DIM, w, 26, 2, INFO_Y + INFO_H - 44);
    draw_text(a, x, INFO_Y + INFO_H - 16, "No install action is offered for this file.",
              T_SMALL_B, C_BAD);
}

static void draw_view(App *a)
{
    Item items[16];
    int n;
    if (a->candidate_count == 0) {
        draw_view_no_candidates(a);
    } else {
        draw_candidate_rows(a);
        draw_view_info(a);
    }
    n = screen_items(a, items, 16);
    draw_buttons_view(a, items, n);
}

/* The list of what stays, goes or changes; returns nothing when it is not known. */
static void draw_retained(App *a, int y)
{
    int rows, n = retained_layout(a, &rows), pages, i;
    char line[64];
    if (n < 0) return;
    pages = (n + rows - 1) / rows;
    if (pages > 1) snprintf(line, sizeof(line), "After this  (page %d of %d)",
                            a->retain_page + 1, pages);
    else snprintf(line, sizeof(line), "After this");
    draw_text(a, PANEL_X + 34, y, line, T_SMALL_B, C_AMBER_HI);
    y += 28;
    for (i = a->retain_page * rows; i < n && i < (a->retain_page + 1) * rows; i++, y += 27)
        text_fit(&a->ui.c, PANEL_X + 34, y, T_SMALL, retain_text[i], C_SILVER, PANEL_W_IN - 68);
}

static void draw_confirm(App *a)
{
    char line[256];
    const installer_check *c = &a->checks[a->selected];
    look_card(&a->ui, PANEL_X, PANEL_Y, PANEL_W_IN, PANEL_H_IN, 26);
    draw_text(a, PANEL_X + 34, PANEL_Y + 62, "PARKED ONLY", T_HERO, C_AMBER_HI);
    draw_text(a, PANEL_X + 34, PANEL_Y + 100,
              "Engine off or accessory with stable power. Do not turn the car off until it "
              "finishes.", T_BODY_B, C_SNOW);
    snprintf(line, sizeof(line), "Install this signed update, version %s?", c->bundle.version);
    text_fit(&a->ui.c, PANEL_X + 34, PANEL_Y + 138, T_BODY_B, line, C_SNOW, PANEL_W_IN - 68);
    draw_text(a, PANEL_X + 34, PANEL_Y + 168,
              "Updates or repairs what you have and puts back the Manager; nothing else is added.",
              T_SMALL, C_DIM);
    draw_retained(a, PANEL_Y + 206);
    draw_text(a, PANEL_X + 34, PANEL_Y + PANEL_H_IN - 16,
              "An interrupted install is rolled back. Roll back undoes a version change, not a "
              "repair of damaged files.", T_SMALL, C_DIM);
    {
        Item items[8];
        int n = screen_items(a, items, 8), i;
        for (i = 0; i < n; i++) {
            if (items[i].kind == IT_INSTALL_NOW)
                draw_button(a, &items[i], "Install now", focus_matches(&items[i], a), 1);
            else if (items[i].kind == IT_CANCEL)
                draw_button(a, &items[i], "Cancel", focus_matches(&items[i], a), 0);
            else if (items[i].kind == IT_MORE)
                draw_button(a, &items[i], "More", focus_matches(&items[i], a), 0);
        }
    }
}

static void draw_updating(App *a)
{
    const installer_status *st = a->have_status ? &a->status : NULL;
    const char *label = st ? installer_phase_label(st->phase) : "Starting the update...";
    const char *detail = st ? installer_phase_detail(st->phase) : "Please wait.";
    int pct = st ? st->percent : 0;
    int safe = st && st->safe_to_remove;
    char line[64];
    int y;
    hero(a, "updates", label, C_SNOW);
    y = draw_centred(a, 396, detail, T_BODY, C_DIM, 2, 34);
    if (st && st->phase[0] && st->title[0])
        draw_centred(a, y, st->title, T_BODY_B, C_BAD, 1, 34);
    cv_round(&a->ui.c, 190, 476, 900, 20, 10, C_GRAPHITE, C_GRAPHITE, 255);
    if (pct > 0)
        cv_round(&a->ui.c, 190, 476, 900 * pct / 100 < 20 ? 20 : 900 * pct / 100, 20, 10,
                 C_AMBER_TOP, C_AMBER, 255);
    snprintf(line, sizeof(line), "Progress: %d%%", pct);
    draw_centred(a, 532, line, T_BODY_B, C_SNOW, 1, 34);
    if (safe) draw_centred(a, 574, "You can remove the drive now.", T_BODY_B, C_OK, 1, 34);
    else draw_centred(a, 574, "Keep the drive in until this screen says it can be removed.",
                      T_BODY, C_DIM, 1, 34);
    draw_centred(a, 612, "Do not turn the vehicle off during the update.", T_SMALL, C_DIM, 1, 30);
}

static void draw_result(App *a)
{
    const char *title;
    const char *msg;
    const char *act;
    const char *art = "check";
    uint32_t tcol;
    int y;
    const installer_status *st = a->result_valid ? &a->result : NULL;
    char fallback_msg[INSTALLER_TEXT_MAX];
    Item items[8];
    int n, i;
    switch (a->result_kind) {
    case INSTALLER_RESULT_INSTALLED:
        title = "Update installed";
        tcol = C_SNOW;
        msg = "The update is installed. You can remove the drive.";
        act = "";
        break;
    case INSTALLER_RESULT_RESTART_FINISH:
        title = "Restart the unit to finish";
        tcol = C_SNOW;
        art = "restart";
        msg = "The update is installed. Restart the unit to finish.";
        act = "If the new software does not start healthy, the previous version returns "
              "automatically at the next start.";
        break;
    case INSTALLER_RESULT_RESTART_INSTALL:
        title = "Restart the unit to install";
        tcol = C_SNOW;
        art = "restart";
        msg = "The update is copied and checked. You can remove the drive.";
        act = "Restart the unit to install it. The car is checked again at that start.";
        break;
    case INSTALLER_RESULT_UP_TO_DATE:
        title = "Already up to date";
        tcol = C_SNOW;
        msg = "This version is already installed. Nothing was changed.";
        act = "You can remove the drive.";
        break;
    default:
        title = (st && st->title[0]) ? st->title : "The update did not complete";
        tcol = C_BAD;
        art = "warning";
        if (st && st->message[0]) {
            msg = st->message;
            act = st->action[0] ? st->action : "";
        } else {
            copy_text(fallback_msg, sizeof(fallback_msg),
                      a->result_error[0] ? a->result_error :
                      "The installer did not report a result. Restart the unit; the previous "
                      "version stays in place.");
            msg = fallback_msg;
            act = "Restart the unit if an installation was interrupted. Repair and Roll back are "
                  "on the first screen.";
        }
        break;
    }
    hero(a, art, title, tcol);
    y = draw_centred(a, 400, msg, T_BODY, C_SILVER, 3, 34);
    if (act && act[0])
        y = draw_centred(a, y + 6, act, T_BODY, C_DIM, 2, 34);
    n = screen_items(a, items, 8);
    for (i = 0; i < n; i++) {
        if (items[i].kind == IT_SCAN)
            draw_button(a, &items[i], "Scan again", focus_matches(&items[i], a), 0);
        else if (items[i].kind == IT_EXIT)
            draw_button(a, &items[i], "Exit", focus_matches(&items[i], a), 0);
    }
}

static void draw_lifecycle_confirm(App *a)
{
    int y;
    char label[32];
    const char *verb;
    look_card(&a->ui, PANEL_X, PANEL_Y, PANEL_W_IN, PANEL_H_IN, 26);
    draw_text(a, PANEL_X + 34, PANEL_Y + 62, "PARKED ONLY", T_HERO, C_AMBER_HI);
    y = PANEL_Y + 102;
    draw_text(a, PANEL_X + 34, y, "Engine off or accessory with stable power. Do not drive.",
              T_BODY_B, C_SNOW);
    y += 32;
    draw_text(a, PANEL_X + 34, y, "Do not turn the vehicle off until this finishes.",
              T_BODY_B, C_SNOW);
    y += 42;
    switch (a->lifecycle_action) {
    case 3:
        verb = "Repair";
        draw_text(a, PANEL_X + 34, y, "Repair: finish or undo an interrupted operation?",
                  T_LARGE, C_SNOW);
        y += 34;
        draw_wrapped(a, PANEL_X + 34, y,
                     "If a previous install, update, roll back or remove was cut off, it is "
                     "finished or safely undone. This does not change which version is "
                     "installed and does not fix files damaged outside of that.",
                     T_SMALL, C_DIM, PANEL_W_IN - 68, 27, 2, PANEL_Y + PANEL_H_IN - 60);
        break;
    case 1:
        verb = "Roll back";
        draw_text(a, PANEL_X + 34, y, "Roll back: restore the previous version?", T_LARGE,
                  C_SNOW);
        y += 34;
        draw_wrapped(a, PANEL_X + 34, y,
                     "The currently installed version is replaced by the one it upgraded from. "
                     "Nothing else on the car is touched.",
                     T_SMALL, C_DIM, PANEL_W_IN - 68, 27, 2, PANEL_Y + PANEL_H_IN - 60);
        break;
    default:
        verb = "Remove";
        draw_text(a, PANEL_X + 34, y, "Remove: uninstall everything OpenDH installed?",
                  T_LARGE, C_SNOW);
        y += 34;
        draw_wrapped(a, PANEL_X + 34, y,
                     "The unit returns to factory software, and the buttons that open OpenDH go "
                     "too. Setting it up again needs a developer.",
                     T_SMALL, C_DIM, PANEL_W_IN - 68, 27, 2, PANEL_Y + PANEL_H_IN - 60);
        break;
    }
    if (a->preview_state == 2)
        draw_retained(a, PANEL_Y + 276);
    else
        text_fit(&a->ui.c, PANEL_X + 34, PANEL_Y + 290, T_BODY_B,
                 a->preview_state == 3 ? a->preview_error : "Checking what stays on the car...",
                 a->preview_state == 3 ? C_BAD : C_DIM, PANEL_W_IN - 68);
    {
        Item items[8];
        int n = screen_items(a, items, 8), i;
        snprintf(label, sizeof(label), "%s now", verb);
        for (i = 0; i < n; i++) {
            if (items[i].kind == IT_LIFECYCLE_RUN)
                draw_button(a, &items[i], label, focus_matches(&items[i], a), 1);
            else if (items[i].kind == IT_MORE)
                draw_button(a, &items[i], "More", focus_matches(&items[i], a), 0);
            else if (items[i].kind == IT_LIFECYCLE_CANCEL)
                draw_button(a, &items[i], "Cancel", focus_matches(&items[i], a), 0);
        }
    }
}

static void draw_lifecycle_running(App *a)
{
    hero(a, a->lifecycle_action == 3 ? "recovery" : (a->lifecycle_action == 1 ? "restart" : "trash"),
         a->lifecycle_action == 3 ? "Repairing..." :
         (a->lifecycle_action == 1 ? "Rolling back..." : "Removing..."), C_SNOW);
    draw_centred(a, 408, "Please wait. Do not turn the vehicle off.", T_BODY, C_DIM, 2, 36);
}

static void draw_lifecycle_result(App *a)
{
    const char *title;
    const char *msg;
    const char *art = "warning";
    uint32_t tcol = C_BAD;
    const installer_lifecycle *lc = &a->lifecycle_result;
    Item items[8];
    int n, i, y;
    switch (lc->kind) {
    case INSTALLER_LIFECYCLE_DONE:
        title = a->lifecycle_action == 3 ? "Repair complete" :
                (a->lifecycle_action == 1 ? "Rolled back" : "Removed");
        tcol = C_SNOW;
        art = "check";
        break;
    case INSTALLER_LIFECYCLE_STAGED:
        title = "Restart the unit to finish";
        tcol = C_SNOW;
        art = "restart";
        break;
    case INSTALLER_LIFECYCLE_REFUSED:
        title = "Nothing was changed";
        break;
    default:
        title = "Did not complete";
        break;
    }
    msg = lc->message[0] ? lc->message : "No result was reported.";
    hero(a, art, title, tcol);
    y = draw_centred(a, 404, msg, T_BODY, C_SILVER, 4, 36);
    if (lc->kind == INSTALLER_LIFECYCLE_FAILED)
        draw_centred(a, y + 10,
                     "Restart the unit, then run Repair again to finish anything interrupted.",
                     T_BODY, C_DIM, 2, 36);
    n = screen_items(a, items, 8);
    for (i = 0; i < n; i++) {
        if (items[i].kind == IT_SCAN)
            draw_button(a, &items[i], "Scan again", focus_matches(&items[i], a), 0);
        else if (items[i].kind == IT_EXIT)
            draw_button(a, &items[i], "Exit", focus_matches(&items[i], a), 0);
    }
}

static void draw_paused(App *a)
{
    int asked = a->scr == SCR_PAUSED_DONE;
    Item items[4];
    int n, i;
    hero(a, !asked ? "mark" : a->resume_written ? "restart" : "warning",
         !asked ? "OpenDH is paused" :
         a->resume_written ? "OpenDH will try again" : "Could not ask for OpenDH back", C_SNOW);
    draw_centred(a, 408,
                 !asked ? "The car did not finish starting twice in a row, so OpenDH stayed "
                          "off. The factory screens work as usual. Your apps and settings "
                          "are kept." :
                 a->resume_written ? "Turn the car off and on again. If it does not finish "
                                     "starting twice more, OpenDH pauses again." :
                                     "Nothing was changed. OpenDH stays paused.",
                 T_BODY, C_SILVER, 4, 36);
    n = screen_items(a, items, 4);
    for (i = 0; i < n; i++) {
        if (items[i].kind == IT_RESUME)
            draw_button(a, &items[i], "Turn back on", focus_matches(&items[i], a), 0);
        else
            draw_button(a, &items[i], asked ? "Close" : "Keep off", focus_matches(&items[i], a), 0);
    }
}

static void draw(App *a)
{
    draw_header(a);
    switch (a->scr) {
    case SCR_VIEW: draw_view(a); break;
    case SCR_CONFIRM: draw_confirm(a); break;
    case SCR_UPDATING: draw_updating(a); break;
    case SCR_RESULT: draw_result(a); break;
    case SCR_LIFECYCLE_CONFIRM: draw_lifecycle_confirm(a); break;
    case SCR_LIFECYCLE_RUNNING: draw_lifecycle_running(a); break;
    case SCR_LIFECYCLE_RESULT: draw_lifecycle_result(a); break;
    case SCR_PAUSED:
    case SCR_PAUSED_DONE: draw_paused(a); break;
    }
    if (a->scr == SCR_UPDATING || a->scr == SCR_LIFECYCLE_RUNNING)
        draw_text(a, MARGIN, 706,
                  "Leaving this screen does not cancel the operation. Keep the unit on.",
                  T_SMALL, C_SILVER);
    look_present(&a->ui);
    a->dirty = 0;
}

/* --------------------------------------------------------------- setup ------ */

static void handle_xevents(App *a, odh_guard *guard, int *recheck)
{
    while (XPending(a->dpy)) {
        XEvent ev;
        XNextEvent(a->dpy, &ev);
        if (odh_guard_event(guard, &ev)) *recheck = 1;
        if (ev.type == Expose) a->dirty = 1;
        else if ((ev.type == ButtonPress || ev.type == ButtonRelease) && ev.xbutton.button == Button1) {
            if (odh_tap_event(&a->tap, ev.type == ButtonPress,
                              !a->dirty && !*recheck && !tap_blocked(a),
                              ev.xbutton.time, ev.xbutton.x, ev.xbutton.y))
                handle_tap(a, a->tap.x, a->tap.y);
        }
    }
}

/* ---------------------------------------------------------------- main ------ */

#define PAUSED_WAIT_S 120    /* HOME not in front by then: try at another start */
#define PAUSED_IDLE_S 60     /* untouched: give the screen back */

/* The topmost window larger than an OSD strip is the factory HOME: never put the
 * paused notice over a boot notice, a pop-up, a call, the camera or another source. */
static int home_in_front(Display *dpy)
{
    Window r, parent, *kids = NULL;
    unsigned int nk = 0, i;
    int home = 0;
    if (!XQueryTree(dpy, DefaultRootWindow(dpy), &r, &parent, &kids, &nk)) return 0;
    for (i = nk; i-- > 0;) {                 /* top to bottom */
        XWindowAttributes a;
        char *name = NULL;
        if (!XGetWindowAttributes(dpy, kids[i], &a) || a.map_state != IsViewable ||
            a.class != InputOutput || a.width <= ODH_DISPLAY_OSD_H ||
            a.height <= ODH_DISPLAY_OSD_H || a.x >= ODH_UI_W || a.y >= ODH_UI_H ||
            a.x + a.width <= 0 || a.y + a.height <= ODH_DISPLAY_OSD_H)
            continue;
        if (!XFetchName(dpy, kids[i], &name)) name = NULL;
        if (name && !strcmp(name, "dhavn_wm")) {
            XFree(name);
            continue;
        }
        home = name && !strcmp(name, "AppHomeMenu");
        if (name) XFree(name);
        break;                              /* anything unnamed is in the way too */
    }
    if (kids) XFree(kids);
    return home;
}

static int ignore_xerror(Display *d, XErrorEvent *e)
{
    (void)d; (void)e;
    return 0;
}

static int wait_for_home(void)
{
    Display *dpy = XOpenDisplay(NULL);
    double until = odh_ui_now() + PAUSED_WAIT_S;
    int seen = 0;
    if (!dpy) return 0;
    XSetErrorHandler(ignore_xerror);         /* windows come and go while we look */
    while (seen < 3 && odh_ui_now() < until) {   /* steady for two seconds */
        seen = home_in_front(dpy) ? seen + 1 : 0;
        sleep(1);
    }
    XSetErrorHandler(NULL);
    XCloseDisplay(dpy);
    return seen >= 3;
}

/* Tells the boot glue that this start of the notice ended by itself. */
static void paused_closed(void)
{
    const char *path = getenv("ODH_NOTICE_CLOSED");
    if (!path || !path[0]) path = INSTALLER_NOTICE_CLOSED;
    (void)installer_request_resume(path);
}

int main(int argc, char **argv)
{
    static App a;
    App *ap = &a;
    char msg[INSTALLER_TEXT_MAX];
    double next_check = 0, presented = -1, shown_at = -1;
    int shown_scr = -1;                  /* the screen on the glass */
    const char *env_gdh, *env_status;
    int paused = argc == 2 && !strcmp(argv[1], "--paused");

    if (paused && !wait_for_home()) {    /* before the single-instance lock */
        paused_closed();
        return 0;
    }
    memset(ap, 0, sizeof(*ap));
    if (odh_app_init(&ap->app, APP_ID, paused ? ODH_APP_SINGLE : ODH_APP_SINGLE | ODH_APP_PDEATHSIG,
                     stdout) != 0)
        return ODH_EXIT_ERROR;
    if (geteuid() == 0) {
        /* The applet is a meego app: gdh's mutating commands refuse root, and the
         * installer must never acquire root. Refuse before touching anything. */
        logf_(ap, "refusing to run as root");
        odh_app_leave(&ap->app, ODH_LEAVE_ERROR, "root");
        return odh_app_finish(&ap->app);
    }
    XInitThreads();
    ap->dpy = XOpenDisplay(NULL);
    if (!ap->dpy) {
        odh_app_leave(&ap->app, ODH_LEAVE_ERROR, "no X display");
        return odh_app_finish(&ap->app);
    }
    ap->screen = DefaultScreen(ap->dpy);
    if (odh_guard_camera_up(ap->dpy)) {
        odh_app_leave(&ap->app, ODH_LEAVE_CAMERA, "camera up at start");
        XCloseDisplay(ap->dpy);
        return odh_app_finish(&ap->app);
    }
    {
        XSetWindowAttributes swa;
        memset(&swa, 0, sizeof(swa));
        swa.override_redirect = True;
        swa.background_pixel = C_CHARCOAL;
        swa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | StructureNotifyMask;
        ap->win = XCreateWindow(ap->dpy, DefaultRootWindow(ap->dpy), 0, 0, ODH_UI_W, ODH_UI_H,
                                0, CopyFromParent, InputOutput, CopyFromParent,
                                CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
    }
    XStoreName(ap->dpy, ap->win, APP_WINDOW);
    if (paused) alarm(PAUSED_IDLE_S + 30);  /* a hang in set-up must not hold the screen */
    XMapRaised(ap->dpy, ap->win);
    XSync(ap->dpy, False);
    odh_guard_init(&ap->guard, ap->dpy, ap->win);
    if (look_open(&ap->ui, ap->dpy, ap->win) != 0) {
        if (paused) paused_closed();
        odh_app_leave(&ap->app, ODH_LEAVE_ERROR, "cannot draw");
        XCloseDisplay(ap->dpy);
        return odh_app_finish(&ap->app);
    }
    printf("[odh] %s renderer: software (Heritage)\n", APP_ID);
    fflush(stdout);
    odh_input_open(&ap->in, APP_ID, stdout);
    odh_frame_init(&ap->fr, APP_ID, stdout, 30);

    env_gdh = getenv("ODH_GDH");
    env_status = getenv("ODH_GDH_STATUS");
    installer_default_gdh_path(env_gdh, ap->gdh_path, sizeof(ap->gdh_path));
    installer_set_legacy(installer_engine_legacy(ap->gdh_path));
    installer_default_status_path(env_status, ap->status_path, sizeof(ap->status_path));
    if (!installer_status_path_valid(ap->status_path)) {
        logf_(ap, "warning: unsafe status path ignored: %s", ap->status_path);
        copy_text(ap->status_path, sizeof(ap->status_path), INSTALLER_STATUS_DEFAULT);
    }
    ap->env_ok = installer_envp_build(ap->envp, 16, ap->env_storage,
                                      sizeof(ap->env_storage)) >= 0;
    logf_(ap, "gdh=%s status=%s env_ok=%d", ap->gdh_path, ap->status_path, ap->env_ok);
    if (!ap->env_ok) {
        copy_text(msg, sizeof(msg), "Could not prepare the installer environment; no update can be started.");
        enter_screen(ap, SCR_VIEW);
        scan_error_show(ap, msg);
    } else if (!installer_gdh_path_valid(ap->gdh_path)) {
        snprintf(msg, sizeof(msg), "The installer path is not safe: %s", ap->gdh_path);
        enter_screen(ap, SCR_VIEW);
        scan_error_show(ap, msg);
    } else if (paused) {
        enter_screen(ap, SCR_PAUSED);
    } else {
        start_scan(ap);
    }
    ap->in.require_release = 1;
    ap->dirty = 1;
    ap->last_input = odh_ui_now();

    while (!odh_app_should_stop(&ap->app)) {
        struct pollfd pfd[2];
        odh_key k;
        int nfds = 1, recheck = 0;
        double now = odh_ui_now();

        pfd[0].fd = ConnectionNumber(ap->dpy);
        pfd[0].events = POLLIN;
        pfd[0].revents = 0;
        if (ap->scan_proc.running && ap->scan_proc.out_fd >= 0) {
            pfd[1].fd = ap->scan_proc.out_fd;
            pfd[1].events = POLLIN;
            pfd[1].revents = 0;
            nfds = 2;
        } else if (ap->check_proc.running && ap->check_proc.out_fd >= 0) {
            pfd[1].fd = ap->check_proc.out_fd;
            pfd[1].events = POLLIN;
            pfd[1].revents = 0;
            nfds = 2;
        } else if (ap->preview_proc.running && ap->preview_proc.out_fd >= 0) {
            pfd[1].fd = ap->preview_proc.out_fd;
            pfd[1].events = POLLIN;
            pfd[1].revents = 0;
            nfds = 2;
        } else if (ap->lifecycle_proc.running && ap->lifecycle_proc.out_fd >= 0) {
            pfd[1].fd = ap->lifecycle_proc.out_fd;
            pfd[1].events = POLLIN;
            pfd[1].revents = 0;
            nfds = 2;
        }
        (void)poll(pfd, (nfds_t)nfds, 50);

        if (paused) {
            if (odh_ui_now() - ap->last_input > PAUSED_IDLE_S &&
                (ap->scr == SCR_PAUSED || ap->scr == SCR_PAUSED_DONE)) {
                leave_back(ap, "idle");
                break;
            }
            alarm(PAUSED_IDLE_S + 30);   /* a hung loop must not hold the screen */
        }

        handle_xevents(ap, &ap->guard, &recheck);
        if (ap->app.reason) break;

        if (nfds == 2 && (pfd[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            if (ap->scan_proc.running) gdh_proc_drain(&ap->scan_proc);
            else if (ap->check_proc.running) gdh_proc_drain(&ap->check_proc);
            else if (ap->preview_proc.running) gdh_proc_drain(&ap->preview_proc);
            else if (ap->lifecycle_proc.running) gdh_proc_drain(&ap->lifecycle_proc);
        }

        if (ap->scan_proc.running) {
            if (gdh_proc_poll(&ap->scan_proc)) {
                finish_scan(ap);
            } else if (odh_ui_now() - ap->scan_started > SCAN_TIMEOUT_S) {
                gdh_proc_terminate(&ap->scan_proc);
                scan_error_show(ap, "Reading removable media timed out; nothing was changed.");
            }
        }
        if (ap->check_proc.running) {
            if (gdh_proc_poll(&ap->check_proc)) {
                finish_check(ap);
            } else if (odh_ui_now() - ap->check_started > CHECK_TIMEOUT_S) {
                int idx = ap->check_index;
                gdh_proc_terminate(&ap->check_proc);
                check_error_show(ap, idx, "The compatibility check timed out; nothing was changed.");
            }
        }
        if (ap->preview_proc.running) {
            if (gdh_proc_poll(&ap->preview_proc)) {
                finish_preview(ap);
            } else if (odh_ui_now() - ap->preview_started > PREVIEW_TIMEOUT_S) {
                gdh_proc_terminate(&ap->preview_proc);
                preview_failed(ap, "Reading the installed software timed out.");
            }
        }
        if (ap->lifecycle_proc.running) {
            if (gdh_proc_poll(&ap->lifecycle_proc)) {
                finish_lifecycle(ap);
            }
        }
        if (ap->updating) {
            if (gdh_proc_poll(&ap->update_proc)) {
                finish_update(ap);
            } else if (now >= ap->next_status_poll) {
                poll_update_status(ap);
                ap->next_status_poll = now + STATUS_POLL_S;
            }
        }

        /* Turns for as long as the drawn screen is up, one press, only on what has been drawn. */
        {
            int may_press = !ap->dirty && !recheck;
            while (!ap->app.reason && odh_input_poll(&ap->in, &k)) {
                int press = k.code == 82 || k.code == 69;
                if (odh_app_key(&ap->app, k.cls, k.code) || (int)ap->scr != shown_scr ||
                    ap->screen_entered != shown_at || (press && !may_press))
                    continue;
                handle_key(ap, &k);
                if (press) may_press = 0;
            }
        }
        if (ap->dirty || recheck || tap_blocked(ap)) ap->tap.armed = 0;
        /* A knob held down stays ours through a repaint; only another screen forgets it. */
        if ((int)ap->scr != shown_scr || ap->screen_entered != shown_at || recheck || tap_blocked(ap))
            odh_input_disarm(&ap->in);
        if (ap->app.reason) break;

        if (recheck || odh_ui_now() >= next_check) {
            char detail[96];
            int v = odh_guard_check(&ap->guard, detail, sizeof(detail));
            next_check = odh_ui_now() + 1.0;
            if (v != ODH_GUARD_OK) {
                odh_app_leave(&ap->app, odh_guard_name(v), detail);
                break;
            }
        }
        if (ap->dirty) {
            draw(ap);
            if ((ap->scr == SCR_CONFIRM || ap->scr == SCR_LIFECYCLE_CONFIRM ||
                 ap->scr == SCR_PAUSED) &&
                presented != ap->screen_entered) {
                /* A contact made during a slow draw belongs to the previous page. */
                XEvent stale;
                XSync(ap->dpy, False);
                while (XCheckWindowEvent(ap->dpy, ap->win, ButtonPressMask | ButtonReleaseMask, &stale)) {}
                ap->tap.armed = 0;
                odh_input_disarm(&ap->in);
                presented = ap->screen_entered = odh_ui_now();
            }
            shown_scr = (int)ap->scr;
            shown_at = ap->screen_entered;
            odh_frame_tick(&ap->fr);
        }
    }

    if (paused) paused_closed();
    odh_app_hide(&ap->app, NULL, NULL, ap->dpy, ap->win);
    /* Teardown. An update child is deliberately left to finish in the background
     * (setsid + /dev/null stdio; its progress/result is in update-status.json).
     * Read-only scan/check children are ended. */
    if (ap->update_proc.running) {
        logf_(ap, "update child (pid %d) left running in the background",
              (int)ap->update_proc.pid);
        (void)gdh_proc_poll(&ap->update_proc);   /* reap only if it already exited */
    } else if (ap->update_proc.exited) {
        (void)gdh_proc_poll(&ap->update_proc);
    }
    if (ap->scan_proc.running) gdh_proc_terminate(&ap->scan_proc);
    if (ap->check_proc.running) gdh_proc_terminate(&ap->check_proc);
    if (ap->preview_proc.running) gdh_proc_terminate(&ap->preview_proc);
    gdh_proc_close(&ap->preview_proc);
    gdh_proc_finish_background(&ap->lifecycle_proc);
    gdh_proc_close(&ap->scan_proc);
    gdh_proc_close(&ap->check_proc);
    gdh_proc_close(&ap->update_proc);
    gdh_proc_close(&ap->lifecycle_proc);

    odh_input_close(&ap->in);
    look_close(&ap->ui);
    XDestroyWindow(ap->dpy, ap->win);
    XCloseDisplay(ap->dpy);
    return odh_app_finish(&ap->app);
}
