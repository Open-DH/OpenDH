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
 * (EGL/GLES2 on the car, Xlib+Xft fallback offline).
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
#include <X11/Xft/Xft.h>
#include "odh_app.h"
#include "odh_guard.h"
#include "odh_input.h"
#include "odh_push.h"
#include "odh_ui.h"
#include "installer_core.h"
#include "gdh_proc.h"

#define APP_ID     "installer"
#define APP_WINDOW "OpenDH Installer"

/* ---- layout (1280x720 panel; nothing important above y=93, the OSD strip) -- */
#define PANEL_W 1280
#define PANEL_H 720
#define MARGIN  44
#define CONTENT_W (PANEL_W - 2 * MARGIN)
#define TITLE_BASE 134
#define BANNER_X 44
#define BANNER_Y 152
#define BANNER_W 1192
#define BANNER_H 58
#define PANEL_X 44
#define PANEL_Y 232
#define PANEL_W_IN 1192
#define PANEL_H_IN 376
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
#define CAND_Y 232
#define CAND_W 430
#define CAND_H 56
#define CAND_STEP 64
#define INFO_X 500
#define INFO_Y 232
#define INFO_W 736
#define INFO_H 376
#define BTN_REPAIR_X 460
#define BTN_REPAIR_W 140
#define BTN_ROLLBACK_X 614
#define BTN_ROLLBACK_W 140
#define BTN_REMOVE_X 768
#define BTN_REMOVE_W 140

#define COLOR_OK        ODH_RGB(0x3D, 0xC9, 0x7A)
#define COLOR_ERR       ODH_RGB(0xE8, 0x5C, 0x5C)
#define COLOR_ERR_BG    ODH_RGB(0x38, 0x1B, 0x1B)
#define COLOR_BANNER_BG ODH_RGB(0x36, 0x24, 0x06)
#define COLOR_OK_BG     ODH_RGB(0x14, 0x2D, 0x22)

#define SCAN_TIMEOUT_S  30.0
#define CHECK_TIMEOUT_S 300.0
#define STATUS_POLL_S   0.15
#define ACTION_GUARD_S  0.50

enum {
    F_TITLE, F_SUB, F_BANNER, F_SECTION, F_H1, F_BODY, F_BODY_B,
    F_SMALL, F_SMALL_B, F_BUTTON, F_BIG, F_PERCENT, F_HINT, F_COUNT
};

typedef struct {
    const char *family;
    int px;
    int bold;
} FontSpec;

static const FontSpec FONT_SPECS[F_COUNT] = {
    { ODH_UI_FONT_BOLD,    40, 1 },   /* F_TITLE */
    { ODH_UI_FONT_REGULAR, 20, 0 },   /* F_SUB */
    { ODH_UI_FONT_BOLD,    24, 1 },   /* F_BANNER */
    { ODH_UI_FONT_BOLD,    30, 1 },   /* F_SECTION */
    { ODH_UI_FONT_BOLD,    38, 1 },   /* F_H1 */
    { ODH_UI_FONT_REGULAR, 24, 0 },   /* F_BODY */
    { ODH_UI_FONT_BOLD,    26, 1 },   /* F_BODY_B */
    { ODH_UI_FONT_REGULAR, 20, 0 },   /* F_SMALL */
    { ODH_UI_FONT_BOLD,    20, 1 },   /* F_SMALL_B */
    { ODH_UI_FONT_BOLD,    26, 1 },   /* F_BUTTON */
    { ODH_UI_FONT_BOLD,    54, 1 },   /* F_BIG */
    { ODH_UI_FONT_BOLD,    40, 1 },   /* F_PERCENT */
    { ODH_UI_FONT_REGULAR, 18, 0 }    /* F_HINT */
};

typedef enum {
    SCR_VIEW = 0,          /* scanning / candidates / read-only check result */
    SCR_CONFIRM,           /* step 1 done: second explicit confirmation */
    SCR_UPDATING,          /* gdh update child running (or status reported) */
    SCR_RESULT,            /* installed / restart / already up to date / failed */
    SCR_LIFECYCLE_CONFIRM, /* repair or remove: second explicit confirmation */
    SCR_LIFECYCLE_RUNNING, /* gdh rollback/uninstall child running */
    SCR_LIFECYCLE_RESULT   /* repair/remove outcome */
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
    IT_LIFECYCLE_CANCEL
} ItemKind;

typedef struct {
    ItemKind kind;
    int index;
    int x, y, w, h;
} Item;

typedef struct {
    Display *dpy;
    Window win;
    GC gc;
    int screen;
    Visual *vis;
    Colormap cmap;
    int gpu;
    odh_gl gl;
    XftDraw *xft;
    XftFont *fonts[F_COUNT];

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
    int lifecycle_action;              /* 0 none, 1 rollback (repair), 2 uninstall (remove) */
    gdh_proc lifecycle_proc;
    char lifecycle_buf[8192];
    installer_lifecycle lifecycle_result;
    int lifecycle_have_result;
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

static void fill_rect(App *a, int x, int y, int w, int h, odh_rgb c)
{
    if (w <= 0 || h <= 0) return;
    if (a->gpu) {
        adgl_fill(&a->gl, (float)x, (float)y, (float)w, (float)h,
                  odh_ui_f(c.r), odh_ui_f(c.g), odh_ui_f(c.b), 1.0f);
    } else {
        XSetForeground(a->dpy, a->gc, odh_ui_pixel(c));
        XFillRectangle(a->dpy, a->win, a->gc, x, y, (unsigned)w, (unsigned)h);
    }
}

static int text_width(App *a, int fi, const char *s)
{
    XGlyphInfo gi;
    if (!s || !s[0]) return 0;
    if (a->fonts[fi]) {
        XftTextExtents8(a->dpy, a->fonts[fi], (const FcChar8 *)s, (int)strlen(s), &gi);
        return (int)gi.xOff;
    }
    return (int)(strlen(s) * (size_t)FONT_SPECS[fi].px * 58 / 100);
}

static void draw_text(App *a, int x, int y, const char *s, int fi, odh_rgb c)
{
    if (!s || !s[0]) return;
    if (a->gpu) {
        odh_tex t;
        memset(&t, 0, sizeof(t));
        if (adgl_text_tex(&a->gl, &t, s, FONT_SPECS[fi].family, FONT_SPECS[fi].px) == 0) {
            adgl_text(&a->gl, &t, (float)x, (float)y, 1.0f, c, 1.0f);
            adgl_tex_free(&t);
        }
    } else if (a->xft && a->fonts[fi]) {
        XRenderColor rc;
        XftColor xc;
        rc.red = (unsigned short)(c.r * 257);
        rc.green = (unsigned short)(c.g * 257);
        rc.blue = (unsigned short)(c.b * 257);
        rc.alpha = 0xffff;
        if (XftColorAllocValue(a->dpy, a->vis, a->cmap, &rc, &xc)) {
            XftDrawString8(a->xft, &xc, a->fonts[fi], x, y, (const FcChar8 *)s, (int)strlen(s));
            XftColorFree(a->dpy, a->vis, a->cmap, &xc);
        }
    } else {
        XSetForeground(a->dpy, a->gc, odh_ui_pixel(c));
        XDrawString(a->dpy, a->win, a->gc, x, y, s, (int)strlen(s));
    }
}

static int wrap_cols(int px, int width)
{
    int cols = width * 100 / (px * 58);
    if (cols < 8) cols = 8;
    if (cols > INSTALLER_LINE_MAX - 2) cols = INSTALLER_LINE_MAX - 2;
    return cols;
}

/* Draw word-wrapped text; y is the baseline of the first line. Returns the next
 * baseline y. Never draws below `bottom`. */
static int draw_wrapped(App *a, int x, int y, const char *text, int fi, odh_rgb c,
                        int width, int line_h, int max_lines, int bottom)
{
    char lines[16][INSTALLER_LINE_MAX];
    int n, shown, i;
    if (!text || !text[0]) return y;
    n = installer_wrap_text(text, wrap_cols(FONT_SPECS[fi].px, width), lines, 16);
    shown = n < max_lines ? n : max_lines;
    for (i = 0; i < shown; i++) {
        if (y > bottom) break;
        draw_text(a, x, y, lines[i], fi, c);
        y += line_h;
    }
    return y;
}

static void draw_button(App *a, const Item *it, const char *label, int focused, int danger)
{
    odh_rgb bg, fg;
    int tw;
    if (focused) {
        bg = danger ? COLOR_ERR : ODH_UI_ACCENT;
        fg = danger ? ODH_UI_TEXT : ODH_UI_BG;
    } else {
        bg = danger ? COLOR_ERR_BG : ODH_UI_CARD_HI;
        fg = ODH_UI_TEXT;
    }
    fill_rect(a, it->x, it->y, it->w, it->h, bg);
    if (focused) fill_rect(a, it->x, it->y, it->w, 4, ODH_UI_ACCENT_HI);
    else fill_rect(a, it->x, it->y, it->w, 2, ODH_UI_BORDER);
    tw = text_width(a, F_BUTTON, label);
    draw_text(a, it->x + (it->w - tw) / 2, it->y + it->h / 2 + 9, label, F_BUTTON, fg);
}

static void draw_header(App *a)
{
    fill_rect(a, 0, 0, PANEL_W, PANEL_H, ODH_UI_BG);
    draw_text(a, MARGIN, TITLE_BASE, "OpenDH Installer", F_TITLE, ODH_UI_TEXT);
    draw_text(a, 560, TITLE_BASE - 4, "Signed USB update - data only", F_SUB, ODH_UI_TEXT_DIM);
    fill_rect(a, BANNER_X, BANNER_Y, BANNER_W, BANNER_H, COLOR_BANNER_BG);
    fill_rect(a, BANNER_X, BANNER_Y, 8, BANNER_H, ODH_UI_ACCENT);
    draw_text(a, BANNER_X + 24, BANNER_Y + 38,
              "PARKED ONLY - Do not drive. Engine off or accessory with stable power.",
              F_BANNER, ODH_UI_ACCENT_HI);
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
        if (n < max) {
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
        if (n < max) {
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
    else if (a->scr == SCR_LIFECYCLE_RESULT)
        a->focus_kind = IT_EXIT;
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
    logf_(a, "%s confirmation screen",
          action == 3 ? "repair" : (action == 1 ? "roll back" : "remove"));
}

static void cancel_lifecycle_confirm(App *a)
{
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
    if (a->scr != SCR_LIFECYCLE_CONFIRM) return;
    if (a->lifecycle_proc.running) return;
    if (a->lifecycle_action == 1)
        argc = installer_argv_rollback(a->gdh_path, argv, 8);
    else if (a->lifecycle_action == 2)
        argc = installer_argv_uninstall(a->gdh_path, argv, 8);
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
    const char *argv[8];
    int argc, exists = 0;
    char msg[INSTALLER_TEXT_MAX];
    if (a->scr != SCR_CONFIRM || !can_continue(a)) return;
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
    argc = installer_argv_update(a->gdh_path, a->candidates[a->selected].path, argv, 8);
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
    if (k->cls != HK_KNOB) return;
    if (a->scr == SCR_UPDATING || a->scr == SCR_LIFECYCLE_RUNNING) return;
    if ((a->scr == SCR_CONFIRM || a->scr == SCR_LIFECYCLE_CONFIRM ||
         a->scr == SCR_RESULT || a->scr == SCR_LIFECYCLE_RESULT) &&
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
    if (k->code < 16) step = k->value > 0 ? 1 : (k->value < 0 ? -1 : 0);
    else if (k->code == 72 || k->code == 75) step = -1;
    else if (k->code == 77 || k->code == 80) step = 1;
    if (step) move_focus(a, step);
}

static int tap_blocked(const App *a)
{
    if (a->scr == SCR_UPDATING || a->scr == SCR_LIFECYCLE_RUNNING) return 1;
    return (a->scr == SCR_CONFIRM || a->scr == SCR_LIFECYCLE_CONFIRM ||
            a->scr == SCR_RESULT || a->scr == SCR_LIFECYCLE_RESULT) &&
           odh_ui_now() - a->screen_entered < ACTION_GUARD_S;
}

static void handle_tap(App *a, int x, int y)
{
    Item items[16];
    int n, i;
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
        char name[128], size[32], status[64];
        fill_rect(a, CAND_X, y, CAND_W, CAND_H, focused ? ODH_UI_CARD_HI : ODH_UI_CARD);
        if (focused) fill_rect(a, CAND_X, y, 6, CAND_H, ODH_UI_ACCENT);
        if (i == a->selected) fill_rect(a, CAND_X + CAND_W - 6, y, 6, CAND_H, ODH_UI_SECONDARY);
        installer_fit_text(installer_basename(c->path), name, sizeof(name), 26);
        draw_text(a, CAND_X + 20, y + 24, name, F_BODY_B, ODH_UI_TEXT);
        fmt_size(c->size, size, sizeof(size));
        if (a->checking && a->check_index == i)
            copy_text(status, sizeof(status), "checking...");
        else if (a->checked[i] == 1)
            copy_text(status, sizeof(status), "ready");
        else if (a->checked[i] == 2)
            copy_text(status, sizeof(status), "refused");
        else
            status[0] = 0;
        {
            char line[128];
            if (status[0])
                snprintf(line, sizeof(line), "%s  -  %s", size, status);
            else
                snprintf(line, sizeof(line), "%s", size);
            draw_text(a, CAND_X + 20, y + 46, line, F_SMALL,
                      a->checked[i] == 1 ? COLOR_OK :
                      (a->checked[i] == 2 ? COLOR_ERR : ODH_UI_TEXT_DIM));
        }
    }
    if (a->candidate_total > a->candidate_count) {
        char more[96];
        snprintf(more, sizeof(more), "Only the first %d of %d updates are shown.",
                 a->candidate_count, a->candidate_total);
        draw_text(a, CAND_X, CAND_Y + a->candidate_count * CAND_STEP + 18, more,
                  F_SMALL, ODH_UI_TEXT_DIM);
    }
}

static void draw_view_no_candidates(App *a)
{
    int y;
    fill_rect(a, PANEL_X, PANEL_Y, PANEL_W_IN, PANEL_H_IN, ODH_UI_CARD);
    fill_rect(a, PANEL_X, PANEL_Y, 8, PANEL_H_IN, a->scan_error ? COLOR_ERR : ODH_UI_ACCENT);
    y = PANEL_Y + 62;
    if (a->scanning) {
        draw_text(a, PANEL_X + 34, y, "Scanning removable media...", F_H1, ODH_UI_TEXT);
        y += 56;
        draw_wrapped(a, PANEL_X + 34, y,
                     "Insert the USB drive with the .gdhb update in an OpenDH folder. "
                     "The update is checked read-only before anything can be installed.",
                     F_BODY, ODH_UI_TEXT_DIM, PANEL_W_IN - 68, 34, 4, PANEL_Y + PANEL_H_IN - 20);
    } else if (a->scan_error) {
        draw_text(a, PANEL_X + 34, y, "Installer not available", F_H1, COLOR_ERR);
        y += 56;
        y = draw_wrapped(a, PANEL_X + 34, y, a->scan_message, F_BODY, ODH_UI_TEXT,
                         PANEL_W_IN - 68, 34, 4, PANEL_Y + PANEL_H_IN - 30);
        y += 12;
        draw_wrapped(a, PANEL_X + 34, y,
                     "No update was started and nothing was changed. Check that the installer "
                     "is installed at the expected path, then try again.",
                     F_BODY, ODH_UI_TEXT_DIM, PANEL_W_IN - 68, 32, 3, PANEL_Y + PANEL_H_IN - 20);
    } else {
        draw_text(a, PANEL_X + 34, y, "No update found on removable media", F_H1, ODH_UI_TEXT);
        y += 58;
        y = draw_wrapped(a, PANEL_X + 34, y,
                         "There is no OpenDH update on this drive. Nothing on your car was changed.",
                         F_BODY, ODH_UI_TEXT, PANEL_W_IN - 68, 34, 3, PANEL_Y + PANEL_H_IN - 20);
        y += 8;
        y = draw_wrapped(a, PANEL_X + 34, y,
                         "Put the .gdhb file in a folder named OpenDH on the USB drive and try again.",
                         F_BODY, ODH_UI_TEXT_DIM, PANEL_W_IN - 68, 34, 3, PANEL_Y + PANEL_H_IN - 20);
        y += 8;
        draw_wrapped(a, PANEL_X + 34, y,
                     "PARKED ONLY: scan again while parked. HOME leaves without changing anything.",
                     F_BODY, ODH_UI_ACCENT_HI, PANEL_W_IN - 68, 34, 3, PANEL_Y + PANEL_H_IN - 20);
    }
}

static void draw_view_info(App *a)
{
    int x = INFO_X + 26, y = INFO_Y + 46;
    int w = INFO_W - 52;
    int idx = a->selected;
    const installer_check *c = &a->checks[idx];
    fill_rect(a, INFO_X, INFO_Y, INFO_W, INFO_H, ODH_UI_CARD);
    fill_rect(a, INFO_X, INFO_Y, INFO_W, 4, ODH_UI_BORDER);
    if (a->checking && a->check_index == idx) {
        draw_text(a, x, y, "Checking the update...", F_SECTION, ODH_UI_TEXT);
        y += 48;
        draw_wrapped(a, x, y,
                     "The file is checked read-only against its signature, this unit's build and "
                     "the install plan. Nothing is written.",
                     F_BODY, ODH_UI_TEXT_DIM, w, 32, 4, INFO_Y + INFO_H - 20);
        return;
    }
    if (a->checked[idx] == 0) {
        draw_text(a, x, y, "Not checked yet", F_SECTION, ODH_UI_TEXT);
        y += 48;
        draw_wrapped(a, x, y,
                     "Select this file and press the knob (or tap it) to run the read-only check.",
                     F_BODY, ODH_UI_TEXT_DIM, w, 32, 4, INFO_Y + INFO_H - 20);
        return;
    }
    if (c->ok) {
        char meta[256];
        int vi, shown;
        draw_text(a, x, y, "Update ready to install", F_SECTION, COLOR_OK);
        y += 46;
        snprintf(meta, sizeof(meta), "%s %s", c->bundle.id, c->bundle.version);
        draw_text(a, x, y, meta, F_BODY_B, ODH_UI_TEXT);
        y += 32;
        snprintf(meta, sizeof(meta), "Signed by key %s  -  created %s",
                 c->bundle.key_id, c->bundle.created);
        draw_text(a, x, y, meta, F_SMALL, ODH_UI_TEXT_DIM);
        y += 32;
        if (c->gate_line[0]) {
            y = draw_wrapped(a, x, y, c->gate_line, F_SMALL, ODH_UI_TEXT_DIM, w, 26, 2,
                             INFO_Y + INFO_H - 20);
            y += 6;
        }
        shown = c->verdict_count > 2 ? 2 : c->verdict_count;
        for (vi = 0; vi < shown; vi++) {
            draw_text(a, x, y, c->verdicts[vi], F_SMALL_B, COLOR_OK);
            y += 26;
        }
        if (c->plan_total > 0 && y < INFO_Y + INFO_H - 70) {
            int pi, take = c->plan_count > 3 ? 3 : c->plan_count;
            y += 6;
            draw_text(a, x, y, "Plan", F_SMALL_B, ODH_UI_TEXT);
            y += 26;
            for (pi = 0; pi < take; pi++) {
                char line[INSTALLER_LINE_MAX];
                installer_fit_text(c->plan[pi], line, sizeof(line), 52);
                draw_text(a, x, y, line, F_SMALL, ODH_UI_TEXT_DIM);
                y += 25;
            }
            if (c->plan_total > take)
                draw_text(a, x, y, "+ more plan lines", F_SMALL, ODH_UI_TEXT_FAINT);
        }
        return;
    }
    /* Refused / error: reasons only; there is no install action for this file. */
    draw_text(a, x, y, c->have_bundle ? "Update refused" : "Check failed", F_SECTION, COLOR_ERR);
    y += 46;
    if (c->have_bundle) {
        char meta[256];
        snprintf(meta, sizeof(meta), "%s %s", c->bundle.id, c->bundle.version);
        draw_text(a, x, y, meta, F_BODY_B, ODH_UI_TEXT);
        y += 32;
        snprintf(meta, sizeof(meta), "Signed by key %s  -  created %s",
                 c->bundle.key_id, c->bundle.created);
        draw_text(a, x, y, meta, F_SMALL, ODH_UI_TEXT_DIM);
        y += 32;
        if (c->gate_line[0]) {
            y = draw_wrapped(a, x, y, c->gate_line, F_SMALL, ODH_UI_TEXT_DIM, w, 26, 2,
                             INFO_Y + INFO_H - 20);
            y += 6;
        }
    }
    {
        int i;
        for (i = 0; i < c->reason_count && y <= INFO_Y + INFO_H - 40; i++)
            y = draw_wrapped(a, x, y, c->reasons[i], F_BODY, ODH_UI_TEXT, w, 30, 2,
                             INFO_Y + INFO_H - 34) + 4;
        if (c->reasons_more > 0 && y <= INFO_Y + INFO_H - 34) {
            draw_text(a, x, y, "More reasons are in the installer log.", F_SMALL, ODH_UI_TEXT_FAINT);
            y += 26;
        }
    }
    if (c->error[0] && y <= INFO_Y + INFO_H - 30)
        draw_wrapped(a, x, y, c->error, F_SMALL, ODH_UI_TEXT_DIM, w, 24, 2,
                     INFO_Y + INFO_H - 16);
    if (y > INFO_Y + INFO_H - 30)
        draw_text(a, x, INFO_Y + INFO_H - 16, "No install action is offered for this file.",
                  F_SMALL_B, COLOR_ERR);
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

static void draw_confirm(App *a)
{
    int y;
    char line[256];
    const installer_check *c = &a->checks[a->selected];
    fill_rect(a, PANEL_X, PANEL_Y, PANEL_W_IN, PANEL_H_IN, ODH_UI_CARD);
    fill_rect(a, PANEL_X, PANEL_Y, 8, PANEL_H_IN, ODH_UI_ACCENT);
    draw_text(a, PANEL_X + 34, PANEL_Y + 70, "PARKED ONLY", F_BIG, ODH_UI_ACCENT_HI);
    y = PANEL_Y + 118;
    draw_text(a, PANEL_X + 34, y, "Engine off or accessory with stable power. Do not drive.",
              F_BODY_B, ODH_UI_TEXT);
    y += 36;
    draw_text(a, PANEL_X + 34, y, "Do not turn the vehicle off until the update finishes.",
              F_BODY_B, ODH_UI_TEXT);
    y += 38;
    draw_wrapped(a, PANEL_X + 34, y,
                 "The installer checks the signature and this unit's compatibility again before "
                 "writing. If power is lost, restarting the unit recovers the transaction.",
                 F_BODY, ODH_UI_TEXT_DIM, PANEL_W_IN - 68, 28, 2, PANEL_Y + PANEL_H_IN - 110);
    y = PANEL_Y + 258;
    snprintf(line, sizeof(line), "Install %s %s?", c->bundle.id, c->bundle.version);
    draw_text(a, PANEL_X + 34, y, line, F_SECTION, ODH_UI_TEXT);
    y += 32;
    snprintf(line, sizeof(line), "Signed by key %s", c->bundle.key_id);
    draw_text(a, PANEL_X + 34, y, line, F_SMALL, ODH_UI_TEXT_DIM);
    y += 30;
    draw_wrapped(a, PANEL_X + 34, y,
                 "Recovery: `gdh rollback` restores the previous version; `gdh uninstall --all` "
                 "returns to factory state. A failed or interrupted update is rolled back.",
                 F_SMALL, ODH_UI_TEXT_DIM, PANEL_W_IN - 68, 25, 2, PANEL_Y + PANEL_H_IN - 14);
    {
        Item items[8];
        int n = screen_items(a, items, 8), i;
        for (i = 0; i < n; i++) {
            if (items[i].kind == IT_INSTALL_NOW)
                draw_button(a, &items[i], "Install now", focus_matches(&items[i], a), 1);
            else if (items[i].kind == IT_CANCEL)
                draw_button(a, &items[i], "Cancel", focus_matches(&items[i], a), 0);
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
    int y;
    char line[64];
    fill_rect(a, PANEL_X, PANEL_Y, PANEL_W_IN, PANEL_H_IN, ODH_UI_CARD);
    fill_rect(a, PANEL_X, PANEL_Y, 8, PANEL_H_IN, ODH_UI_ACCENT);
    draw_text(a, PANEL_X + 34, PANEL_Y + 68, label, F_H1, ODH_UI_TEXT);
    y = PANEL_Y + 112;
    y = draw_wrapped(a, PANEL_X + 34, y, detail, F_BODY, ODH_UI_TEXT_DIM,
                     PANEL_W_IN - 68, 32, 3, PANEL_Y + PANEL_H_IN - 130);
    if (st && st->phase[0] && st->title[0]) {
        y = draw_wrapped(a, PANEL_X + 34, y + 4, st->title, F_BODY_B, COLOR_ERR,
                         PANEL_W_IN - 68, 30, 1, PANEL_Y + PANEL_H_IN - 110);
    }
    snprintf(line, sizeof(line), "Progress: %d%%", pct);
    draw_text(a, PANEL_X + 34, PANEL_Y + 244, line, F_BODY_B, ODH_UI_TEXT);
    fill_rect(a, PANEL_X + 34, PANEL_Y + 260, PANEL_W_IN - 68, 36, ODH_UI_BG);
    if (pct > 0)
        fill_rect(a, PANEL_X + 34, PANEL_Y + 260, (PANEL_W_IN - 68) * pct / 100, 36,
                  ODH_UI_ACCENT);
    if (safe)
        draw_text(a, PANEL_X + 34, PANEL_Y + 336, "You can remove the drive now.",
                  F_BODY_B, COLOR_OK);
    else
        draw_text(a, PANEL_X + 34, PANEL_Y + 336,
                  "Keep the drive in until this screen says it can be removed.",
                  F_BODY, ODH_UI_TEXT_DIM);
    draw_text(a, PANEL_X + 34, PANEL_Y + 374, "Do not turn the vehicle off during the update.",
              F_SMALL, ODH_UI_TEXT_DIM);
}

static void draw_result(App *a)
{
    const char *title;
    const char *msg;
    const char *act;
    odh_rgb tcol;
    int y;
    const installer_status *st = a->result_valid ? &a->result : NULL;
    char fallback_msg[INSTALLER_TEXT_MAX];
    Item items[8];
    int n, i;
    fill_rect(a, PANEL_X, PANEL_Y, PANEL_W_IN, PANEL_H_IN, ODH_UI_CARD);
    fill_rect(a, PANEL_X, PANEL_Y, 8, PANEL_H_IN,
              a->result_kind == INSTALLER_RESULT_FAILED ? COLOR_ERR : COLOR_OK);
    switch (a->result_kind) {
    case INSTALLER_RESULT_INSTALLED:
        title = "Update installed";
        tcol = COLOR_OK;
        msg = "The update is installed. You can remove the drive.";
        act = "";
        break;
    case INSTALLER_RESULT_RESTART_FINISH:
        title = "Restart the unit to finish";
        tcol = ODH_UI_ACCENT_HI;
        msg = "The update is installed. Restart the unit to finish.";
        act = "If the new software does not start healthy, the previous version returns "
              "automatically at the next start.";
        break;
    case INSTALLER_RESULT_RESTART_INSTALL:
        title = "Restart the unit to install";
        tcol = ODH_UI_ACCENT_HI;
        msg = "The update is copied and checked. You can remove the drive.";
        act = "Restart the unit to install it. The factory gate runs at that start before "
              "anything is mounted.";
        break;
    case INSTALLER_RESULT_UP_TO_DATE:
        title = "Already up to date";
        tcol = COLOR_OK;
        msg = "This version is already installed. Nothing was changed.";
        act = "You can remove the drive.";
        break;
    default:
        title = (st && st->title[0]) ? st->title : "The update did not complete";
        tcol = COLOR_ERR;
        if (st && st->message[0]) {
            msg = st->message;
            act = st->action[0] ? st->action : "";
        } else {
            copy_text(fallback_msg, sizeof(fallback_msg),
                      a->result_error[0] ? a->result_error :
                      "The installer did not report a result. Restart the unit; the previous "
                      "version stays in place.");
            msg = fallback_msg;
            act = "Restart the unit if an installation was interrupted; `gdh rollback` restores "
                  "the previous version.";
        }
        break;
    }
    draw_text(a, PANEL_X + 34, PANEL_Y + 72, title, F_H1, tcol);
    if (st && st->bundle[0]) {
        char meta[160];
        int tw;
        snprintf(meta, sizeof(meta), "%s %s", st->bundle, st->version);
        tw = text_width(a, F_SMALL_B, meta);
        draw_text(a, PANEL_X + PANEL_W_IN - 34 - tw, PANEL_Y + 72, meta, F_SMALL_B,
                  ODH_UI_TEXT_DIM);
    }
    y = PANEL_Y + 116;
    y = draw_wrapped(a, PANEL_X + 34, y, msg, F_BODY_B, ODH_UI_TEXT,
                     PANEL_W_IN - 68, 32, 3, PANEL_Y + PANEL_H_IN - 132);
    if (act && act[0])
        y = draw_wrapped(a, PANEL_X + 34, y + 6, act, F_BODY, ODH_UI_TEXT_DIM,
                         PANEL_W_IN - 68, 30, 2, PANEL_Y + PANEL_H_IN - 110);
    if (a->result_kind == INSTALLER_RESULT_FAILED && st && st->detail[0])
        draw_wrapped(a, PANEL_X + 34, y + 4, st->detail, F_SMALL, ODH_UI_TEXT_FAINT,
                     PANEL_W_IN - 68, 24, 2, PANEL_Y + PANEL_H_IN - 58);
    if (a->result_kind != INSTALLER_RESULT_FAILED)
        draw_text(a, PANEL_X + 34, PANEL_Y + PANEL_H_IN - 26,
                  "Recovery: `gdh rollback` restores the previous version; "
                  "`gdh uninstall --all` returns to factory state.",
                  F_SMALL, ODH_UI_TEXT_FAINT);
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
    fill_rect(a, PANEL_X, PANEL_Y, PANEL_W_IN, PANEL_H_IN, ODH_UI_CARD);
    fill_rect(a, PANEL_X, PANEL_Y, 8, PANEL_H_IN, ODH_UI_ACCENT);
    draw_text(a, PANEL_X + 34, PANEL_Y + 70, "PARKED ONLY", F_BIG, ODH_UI_ACCENT_HI);
    y = PANEL_Y + 118;
    draw_text(a, PANEL_X + 34, y, "Engine off or accessory with stable power. Do not drive.",
              F_BODY_B, ODH_UI_TEXT);
    y += 36;
    draw_text(a, PANEL_X + 34, y, "Do not turn the vehicle off until this finishes.",
              F_BODY_B, ODH_UI_TEXT);
    y += 46;
    switch (a->lifecycle_action) {
    case 3:
        verb = "Repair";
        draw_text(a, PANEL_X + 34, y, "Repair: finish or undo an interrupted operation?",
                  F_SECTION, ODH_UI_TEXT);
        y += 40;
        draw_wrapped(a, PANEL_X + 34, y,
                     "If a previous install, update, roll back or remove was cut off, it is "
                     "finished or safely undone. This does not change which version is "
                     "installed and does not fix files damaged outside of that.",
                     F_BODY, ODH_UI_TEXT_DIM, PANEL_W_IN - 68, 30, 4, PANEL_Y + PANEL_H_IN - 60);
        break;
    case 1:
        verb = "Roll back";
        draw_text(a, PANEL_X + 34, y, "Roll back: restore the previous version?", F_SECTION,
                  ODH_UI_TEXT);
        y += 40;
        draw_wrapped(a, PANEL_X + 34, y,
                     "The currently installed version is replaced by the one it upgraded from. "
                     "Nothing else on the car is touched.",
                     F_BODY, ODH_UI_TEXT_DIM, PANEL_W_IN - 68, 30, 3, PANEL_Y + PANEL_H_IN - 60);
        break;
    default:
        verb = "Remove";
        draw_text(a, PANEL_X + 34, y, "Remove: uninstall everything OpenDH installed?",
                  F_SECTION, ODH_UI_TEXT);
        y += 40;
        draw_wrapped(a, PANEL_X + 34, y,
                     "The unit returns to factory software, and the buttons that open OpenDH go "
                     "too. Setting it up again needs a developer.",
                     F_BODY, ODH_UI_TEXT_DIM, PANEL_W_IN - 68, 30, 3, PANEL_Y + PANEL_H_IN - 60);
        break;
    }
    {
        Item items[8];
        int n = screen_items(a, items, 8), i;
        snprintf(label, sizeof(label), "%s now", verb);
        for (i = 0; i < n; i++) {
            if (items[i].kind == IT_LIFECYCLE_RUN)
                draw_button(a, &items[i], label, focus_matches(&items[i], a), 1);
            else if (items[i].kind == IT_LIFECYCLE_CANCEL)
                draw_button(a, &items[i], "Cancel", focus_matches(&items[i], a), 0);
        }
    }
}

static void draw_lifecycle_running(App *a)
{
    int y;
    char line[96];
    fill_rect(a, PANEL_X, PANEL_Y, PANEL_W_IN, PANEL_H_IN, ODH_UI_CARD);
    fill_rect(a, PANEL_X, PANEL_Y, 8, PANEL_H_IN, ODH_UI_ACCENT);
    snprintf(line, sizeof(line), "%s...",
             a->lifecycle_action == 3 ? "Repairing" :
             (a->lifecycle_action == 1 ? "Rolling back" : "Removing"));
    draw_text(a, PANEL_X + 34, PANEL_Y + 68, line, F_H1, ODH_UI_TEXT);
    y = PANEL_Y + 112;
    draw_wrapped(a, PANEL_X + 34, y, "Please wait. Do not turn the vehicle off.",
                 F_BODY, ODH_UI_TEXT_DIM, PANEL_W_IN - 68, 32, 3, PANEL_Y + PANEL_H_IN - 60);
}

static void draw_lifecycle_result(App *a)
{
    const char *title;
    const char *msg;
    odh_rgb tcol, bar;
    const installer_lifecycle *lc = &a->lifecycle_result;
    Item items[8];
    int n, i, y;
    fill_rect(a, PANEL_X, PANEL_Y, PANEL_W_IN, PANEL_H_IN, ODH_UI_CARD);
    switch (lc->kind) {
    case INSTALLER_LIFECYCLE_DONE:
        title = a->lifecycle_action == 3 ? "Repair complete" :
                (a->lifecycle_action == 1 ? "Rolled back" : "Removed");
        tcol = COLOR_OK;
        bar = COLOR_OK;
        break;
    case INSTALLER_LIFECYCLE_STAGED:
        title = "Restart the unit to finish";
        tcol = ODH_UI_ACCENT_HI;
        bar = ODH_UI_ACCENT;
        break;
    case INSTALLER_LIFECYCLE_REFUSED:
        title = "Nothing was changed";
        tcol = COLOR_ERR;
        bar = COLOR_ERR;
        break;
    default:
        title = "Did not complete";
        tcol = COLOR_ERR;
        bar = COLOR_ERR;
        break;
    }
    fill_rect(a, PANEL_X, PANEL_Y, 8, PANEL_H_IN, bar);
    msg = lc->message[0] ? lc->message : "No result was reported.";
    draw_text(a, PANEL_X + 34, PANEL_Y + 72, title, F_H1, tcol);
    y = PANEL_Y + 116;
    y = draw_wrapped(a, PANEL_X + 34, y, msg, F_BODY_B, ODH_UI_TEXT,
                     PANEL_W_IN - 68, 32, 4, PANEL_Y + PANEL_H_IN - 60);
    if (lc->kind == INSTALLER_LIFECYCLE_FAILED)
        draw_wrapped(a, PANEL_X + 34, y + 6,
                     "Restart the unit; `gdh status` shows whether a transaction is still "
                     "interrupted, and `gdh recover` resumes it.",
                     F_SMALL, ODH_UI_TEXT_DIM, PANEL_W_IN - 68, 28, 2, PANEL_Y + PANEL_H_IN - 20);
    n = screen_items(a, items, 8);
    for (i = 0; i < n; i++) {
        if (items[i].kind == IT_SCAN)
            draw_button(a, &items[i], "Scan again", focus_matches(&items[i], a), 0);
        else if (items[i].kind == IT_EXIT)
            draw_button(a, &items[i], "Exit", focus_matches(&items[i], a), 0);
    }
}

static void draw(App *a)
{
    if (a->gpu) {
        odh_rgb bg = ODH_UI_BG;
        adgl_bind(&a->gl, NULL);
        adgl_blend(&a->gl, ADGL_BLEND_OVER);
        adgl_clear(&a->gl, odh_ui_f(bg.r), odh_ui_f(bg.g), odh_ui_f(bg.b));
    }
    draw_header(a);
    switch (a->scr) {
    case SCR_VIEW: draw_view(a); break;
    case SCR_CONFIRM: draw_confirm(a); break;
    case SCR_UPDATING: draw_updating(a); break;
    case SCR_RESULT: draw_result(a); break;
    case SCR_LIFECYCLE_CONFIRM: draw_lifecycle_confirm(a); break;
    case SCR_LIFECYCLE_RUNNING: draw_lifecycle_running(a); break;
    case SCR_LIFECYCLE_RESULT: draw_lifecycle_result(a); break;
    }
    if (a->scr == SCR_UPDATING || a->scr == SCR_LIFECYCLE_RUNNING)
        draw_text(a, MARGIN, 710,
                  "Leaving this screen does not cancel the operation. Keep the unit on.",
                  F_HINT, ODH_UI_TEXT_FAINT);
    else
        draw_text(a, MARGIN, 710,
                  "Turn the knob to move, push to select. Tap a button on screen. HOME: factory.",
                  F_HINT, ODH_UI_TEXT_FAINT);
    if (a->gpu) adgl_swap(&a->gl);
    else XFlush(a->dpy);
    a->dirty = 0;
}

/* --------------------------------------------------------------- setup ------ */

static XftFont *open_font(App *a, const FontSpec *s)
{
    char pat[160];
    XftFont *f;
    snprintf(pat, sizeof(pat),
             "%s:pixelsize=%d:antialias=true:rgba=none:hinting=true:hintstyle=hintslight",
             s->family, s->px);
    f = XftFontOpenName(a->dpy, a->screen, pat);
    if (f) return f;
    snprintf(pat, sizeof(pat), "Droid Sans:pixelsize=%d:antialias=true:rgba=none%s",
             s->px, s->bold ? ":weight=bold" : "");
    f = XftFontOpenName(a->dpy, a->screen, pat);
    if (f) return f;
    snprintf(pat, sizeof(pat), "DejaVu Sans:pixelsize=%d:antialias=true:rgba=none%s",
             s->px, s->bold ? ":weight=bold" : "");
    return XftFontOpenName(a->dpy, a->screen, pat);
}

static void load_fonts(App *a)
{
    int i;
    for (i = 0; i < F_COUNT; i++) a->fonts[i] = open_font(a, &FONT_SPECS[i]);
}

static void close_fonts(App *a)
{
    int i;
    for (i = 0; i < F_COUNT; i++) {
        if (a->fonts[i]) {
            XftFontClose(a->dpy, a->fonts[i]);
            a->fonts[i] = NULL;
        }
    }
}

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

int main(void)
{
    static App a;
    App *ap = &a;
    char msg[INSTALLER_TEXT_MAX];
    double next_check = 0, presented = -1;
    const char *env_gdh, *env_status;

    memset(ap, 0, sizeof(*ap));
    if (odh_app_init(&ap->app, APP_ID, ODH_APP_SINGLE | ODH_APP_PDEATHSIG, stdout) != 0)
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
    ap->vis = DefaultVisual(ap->dpy, ap->screen);
    ap->cmap = DefaultColormap(ap->dpy, ap->screen);
    if (odh_guard_camera_up(ap->dpy)) {
        odh_app_leave(&ap->app, ODH_LEAVE_CAMERA, "camera up at start");
        XCloseDisplay(ap->dpy);
        return odh_app_finish(&ap->app);
    }
    {
        XSetWindowAttributes swa;
        memset(&swa, 0, sizeof(swa));
        swa.override_redirect = True;
        swa.background_pixel = odh_ui_pixel(ODH_UI_BG);
        swa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | StructureNotifyMask;
        ap->win = XCreateWindow(ap->dpy, DefaultRootWindow(ap->dpy), 0, 0, ODH_UI_W, ODH_UI_H,
                                0, CopyFromParent, InputOutput, CopyFromParent,
                                CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
    }
    XStoreName(ap->dpy, ap->win, APP_WINDOW);
    ap->gc = XCreateGC(ap->dpy, ap->win, 0, NULL);
    XMapRaised(ap->dpy, ap->win);
    XSync(ap->dpy, False);
    odh_guard_init(&ap->guard, ap->dpy, ap->win);
    ap->gpu = adgl_init(&ap->gl, ap->dpy, ap->screen, ap->win, ODH_UI_W, ODH_UI_H) == 0;
    load_fonts(ap);
    if (!ap->gpu) ap->xft = XftDrawCreate(ap->dpy, ap->win, ap->vis, ap->cmap);
    printf("[odh] %s renderer: %s\n", APP_ID, ap->gpu ? "odh_gl (EGL/GLES2)" : "Xlib/Xft fallback");
    fflush(stdout);
    odh_input_open(&ap->in, APP_ID, stdout);
    odh_frame_init(&ap->fr, APP_ID, stdout, 30);

    env_gdh = getenv("ODH_GDH");
    env_status = getenv("ODH_GDH_STATUS");
    installer_default_gdh_path(env_gdh, ap->gdh_path, sizeof(ap->gdh_path));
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
    } else {
        start_scan(ap);
    }
    ap->in.require_release = 1;
    ap->dirty = 1;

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
        } else if (ap->lifecycle_proc.running && ap->lifecycle_proc.out_fd >= 0) {
            pfd[1].fd = ap->lifecycle_proc.out_fd;
            pfd[1].events = POLLIN;
            pfd[1].revents = 0;
            nfds = 2;
        }
        (void)poll(pfd, (nfds_t)nfds, 50);

        handle_xevents(ap, &ap->guard, &recheck);
        if (ap->app.reason) break;

        if (nfds == 2 && (pfd[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            if (ap->scan_proc.running) gdh_proc_drain(&ap->scan_proc);
            else if (ap->check_proc.running) gdh_proc_drain(&ap->check_proc);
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

        while (!ap->app.reason && odh_input_poll(&ap->in, &k))
            if (!odh_app_key(&ap->app, k.cls, k.code) && !ap->dirty && !recheck) handle_key(ap, &k);
        if (ap->dirty || recheck || tap_blocked(ap)) {
            ap->tap.armed = 0;
            odh_input_disarm(&ap->in);
        }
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
            if ((ap->scr == SCR_CONFIRM || ap->scr == SCR_LIFECYCLE_CONFIRM) &&
                presented != ap->screen_entered) {
                /* A contact made during a slow draw belongs to the previous page. */
                XEvent stale;
                XSync(ap->dpy, False);
                while (XCheckWindowEvent(ap->dpy, ap->win, ButtonPressMask | ButtonReleaseMask, &stale)) {}
                ap->tap.armed = 0;
                odh_input_disarm(&ap->in);
                presented = ap->screen_entered = odh_ui_now();
            }
            odh_frame_tick(&ap->fr);
        }
    }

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
    gdh_proc_finish_background(&ap->lifecycle_proc);
    gdh_proc_close(&ap->scan_proc);
    gdh_proc_close(&ap->check_proc);
    gdh_proc_close(&ap->update_proc);
    gdh_proc_close(&ap->lifecycle_proc);

    odh_input_close(&ap->in);
    if (ap->gpu) adgl_free(&ap->gl);
    if (ap->xft) XftDrawDestroy(ap->xft);
    close_fonts(ap);
    XFreeGC(ap->dpy, ap->gc);
    XDestroyWindow(ap->dpy, ap->win);
    XCloseDisplay(ap->dpy);
    return odh_app_finish(&ap->app);
}
