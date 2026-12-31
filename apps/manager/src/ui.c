/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* ui.c - see ui.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "ui.h"
#include "assets.h"
#include "heritage.h"
#include "setup_view.h"

static const char *const SCREEN_NAMES[] = {
    "loading", "home", "apps", "detail", "appinfo", "files", "review", "progress",
    "result", "updates", "recovery", "health", "confirm", "settings", "advanced",
    "history", "error", "welcome", "overview", "readiness", "welcome_back", "startup"
};

const char *ui_screen_name(ui_screen s) { return SCREEN_NAMES[s]; }

/* ------------------------------------------------------------ navigation --- */

static const mg_catalog *cat(const ui *u) { return &u->be->cat; }

static void focus(ui *u, ui_action act, int arg)
{
    u->focus_act = act;
    u->focus_arg = arg;
}

/* A drive pulled while it is being read can hold the read for half a minute. */
#define SLOW_READ_S 8.0

static int slow_read(const ui *u)
{
    return (u->be->op == OP_CHECK || u->be->op == OP_CATALOG || u->be->op == OP_PREVIEW) &&
           u->now - u->entered >= SLOW_READ_S;
}

static void enter(ui *u, ui_screen s)
{
    u->scr = s;
    u->entered = u->now;
    u->n_items = 0;
    u->show_details = 0;
    u->mode_asked = 0;
    u->dirty = 1;
    focus(u, A_NONE, 0);
}

static void push(ui *u, ui_screen s)
{
    if (u->depth < (int)(sizeof(u->stack) / sizeof(u->stack[0]))) u->stack[u->depth++] = u->scr;
    enter(u, s);
}

static void go_home(ui *u)
{
    u->depth = 0;
    u->picking = 0;
    u->removing_pick = 0;
    u->from_hint = 0;
    memset(u->picked, 0, sizeof(u->picked));
    enter(u, u->be->have_cat ? SC_HOME : SC_ERROR);
}

/* Home behind the screen being opened: Back returns to Home. */
static void with_home(ui *u, ui_screen s)
{
    u->depth = 0;
    u->stack[u->depth++] = SC_HOME;
    enter(u, s);
}

static void mark_welcome(ui *u)
{
    if (!be_welcome_seen(u->be)) be_welcome_mark(u->be);
}

static void toast(ui *u, const char *text)
{
    mg_copy(u->toast, sizeof(u->toast), text);
    u->toast_until = u->now + 4.0;
    u->dirty = 1;
}

static void reload(ui *u)
{
    u->hint_pkg = -1;
    u->hint_why[0] = 0;
    u->from_hint = 0;
    enter(u, SC_LOADING);
    if (be_catalog(u->be) == 0) u->rescan = 0;
    else if (u->be->op == OP_NONE) {
        u->rescan = 0;
        u->depth = 0;
        enter(u, SC_ERROR);
    }
    u->dirty = 1;
}

void ui_init(ui *u, backend *b)
{
    memset(u, 0, sizeof(*u));
    u->be = b;
    u->drives = be_drives(b, u->drive, sizeof(u->drive));
    u->first_load = 1;
    u->load_to = SC_HOME;
    enter(u, SC_LOADING);
    reload(u);
}

void ui_back(ui *u)
{
    if (slow_read(u)) { u->quit = 1; return; }     /* only reading: safe to leave */
    if (u->scr == SC_PROGRESS || u->scr == SC_LOADING || u->post_check) return;
    if (u->scr == SC_WELCOME || u->scr == SC_WELCOME_BACK) {
        /* Back leaves the first-run screens the same way "Not now"/"Done" do. */
        mark_welcome(u);
        go_home(u);
        return;
    }
    if (u->scr == SC_RESULT) { go_home(u); reload(u); return; }
    if (u->scr == SC_STARTUP && u->mode_asked) {     /* Back answers "no" */
        focus(u, A_MODE, u->mode_asked - 1);
        u->mode_asked = 0;
        u->dirty = 1;
        return;
    }
    if (u->scr == SC_APPS && u->picking) {
        u->picking = 0;
        memset(u->picked, 0, sizeof(u->picked));
        focus(u, A_NONE, 0);
        if (u->depth && u->stack[u->depth - 1] == SC_READY) {
            /* Opened from Readiness: go back there, not to the Apps list. */
            enter(u, u->stack[--u->depth]);
        } else {
            u->dirty = 1;
        }
        return;
    }
    if (u->scr == SC_REVIEW && u->be->op == OP_CHECK) be_close(u->be), u->be->op = OP_NONE;
    if (u->scr == SC_CONFIRM && u->be->op == OP_PREVIEW) be_close(u->be), u->be->op = OP_NONE;
    if (u->scr == SC_REVIEW && u->from_hint) {
        /* Cancelled: leave no ticks behind for the manual path. */
        u->from_hint = 0;
        memset(u->picked, 0, sizeof(u->picked));
    }
    if (u->scr == SC_HOME || u->scr == SC_ERROR || !u->depth) { u->quit = 1; return; }
    if (u->scr == SC_APPS) u->removing_pick = 0;
    {
        ui_screen s = u->stack[--u->depth];
        enter(u, s);
    }
}

/* ------------------------------------------------------------- changes ----- */

static int blocked(ui *u)
{
    const char *why = mg_change_blocker(cat(u));
    if (why) toast(u, why);
    return why != NULL;
}

static void now_utc(char *out, size_t n)
{
    time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, n, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static void remember(ui *u, const char *action, const mg_plan *p, const char *removed)
{
    char note[4096], now[24];
    now_utc(now, sizeof(now));
    if (mg_expect_write(cat(u), p, action, removed, now, note, sizeof(note)))
        be_note_write(u->be, note);
}

/* Plan -> review screen -> read-only check by gdh. */
static int plan_has(const ui *u, const char *id)
{
    const mg_catalog *c = cat(u);
    int k;
    for (k = 0; k < u->plan.count; k++)
        if (!strcmp(c->apps[u->plan.app[k]].id, id)) return 1;
    return 0;
}

static int updates_installed(const ui *u)
{
    const mg_catalog *c = cat(u);
    int k;
    for (k = 0; k < u->plan.count; k++)
        if (mg_installed(&c->apps[u->plan.app[k]])) return 1;
    return 0;
}

static void review(ui *u)
{
    if (blocked(u)) return;
    mg_resolve(cat(u), u->picked, &u->plan);
    if (!u->plan.count) return;
    /* An update of installed parts that leaves the Home screen alone can be made
     * now by the updatable engine; only the engine itself then needs a restart. */
    u->be->apply_now = !u->plan.home && updates_installed(u);
    if (u->be->core && u->be->apply_now && !plan_has(u, "engine")) u->plan.restart = 0;
    u->reviewed_sha[0] = 0;
    u->requested_count = 0;
    for (int i = 0; i < cat(u)->pkg_count; ++i)
        if (!strcmp(cat(u)->pkgs[i].path, u->plan.package))
            mg_copy(u->reviewed_sha, sizeof(u->reviewed_sha), cat(u)->pkgs[i].sha256);
    for (int i = 0; i < cat(u)->app_count; ++i)
        if (u->picked[i])
            mg_copy(u->requested[u->requested_count++], 64, cat(u)->apps[i].id);
    u->review_page = 0;
    u->checked = 0;
    push(u, SC_REVIEW);
    focus(u, A_CANCEL, 0);
    if (u->plan.blocker[0]) { u->checked = -1; return; }
    if (!mg_components(cat(u), &u->plan, u->plan_ids, sizeof(u->plan_ids)) ||
        be_check(u->be, u->plan.package, u->plan_ids) != 0)
        u->checked = -1;
}

/* i < 0: the OpenDH system update, every newer core part together. */
static void get_one(ui *u, int i)
{
    const mg_catalog *c = cat(u);
    int k;
    u->from_hint = 0;
    memset(u->picked, 0, sizeof(u->picked));
    if (i >= 0) u->picked[i] = 1;
    else
        for (k = 0; k < c->app_count; k++)
            u->picked[k] = mg_has_update(&c->apps[k]) && mg_app_category(&c->apps[k]) == MG_CAT_CORE;
    review(u);
}

static void update_all(ui *u)
{
    const mg_catalog *c = cat(u);
    const char *pkg = NULL;
    int i;
    u->from_hint = 0;
    memset(u->picked, 0, sizeof(u->picked));
    for (i = 0; i < c->app_count; i++) {
        mg_category cat = mg_app_category(&c->apps[i]);
        if (!mg_has_update(&c->apps[i])) continue;
        if (cat == MG_CAT_DEV || cat == MG_CAT_HIDDEN) continue;
        if (!pkg) pkg = c->apps[i].package;
        if (!strcmp(pkg, c->apps[i].package)) u->picked[i] = 1;
    }
    review(u);
}

/* Reads the drive again. 0: `choice` is what selection.json asks for, against the
 * package's bytes as they are now; otherwise u->hint_why says why not. */
static int read_choices(ui *u, pf_hint *hint, pf_choice *choice)
{
    const mg_catalog *c = cat(u);
    const char *package;
    const char *digest;
    if (u->hint_pkg == -2) {
        mg_copy(u->hint_why, sizeof(u->hint_why), "More than one update file has choices.");
        return -1;
    }
    if (u->hint_pkg < 0 || u->hint_pkg >= c->pkg_count) return -1;
    package = c->pkgs[u->hint_pkg].path;
    if (pf_load(package, hint) != 0) {
        mg_copy(u->hint_why, sizeof(u->hint_why), "The choices file could not be read.");
        return -1;
    }
    /* gdh verifies the reviewed digest again during check and on the inbox
     * copy. Never hash an entire removable drive file in the UI thread. */
    digest = c->pkgs[u->hint_pkg].sha256;
    return pf_select(c, package, digest, hint, choice, u->hint_why, sizeof(u->hint_why));
}

static void desktop_review(ui *u)
{
    pf_choice choice;
    if (blocked(u)) return;
    u->hint_why[0] = 0;
    u->dirty = 1;
    if (read_choices(u, &u->hint, &choice) != 0) return;
    memcpy(u->picked, choice.picked, sizeof(u->picked));
    u->hint_current = choice.current;
    u->from_hint = 1;
    review(u);
}

/* The drive can change between the review and the owner's Install. */
static int choices_unchanged(ui *u)
{
    pf_hint now;
    pf_choice choice;
    return read_choices(u, &now, &choice) == 0 && !memcmp(&now, &u->hint, sizeof(now)) &&
           !memcmp(choice.picked, u->picked, sizeof(u->picked));
}

/* The owner pressed Install on the confirmation screen. */
static void apply_install(ui *u)
{
    if (u->be->op != OP_NONE || u->checked != 1) return;
    if (u->from_hint && !choices_unchanged(u)) {
        go_home(u);
        mg_copy(u->hint_why, sizeof(u->hint_why),
                "The drive changed, so nothing was installed.");
        return;
    }
    u->checked = 0;   /* consume the approval even on launch failure */
    remember(u, "install", &u->plan, NULL);
    if (be_apply(u->be, u->plan.package, u->plan_ids) != 0) {
        ui_op_done(u, OP_APPLY);
        return;
    }
    u->depth = 0;
    enter(u, SC_PROGRESS);
}

/* ---- what stays ---------------------------------------------------------- */

#define KEPT_COLS 88        /* 1144 px of T_SMALL */
#define REVIEW_COLS 68      /* beside the status panel */
#define CONFIRM_LINES 4       /* list lines on a confirmation */
#define REVIEW_LINES 10       /* list lines on a review page of their own */
#define REVIEW_UNDER 3        /* list lines that fit under two app cards */

static char kept_text[INSTALLER_RETAIN_LINES][INSTALLER_LINE_MAX];

/* Lines naming every component and why. `only_kept`: a review page already
 * shows what is installed or updated. -1 when there is no complete list. */
static int kept_lines(const ui *u, int only_kept)
{
    static installer_retained part;
    const installer_retained *r = &u->be->retained;
    int i;
    if (!r->installed[0] || r->dropped) return -1;
    if (only_kept) {
        memset(&part, 0, sizeof(part));
        for (i = 0; i < r->count; i++)
            if (!strcmp(r->row[i].action, "keep")) part.row[part.count++] = r->row[i];
        r = &part;
    }
    return installer_retained_lines(r, only_kept ? REVIEW_COLS : KEPT_COLS, kept_text, INSTALLER_RETAIN_LINES);
}

static int confirm_pages(const ui *u)
{
    int n = kept_lines(u, 0);
    return n < 0 ? 0 : n ? (n + CONFIRM_LINES - 1) / CONFIRM_LINES : 1;
}

/* Review pages: the chosen apps, then what stays when it does not fit below. */
static int plan_pages(const ui *u) { return u->plan.count ? (u->plan.count + 3) / 4 : 1; }

static int kept_under(const ui *u, int kept)
{
    return kept > 0 && kept <= REVIEW_UNDER && u->plan.count - 4 * (plan_pages(u) - 1) <= 2;
}

static int review_pages(const ui *u)
{
    int n = u->checked > 0 ? kept_lines(u, 1) : 0;
    if (n <= 0 || kept_under(u, n)) return plan_pages(u);
    return plan_pages(u) + (n + REVIEW_LINES - 1) / REVIEW_LINES;
}

/* Reads what this confirmation would leave; nothing is written. */
static void list_after(ui *u)
{
    u->kept_page = u->kept_seen = 0;
    switch (u->confirm) {
    case CF_REMOVE_APP: be_preview(u->be, "uninstall", u->app_id); break;
    case CF_REMOVE_ALL: be_preview(u->be, "remove-all", NULL); break;
    case CF_UNDO:       be_preview(u->be, "rollback", NULL); break;
    case CF_REMOVE_ALL_2: break;          /* the same list, asked twice */
    default:            be_preview(u->be, "recover", NULL); break;
    }
}

static void ask(ui *u, ui_confirm what)
{
    u->confirm = what;
    if (u->scr != SC_CONFIRM) push(u, SC_CONFIRM);
    else { u->entered = u->now; u->dirty = 1; }
    focus(u, A_CANCEL, 0);
    list_after(u);
}

/* A confirmation opened on its own with Home behind it (retry from Result). */
static void open_confirm(ui *u, ui_confirm what)
{
    u->confirm = what;
    u->depth = 0;
    u->stack[u->depth++] = SC_HOME;
    enter(u, SC_CONFIRM);
    focus(u, A_CANCEL, 0);
    if (what == CF_REMOVE_ALL_2) u->confirm = CF_REMOVE_ALL;
    list_after(u);
}

static void retry_change(ui *u)
{
    if (u->confirm == CF_INSTALL) {
        const mg_catalog *c = cat(u);
        int i, pkg = -1;
        if (!u->post_known || blocked(u)) return;
        for (i = 0; i < c->pkg_count; ++i)
            if (!strcmp(c->pkgs[i].path, u->plan.package) && u->reviewed_sha[0] &&
                !strcmp(c->pkgs[i].sha256, u->reviewed_sha)) pkg = i;
        memset(u->picked, 0, sizeof(u->picked));
        for (i = 0; i < u->requested_count; ++i) {
            int j = mg_find(c, u->requested[i]);
            if (j < 0 || !mg_can_get(&c->apps[j]) ||
                strcmp(u->plan.package, c->apps[j].package)) break;
            u->picked[j] = 1;
        }
        u->hint_pkg = pkg;
        if (pkg < 0 || i != u->requested_count || !i || (u->from_hint && !choices_unchanged(u))) {
            go_home(u);
            reload(u);
            return;
        }
        u->depth = 0;
        enter(u, SC_HOME);
        review(u);
        return;
    }
    if (blocked(u)) return;
    open_confirm(u, u->confirm == CF_REMOVE_ALL_2 ? CF_REMOVE_ALL : u->confirm);
}

static int confirm_blocked(const ui *u, char *why, size_t n)
{
    int i;
    const char *b = mg_change_blocker(cat(u));
    why[0] = 0;
    if (u->confirm == CF_INSTALL) {
        if (b) { mg_copy(why, n, b); return 1; }
        if (!u->plan.count) { mg_copy(why, n, "Nothing is chosen for this change."); return 1; }
        if (u->plan.blocker[0]) { mg_copy(why, n, u->plan.blocker); return 1; }
        if (!u->plan.package[0] || access(u->plan.package, R_OK) != 0) {
            mg_copy(why, n, "The USB drive was removed. Insert it again, then go back.");
            return 1;
        }
        return 0;
    }
    if (u->be->op == OP_PREVIEW) { mg_copy(why, n, "Checking what stays on the car\xE2\x80\xA6"); return 1; }
    if (u->confirm == CF_REPAIR) return 0;
    if (u->confirm == CF_RESTORE) {
        char package[MG_PATH], ids[512], names[256];
        return !mg_restore_set(cat(u), package, sizeof(package), ids, sizeof(ids),
                               names, sizeof(names), why, n);
    }
    if (cat(u)->interrupted[0])
        b = "A previous change was interrupted. Open Recovery and recover it first.";
    else if (u->confirm == CF_UNDO || u->confirm == CF_REMOVE_ALL ||
             u->confirm == CF_REMOVE_ALL_2) b = cat(u)->staged[0] ?
        "A change is already waiting for a restart. Turn the car off and on again first." : NULL;
    if (b) { mg_copy(why, n, b); return 1; }
    if (u->confirm == CF_REMOVE_APP) {
        char names[160];
        i = mg_find(cat(u), u->app_id);
        if (i >= 0 && mg_needed_by(cat(u), i, names, sizeof(names))) {
            snprintf(why, n, "Remove %.159s first. It needs this app.", names);
            return 1;
        }
    }
    return 0;
}

static void confirm(ui *u)
{
    backend *b = u->be;
    char why[MG_TEXT];
    int rc = -1;
    if (b->op != OP_NONE || u->scr != SC_CONFIRM || confirm_blocked(u, why, sizeof(why))) return;
    /* Every component has been shown, or there is no approval. Repair only
     * finishes a change already approved, so a missing list does not stop it. */
    if (u->confirm != CF_REPAIR &&
        (!confirm_pages(u) || u->kept_seen < confirm_pages(u) - 1)) return;
    switch (u->confirm) {
    case CF_INSTALL:
        return;                 /* approved on Review, never here */
    case CF_REMOVE_ALL:
        ask(u, CF_REMOVE_ALL_2);
        return;
    case CF_REMOVE_APP:
        remember(u, "remove", NULL, u->app_id);
        rc = be_remove(b, u->app_id);
        break;
    case CF_REMOVE_ALL_2:
        remember(u, "remove-all", NULL, NULL);
        rc = be_remove_all(b);
        break;
    case CF_UNDO:
        remember(u, "undo", NULL, NULL);
        rc = be_undo(b);
        break;
    case CF_RESTORE: {
        /* Read again: the drive can change while the question is on screen. */
        char package[MG_PATH], ids[512], names[256];
        if (mg_restore_set(cat(u), package, sizeof(package), ids, sizeof(ids),
                           names, sizeof(names), why, sizeof(why)))
            rc = be_restore(b, package, ids);
        break;
    }
    case CF_REPAIR:
        remember(u, "repair", NULL, NULL);
        rc = be_repair(b);
        break;
    }
    u->depth = 0;
    if (rc != 0) {
        ui_op_done(u, u->confirm == CF_RESTORE ? OP_RESTORE :
                   u->confirm == CF_REMOVE_APP ? OP_REMOVE :
                   u->confirm == CF_REMOVE_ALL_2 ? OP_REMOVE_ALL :
                   u->confirm == CF_UNDO ? OP_UNDO : OP_REPAIR);
        return;
    }
    enter(u, SC_PROGRESS);
}

static void activate(ui *u, const ui_item *it)
{
    const mg_catalog *c = cat(u);
    switch (it->act) {
    case A_BACK:      ui_back(u); break;
    case A_EXIT:      u->quit = 1; break;
    case A_DESKTOP:   desktop_review(u); break;
    case A_SETUP:     push(u, SC_WELCOME); break;
    case A_GET_STARTED: push(u, SC_OVERVIEW); break;
    case A_NOT_NOW:
        mark_welcome(u);
        go_home(u);
        break;
    case A_CHECK_CAR: push(u, SC_READY); break;
    case A_CHOOSE:
        if (blocked(u)) break;
        u->picking = 1;
        u->filter = MG_ALL;
        u->page = 0;
        focus(u, A_NONE, 0);
        push(u, SC_APPS);
        break;
    case A_CHECK_AGAIN:
        u->load_to = SC_READY;
        u->depth = 0;
        enter(u, SC_LOADING);
        reload(u);
        break;
    case A_OPEN_APPS:
        mark_welcome(u);
        if (mg_count_user_apps(c) > 0) with_home(u, SC_APPS);
        else with_home(u, SC_OVERVIEW);
        break;
    case A_REVIEW_PAGE:
        u->review_page = it->arg;
        focus(u, A_CANCEL, 0);
        u->entered = u->now;
        u->dirty = 1;
        break;
    case A_RECHECK:
        u->entered = u->now;
        u->post_check = be_catalog(u->be) == 0;
        if (!u->post_check) u->be->res = u->post_res;
        u->n_items = 0;
        u->dirty = 1;
        break;
    case A_RETRY:     retry_change(u); break;
    case A_BACK_APPS:
        memset(u->picked, 0, sizeof(u->picked));
        u->from_hint = 0;
        u->picking = 0;
        u->removing_pick = 0;
        with_home(u, SC_APPS);
        break;
    case A_RECOVERY_GO:
        if (u->scr == SC_WELCOME_BACK) mark_welcome(u);
        u->picking = 0;
        u->removing_pick = 0;
        with_home(u, SC_RECOVERY);
        break;
    case A_APPS:      u->filter = MG_ALL; u->page = 0; push(u, SC_APPS); break;
    case A_UPDATES:   push(u, SC_UPDATES); break;
    case A_RECOVERY:  push(u, SC_RECOVERY); break;
    case A_SETTINGS:  push(u, SC_SETTINGS); break;
    case A_STARTUP:   be_startup_read(u->be, &u->startup); u->wheel = be_wheel_active(u->be);
                      u->icons = be_icons_disabled();
                      push(u, SC_STARTUP); break;
    case A_MODE:      /* never changes anything by itself */
        if (it->arg == (int)u->startup.mode && !u->startup.unreadable) break;
        u->mode_asked = it->arg + 1;
        u->entered = u->now;
        focus(u, A_MODE_KEEP, 0);
        u->dirty = 1;
        break;
    case A_ICONS_ON:  u->icons = be_icons_retry() == 0 ? 2 : 3; u->dirty = 1;
                      focus(u, A_RECOVERY, 0); break;
    case A_MODE_KEEP: focus(u, A_MODE, u->mode_asked - 1); u->mode_asked = 0; u->dirty = 1; break;
    case A_MODE_SWITCH:
        if (!u->mode_asked) break;
        if (be_startup_write(u->be, (st_mode)(u->mode_asked - 1)) != 0)
            toast(u, "The choice could not be saved. Nothing changed.");
        be_startup_read(u->be, &u->startup);
        u->mode_asked = 0;
        focus(u, A_NONE, 0);
        u->dirty = 1;
        break;
    case A_FILTER:    u->filter = (mg_filter)it->arg; u->page = 0; u->dirty = 1; break;
    case A_PREV:      if (u->page > 0) u->page--; u->dirty = 1; break;
    case A_NEXT:      u->page++; u->dirty = 1; break;
    case A_APP:
        if (u->picking) {
            char why[MG_TEXT];
            if (u->picked[it->arg]) u->picked[it->arg] = 0;
            else if (!mg_can_get(&c->apps[it->arg]))
                toast(u, mg_installed(&c->apps[it->arg]) ? "Already installed."
                                                         : "This app does not work on this car.");
            else if (mg_pick_blocked(c, u->picked, it->arg, why, sizeof(why))) toast(u, why);
            else u->picked[it->arg] = 1;
            u->dirty = 1;
        } else {
            mg_copy(u->app_id, sizeof(u->app_id), c->apps[it->arg].id);
            if (u->removing_pick && mg_installed(&c->apps[it->arg])) ask(u, CF_REMOVE_APP);
            else push(u, SC_DETAIL);
        }
        break;
    case A_PICK_MODE:
        if (blocked(u)) break;
        u->picking = 1;
        u->filter = MG_ALL;
        u->page = 0;
        focus(u, A_NONE, 0);
        u->dirty = 1;
        break;
    case A_PICK_CANCEL: ui_back(u); break;
    case A_REVIEW:     review(u); break;
    case A_GET:        get_one(u, it->arg); break;
    case A_UPDATE_ONE: get_one(u, it->arg); break;
    case A_UPDATE_ALL: update_all(u); break;
    case A_REMOVE:
        mg_copy(u->app_id, sizeof(u->app_id), c->apps[it->arg].id);
        ask(u, CF_REMOVE_APP);
        break;
    case A_APPINFO:   push(u, SC_APPINFO); break;
    case A_FILES:     push(u, SC_FILES); break;
    case A_INSTALL: {
        /* Review is the approval: read the drive and the unit once more. */
        char why[MG_TEXT];
        if (u->checked != 1 || u->review_page + 1 < review_pages(u)) break;
        u->confirm = CF_INSTALL;
        if (confirm_blocked(u, why, sizeof(why))) toast(u, why);
        else apply_install(u);
        break;
    }
    case A_KEPT_PAGE: {
        int pages = confirm_pages(u);
        if (pages > 1) {
            u->kept_page = (u->kept_page + 1) % pages;
            if (u->kept_page > u->kept_seen) u->kept_seen = u->kept_page;
            u->entered = u->now;
            u->dirty = 1;
        }
        break;
    }
    case A_CANCEL:    ui_back(u); break;
    case A_DONE:      ui_back(u); break;
    case A_DETAILS:   u->show_details = !u->show_details; u->dirty = 1; break;
    case A_HEALTH:    u->load_to = SC_HEALTH; reload(u); break;
    case A_REPAIR:    ask(u, CF_REPAIR); break;
    case A_RESTORE:   ask(u, CF_RESTORE); break;
    case A_UNDO:
        if (!c->undo) toast(u, "There is no earlier change to go back to.");
        else ask(u, CF_UNDO);
        break;
    case A_REMOVE_PICK:
        if (!c->installed) { toast(u, "No apps are installed."); break; }
        u->removing_pick = 1;
        u->filter = MG_INSTALLED;
        u->page = 0;
        push(u, SC_APPS);
        break;
    case A_REMOVE_ALL:
        if (!c->installed) toast(u, "Nothing from OpenDH is installed.");
        else ask(u, CF_REMOVE_ALL);
        break;
    case A_CONFIRM:   confirm(u); break;
    case A_RESCAN:
        u->load_to = SC_HOME;
        u->depth = 0;
        enter(u, SC_LOADING);
        reload(u);
        break;
    case A_ADVANCED:  push(u, SC_ADVANCED); break;
    case A_HISTORY:   push(u, SC_HISTORY); break;
    case A_REPORT:
        if (!u->drive[0]) toast(u, "Insert a USB drive to save the report.");
        else if (be_report(u->be, u->drive) == 0) { toast(u, "Saving the report\xE2\x80\xA6"); }
        break;
    default: break;
    }
}

int ui_guarded(const ui *u)
{
    if (u->post_check) return !slow_read(u);
    return (u->scr == SC_CONFIRM || u->scr == SC_REVIEW || u->scr == SC_RESULT ||
            (u->scr == SC_STARTUP && u->mode_asked)) &&
           u->now - u->entered < UI_GUARD_S;
}

void ui_tap(ui *u, int x, int y)
{
    int i;
    if (ui_guarded(u)) return;
    for (i = u->n_items - 1; i >= 0; i--) {
        ui_item it = u->items[i];
        if (x < it.x || x >= it.x + it.w || y < it.y || y >= it.y + it.h) continue;
        focus(u, it.act, it.arg);
        u->dirty = 1;
        activate(u, &it);
        return;
    }
}

static int focus_index(const ui *u)
{
    int i;
    for (i = 0; i < u->n_items; i++)
        if (u->items[i].act == u->focus_act && u->items[i].arg == u->focus_arg) return i;
    return -1;
}

void ui_rotate(ui *u, int step)
{
    int i = focus_index(u), n = u->n_items;
    if (!n || !step) return;
    i = i < 0 ? 0 : (i + (step > 0 ? 1 : -1) + n) % n;
    focus(u, u->items[i].act, u->items[i].arg);
    u->dirty = 1;
}

void ui_press(ui *u)
{
    int i = focus_index(u);
    ui_item it;
    if (ui_guarded(u) || i < 0) return;
    it = u->items[i];
    activate(u, &it);
}

void ui_op_done(ui *u, be_op op)
{
    backend *b = u->be;
    u->dirty = 1;
    if (u->quit) return;
    if (op == OP_CATALOG && u->post_check) {
        u->post_check = 0;
        u->post_known = b->res.outcome == RES_OK;
        u->n_items = 0;
        focus(u, A_DONE, 0);
        b->res = u->post_res;
        u->rescan = 0;
        u->entered = u->now;
        return;
    }
    if (op == OP_CATALOG) {
        ui_screen to = SC_HOME;
        if (b->res.outcome != RES_OK) {
            u->depth = 0;
            enter(u, SC_ERROR);
            return;
        }
        {
            char note[4096];
            int r;
            u->verified = 0;
            u->restart_due = be_note_read(b, note, sizeof(note));
            r = u->restart_due ? 0 : mg_expect_check(&b->cat, note);
            if (r) {
                u->verified = r;
                be_note_clear(b);
            }
        }
        memset(u->picked, 0, sizeof(u->picked));       /* indexes may have moved */
        {
            int i;
            u->hint_pkg = -1;
            for (i = 0; i < b->cat.pkg_count; i++)
                if (!strcmp(b->cat.pkgs[i].status, "ok") && pf_present(b->cat.pkgs[i].path))
                    u->hint_pkg = u->hint_pkg == -1 ? i : -2;
        }
        u->picking = 0;
        u->page = 0;
        to = u->load_to;
        u->load_to = SC_HOME;
        if (u->first_load) {
            u->first_load = 0;
            if (be_welcome_seen(b)) {
                to = SC_HOME;
            } else if (b->cat.installed &&
                       (u->verified != 0 || u->restart_due || b->cat.staged[0] ||
                        b->cat.interrupted[0] || b->cat.problem_count)) {
                to = SC_WELCOME_BACK;
            } else if (b->cat.installed && mg_count_user_apps(&b->cat) > 0) {
                to = SC_WELCOME_BACK;
            } else {
                to = SC_WELCOME;          /* first run before any apps are chosen */
            }
        }
        u->depth = 0;
        if (to == SC_READY || to == SC_OVERVIEW || to == SC_HEALTH)
            u->stack[u->depth++] = SC_HOME;
        if (to == SC_HEALTH) u->stack[u->depth++] = SC_RECOVERY;
        enter(u, to);
    } else if (op == OP_CHECK) {
        if (u->scr != SC_REVIEW) return;
        u->n_items = 0;
        focus(u, A_CANCEL, 0);
        u->checked = b->res.outcome == RES_OK ? 1 : -1;
        u->entered = u->now;          /* guard the moment Install turns on */
    } else if (op == OP_PREVIEW) {
        if (u->scr == SC_CONFIRM) u->entered = u->now;   /* guard the moment approval appears */
    } else if (op == OP_REPORT) {
        toast(u, b->res.message);
    } else {
        if (op == OP_APPLY && b->res.outcome == RES_OK && u->plan.home) {
            /* gdh installs right away, but a Home screen change appears at the
             * next start: say so, and check it then. */
            b->res.outcome = RES_RESTART;
            mg_copy(b->res.title, sizeof(b->res.title), "Restart to finish");
            mg_copy(b->res.message, sizeof(b->res.message),
                    "Installed. The Home screen updates when the screen starts again.");
            mg_copy(b->res.action, sizeof(b->res.action),
                    "Turn the car off and on, then open Manager to check it.");
        }
        if (op == OP_APPLY && b->res.outcome == RES_RESTART && plan_has(u, "engine")) {
            mg_copy(b->res.title, sizeof(b->res.title), "Restart to finish the update");
            mg_copy(b->res.message, sizeof(b->res.message),
                    "OpenDH is confirmed when the car starts again. If it cannot start "
                    "properly, the version before comes back.");
        }
        if (b->res.outcome == RES_FAILED || b->res.outcome == RES_CURRENT ||
            b->res.outcome == RES_OK)
            be_note_clear(b);
        u->depth = 0;
        enter(u, SC_RESULT);
        focus(u, b->res.outcome == RES_FAILED ? A_RETRY : A_DONE, 0);
        u->result_op = op;
        u->post_known = u->post_check = 0;
        if (b->res.outcome == RES_FAILED || op == OP_RESTORE) {
            u->post_res = b->res;
            if (be_catalog(b) == 0) u->post_check = 1;
            else b->res = u->post_res;
        }
    }
}

void ui_tick(ui *u, double now)
{
    char drive[INSTALLER_PATH_MAX];
    int n;
    static double next_drive;
    u->now = now;
    if (now >= next_drive) {
        next_drive = now + 1.0;
        n = be_drives(u->be, drive, sizeof(drive));
        if (n != u->drives || strcmp(drive, u->drive)) {
            toast(u, n > u->drives ? "USB drive connected" : "USB drive removed");
            u->drives = n;
            mg_copy(u->drive, sizeof(u->drive), drive);
            if (u->scr != SC_PROGRESS && u->scr != SC_RESULT) u->rescan = 1;
        }
    }
    if (u->rescan && u->be->op == OP_NONE && u->scr != SC_PROGRESS && u->scr != SC_RESULT) {
        if (u->scr == SC_READY || u->scr == SC_OVERVIEW || u->scr == SC_WELCOME ||
            u->scr == SC_WELCOME_BACK)
            u->load_to = u->scr;
        else
            u->load_to = SC_HOME;
        u->depth = 0;
        u->picking = 0;
        enter(u, SC_LOADING);
        reload(u);
    }
    if (u->toast[0] && now >= u->toast_until) { u->toast[0] = 0; u->dirty = 1; }
    if ((u->scr == SC_LOADING || u->scr == SC_PROGRESS ||
         (u->scr == SC_RESULT && u->post_check) ||
         (u->scr == SC_REVIEW && !u->checked)) && now - u->anim >= 0.12) {
        u->anim = now;
        u->dirty = 1;
    }
}

/* ================================================================ drawing == */

static const cv_art *art(const char *name)
{
    int i;
    for (i = 0; i < ART_COUNT; i++)
        if (!strcmp(ART[i].name, name)) return &ART[i];
    return NULL;
}

static void icon(cv *c, const char *name, int x, int y, int size, int alpha)
{
    const cv_art *a = art(name);
    if (!a) a = art("grid");
    cv_image(c, x, y, size, size, a, alpha);
}

static const char *app_icon(const mg_app *a)
{
    if (!strcmp(a->id, "manager")) return "settings";
    if (!strcmp(a->id, "installer")) return "recovery";
    return a->icon[0] && art(a->icon) ? a->icon : "grid";
}

static ui_item *hit(ui *u, ui_action act, int arg, int x, int y, int w, int h)
{
    ui_item *it = &u->items[u->n_items < UI_MAX_ITEMS ? u->n_items++ : UI_MAX_ITEMS - 1];
    it->act = act;
    it->arg = arg;
    it->x = x; it->y = y; it->w = w; it->h = h;
    return it;
}

static int focused(const ui *u, ui_action act, int arg)
{
    return u->focus_act == act && u->focus_arg == arg;
}

static void focus_ring(cv *c, int x, int y, int w, int h, int r)
{
    cv_glow(c, x, y, w, h, r, 16, C_AMBER, 150);
    cv_ring(c, x, y, w, h, r, 3, C_AMBER_HI, 255);
}

static void card(cv *c, int x, int y, int w, int h, int r)
{
    cv_glow(c, x, y + 8, w, h, r, 14, 0x000000, 110);
    cv_round(c, x, y, w, h, r, C_CARD, C_CARD_LO, 255);
    cv_ring(c, x, y, w, h, r, 1, C_SNOW, 26);
}

enum { BTN_PLAIN = 0, BTN_PRIMARY, BTN_DANGER, BTN_OFF };

static void button(ui *u, cv *c, ui_action act, int arg, int x, int y, int w, int h,
                   const char *label, int style)
{
    int f = style != BTN_OFF && focused(u, act, arg), r = 18;
    uint32_t fg = C_SNOW;
    if (style == BTN_PRIMARY) {
        cv_round(c, x, y, w, h, r, 0xFFA820, C_AMBER, 255);
        fg = C_CHARCOAL;
    } else if (style == BTN_DANGER) {
        cv_round(c, x, y, w, h, r, 0x5A2724, 0x461E1C, 255);
        cv_ring(c, x, y, w, h, r, 2, C_BAD, 220);
    } else {
        cv_round(c, x, y, w, h, r, 0x2D3642, 0x222A34, 255);
        cv_ring(c, x, y, w, h, r, 1, C_SNOW, 34);
        if (style == BTN_OFF) fg = C_FAINT;
    }
    if (f) {
        cv_glow(c, x, y, w, h, r, 16, C_AMBER, 170);
        if (style == BTN_PRIMARY) cv_ring(c, x, y, w, h, r, 4, C_SNOW, 255);
        else cv_ring(c, x, y, w, h, r, 3, C_AMBER_HI, 255);
    }
    text_center(c, x + w / 2, y + h / 2 + 10, T_BUTTON, label, fg, w - 24);
    if (style != BTN_OFF) hit(u, act, arg, x, y, w, h);
}

static int chip(cv *c, int right, int y, const char *label, uint32_t colour)
{
    int w = text_width(T_SMALL_B, label) + 40, x = right - w;
    cv_round(c, x, y, w, 36, 18, C_GRAPHITE, C_GRAPHITE, 235);
    cv_round(c, x + 13, y + 14, 9, 9, 4, colour, colour, 255);
    text_draw(c, x + 29, y + 25, T_SMALL_B, label, C_SILVER);
    return w;
}

static void background(cv *c)
{
    /* The same every frame, and the largest thing drawn: render it once. */
    static uint32_t cache[UI_W * UI_H];
    static int ready;
    if (!ready) {
        cv_vgrad(c, 0, 0, UI_W, UI_H, 0x151B23, 0x080B10);
        cv_light(c, 80, -40, 620, C_AMBER, 30);
        cv_light(c, 1180, 760, 620, 0x3A4654, 70);
        memcpy(cache, c->px, sizeof(cache));
        ready = 1;
        return;
    }
    memcpy(c->px, cache, sizeof(cache));
}

static void usb_chip(const ui *u, cv *c)
{
    chip(c, UI_W - 40, 46, u->drives ? "USB drive connected" : "No USB drive",
         u->drives ? C_OK : C_FAINT);
}

static void header(ui *u, cv *c, const char *title, const char *sub)
{
    button(u, c, A_BACK, 0, 32, 28, 96, 76, "", BTN_PLAIN);
    icon(c, "back", 56, 42, 48, 255);
    text_fit(c, 156, sub ? 66 : 80, T_TITLE, title, C_SNOW, 760);
    if (sub) text_fit(c, 156, 100, T_SMALL, sub, C_DIM, 760);
    usb_chip(u, c);
}

static void parked(cv *c, int y)
{
    cv_round(c, 40, y, 1200, 56, 16, 0x3A2806, 0x32220A, 255);
    icon(c, "warning", 58, y + 10, 36, 255);
    text_draw(c, 108, y + 37, T_BODY_B,
              "Park first. Keep the car on until this is finished.", C_AMBER_HI);
}

static void empty_state(cv *c, const char *art_name, const char *title, const char *body,
                        int y)
{
    icon(c, art_name, UI_W / 2 - 60, y, 120, 255);
    text_center(c, UI_W / 2, y + 178, T_TITLE, title, C_SNOW, 1100);
    text_wrap(c, UI_W / 2, y + 224, T_BODY, body, C_DIM, 800, 36, 3, 1);
}

/* ------------------------------------------------------------------ home --- */

/* The OpenDH tiles on the factory Home screen come with Home & launcher. */
static sv_find find_now(const ui *u)
{
    const mg_catalog *c = cat(u);
    int j = mg_find(c, "home-route");
    if (j >= 0 && mg_installed(&c->apps[j]))
        return c->mounted ? SV_FIND_HOME : SV_FIND_AFTER_RESTART;
    return c->installed ? SV_FIND_UNKNOWN : SV_FIND_AFTER_SETUP;
}

static void home_status(const ui *u, const char **art_name, char *title, size_t nt,
                        char *sub, size_t ns, uint32_t *tone)
{
    const mg_catalog *c = cat(u);
    int updates = mg_count_owner_updates(c), apps = mg_count_user_apps(c);
    int fresh = mg_count_user_available(c);
    *art_name = "check";
    *tone = C_OK;
    snprintf(title, nt, "No problems found");
    if (u->hint_pkg != -1) snprintf(sub, ns, "%d installed. Files match.", apps);
    else snprintf(sub, ns, "%d app%s installed. Installed files match.", apps,
                  apps == 1 ? "" : "s");
    if (u->verified < 0 && mg_rolled_back(c)) {
        *art_name = "warning"; *tone = C_AMBER;
        snprintf(title, nt, "The update did not start properly");
        snprintf(sub, ns, "The version before is back. Apps and settings are unchanged.");
    } else if (c->interrupted[0]) {
        *art_name = "warning"; *tone = C_AMBER;
        snprintf(title, nt, "A change was interrupted");
        snprintf(sub, ns, "Open Recovery and finish it.");
    } else if (c->problem_count) {
        *art_name = "warning"; *tone = C_AMBER;
        snprintf(title, nt, "Something needs attention");
        snprintf(sub, ns, "Some installed files have changed. Open Recovery.");
    } else if (c->staged[0] || u->restart_due) {
        *art_name = "restart"; *tone = C_AMBER;
        snprintf(title, nt, "Restart to finish");
        snprintf(sub, ns, "Turn the car off and on again to complete your change.");
    } else if (c->pending[0]) {
        *art_name = "restart"; *tone = C_AMBER;
        snprintf(title, nt, "Checking the last update");
        snprintf(sub, ns, "It is confirmed after a restart.");
    } else if (updates) {
        *art_name = "updates"; *tone = C_AMBER;
        snprintf(title, nt, "%d update%s ready", updates, updates == 1 ? "" : "s");
        if (u->hint_pkg != -1) snprintf(sub, ns, "%d installed. Updates on USB.", apps);
        else snprintf(sub, ns, "%d app%s installed. Updates are on your USB drive.", apps,
                      apps == 1 ? "" : "s");
    } else if (!c->installed) {
        *art_name = "usb"; *tone = C_AMBER;
        snprintf(title, nt, "OpenDH is not installed");
        snprintf(sub, ns, "Insert your OpenDH USB drive to set it up.");
    } else if (!apps) {
        *art_name = fresh ? "apps" : "usb"; *tone = C_AMBER;
        snprintf(title, nt, fresh ? "Ready to add apps" : "No apps yet");
        if (fresh) snprintf(sub, ns, "%d app%s on your USB drive. Open Apps to choose.",
                            fresh, fresh == 1 ? "" : "s");
        else snprintf(sub, ns, "Insert your OpenDH USB drive to add apps.");
    } else if (fresh) {
        /* the desktop-choices button shares this line: keep it short then */
        if (u->hint_pkg != -1) snprintf(sub, ns, "%d installed, %d more on USB.", apps, fresh);
        else snprintf(sub, ns, "%d app%s installed. %d more on your USB drive.", apps,
                      apps == 1 ? "" : "s", fresh);
    }
}

static void home(ui *u, cv *c)
{
    static const struct { ui_action act; const char *art, *name, *sub; } T[4] = {
        { A_APPS, "apps", "Apps", "Add or remove" },
        { A_UPDATES, "updates", "Updates", "Newer versions" },
        { A_RECOVERY, "recovery", "Recovery", "Fix or undo" },
        { A_SETTINGS, "settings", "About", "Details and history" },
    };
    const mg_catalog *m = cat(u);
    const char *a;
    char title[96], sub[160], ver[48];
    uint32_t tone;
    int i, updates = mg_count_owner_updates(m);

    icon(c, "mark", 40, 26, 80, 255);
    cv_image(c, 134, 44, 188, 188 * art("wordmark")->h / art("wordmark")->w, art("wordmark"), 255);
    snprintf(ver, sizeof(ver), "Manager %s", MANAGER_VERSION);
    text_draw(c, 340, 74, T_SMALL, ver, C_FAINT);
    usb_chip(u, c);

    card(c, 40, 134, 1200, 196, 28);
    home_status(u, &a, title, sizeof(title), sub, sizeof(sub), &tone);
    cv_light(c, 152, 232, 96, tone, 70);
    icon(c, a, 96, 176, 112, 255);
    text_fit(c, 256, 222, T_HERO, title, C_SNOW, 940);
    if (u->hint_why[0])
        text_wrap(c, 256, 268, T_BODY, u->hint_why, C_AMBER_HI, 520, 34, 2, 0);
    else
        text_fit(c, 256, 268, T_BODY, sub, C_DIM, u->hint_pkg == -1 ? 940 : 520);
    if (u->verified)
        chip(c, 1216, 150, u->verified > 0 ? "Your changes were applied and checked"
                                           : "A change did not take effect",
             u->verified > 0 ? C_OK : C_BAD);
    if (!u->focus_act) focus(u, A_APPS, 0);
    for (i = 0; i < 4; i++) {
        int x = 40 + i * 304, y = 356, w = 288, h = 292, f = focused(u, T[i].act, 0);
        card(c, x, y, w, h, 26);
        if (f) focus_ring(c, x, y, w, h, 26);
        cv_light(c, x + w / 2, y + 104, 110, C_AMBER, f ? 80 : 34);
        icon(c, T[i].art, x + w / 2 - 60, y + 44, 120, 255);
        text_center(c, x + w / 2, y + 222, T_LARGE, T[i].name, C_SNOW, w - 24);
        text_center(c, x + w / 2, y + 260, T_SMALL, T[i].sub, C_DIM, w - 24);
        if (T[i].act == A_UPDATES && updates) {
            char n[8];
            snprintf(n, sizeof(n), "%d", updates);
            cv_round(c, x + w - 70, y + 18, 48, 48, 24, C_AMBER_HI, C_AMBER, 255);
            text_center(c, x + w - 46, y + 52, T_BUTTON, n, C_CHARCOAL, 44);
        }
        hit(u, T[i].act, 0, x, y, w, h);
    }
    if (u->hint_pkg != -1)
        button(u, c, A_DESKTOP, 0, 796, 246, 420, 68, "Review desktop choices", BTN_PLAIN);
    /* Offered until onboarding is done; afterwards it lives under About. */
    /* Not while the unit is being re-read: what is shown would be from before. */
    if (u->be->op != OP_CATALOG && !be_welcome_seen(u->be) && !mg_count_user_apps(m) &&
        !m->staged[0] && !m->interrupted[0] && !u->restart_due)
        button(u, c, A_SETUP, 0, 40, 648, 232, 64, "Get started", BTN_PLAIN);
    text_center(c, UI_W / 2, 694, T_SMALL, "HOME returns to the car screens", C_FAINT, 800);
}

/* ------------------------------------------------------------------ apps --- */

static void app_state(const mg_app *a, char *out, size_t n, uint32_t *col)
{
    *col = C_DIM;
    if (mg_has_update(a)) { snprintf(out, n, "Update ready"); *col = C_AMBER_HI; }
    else if (mg_installed(a)) { snprintf(out, n, "Installed"); *col = C_OK; }
    else if (!a->compatible) { snprintf(out, n, "Not for this car"); *col = C_BAD; }
    else snprintf(out, n, "On USB drive");
}

static void apps(ui *u, cv *c)
{
    static const char *const F[4] = { "All", "Installed", "New on USB", "Updates" };
    const mg_catalog *m = cat(u);
    int list[MG_MAX_APPS], n = 0, i, pages, bad = 0, npick = 0;
    char note[MG_TEXT];
    mg_plan plan;

    note[0] = 0;
    if (u->picking) {
        int core = 0, req = 0;
        mg_resolve(m, u->picked, &plan);
        for (i = 0; i < plan.count; i++) {
            if (plan.added_for[i] == -2) core++;
            else if (plan.added_for[i] >= 0) req++;
        }
        if (core && req)
            snprintf(note, sizeof(note), "Anything these apps need is listed separately on Review.");
        else if (core)
            snprintf(note, sizeof(note), "Required OpenDH components are listed separately on Review.");
        else if (req) {
            for (i = 0; i < plan.count && plan.added_for[i] < 0; i++) ;
            snprintf(note, sizeof(note), "%s will be added too: %s needs it.",
                     m->apps[plan.app[i]].name, m->apps[plan.added_for[i]].name);
        }
    }
    header(u, c, u->picking ? "Choose apps to install" :
                 u->removing_pick ? "Remove an app" : "Apps",
           !u->picking ? NULL : note[0] ? note : "Only the apps you choose are added.");
    for (i = 0; i < 4; i++) {
        int x = 40 + i * 232, sel = u->filter == (mg_filter)i;
        cv_round(c, x, 128, 220, 68, 34, sel ? 0x4A3310 : 0x1E252F, sel ? 0x3D2A0D : 0x1A2029, 255);
        cv_ring(c, x, 128, 220, 68, 34, sel ? 2 : 1, sel ? C_AMBER : C_SNOW, sel ? 255 : 30);
        if (focused(u, A_FILTER, i)) focus_ring(c, x, 128, 220, 68, 34);
        text_center(c, x + 110, 171, T_BODY_B, F[i], sel ? C_SNOW : C_DIM, 200);
        if (!u->removing_pick) hit(u, A_FILTER, i, x, 128, 220, 68);
    }
    for (i = 0; i < m->app_count; i++)
        if ((mg_installed(&m->apps[i]) || mg_can_get(&m->apps[i])) &&
            mg_app_category(&m->apps[i]) == MG_CAT_APP &&
            mg_matches(&m->apps[i], u->filter) && !(u->removing_pick && m->apps[i].protected_))
            list[n++] = i;
    for (i = 0; i < m->pkg_count; i++) bad += strcmp(m->pkgs[i].status, "ok") != 0;
    if (bad) {
        char b[64];
        snprintf(b, sizeof(b), "%d file problem%s", bad, bad == 1 ? "" : "s");
        button(u, c, A_FILES, 0, 968, 128, 272, 68, b, BTN_PLAIN);
    }
    if (!n) {
        if (u->filter == MG_UPDATES)
            empty_state(c, "check", "Everything is up to date",
                        "New versions on a USB drive show up here.", 236);
        else if (u->filter == MG_INSTALLED)
            empty_state(c, "apps", "No apps installed yet",
                        "Choose apps from your OpenDH USB drive.", 236);
        else if (!u->drives)
            empty_state(c, "usb", "No USB drive",
                        "Put the OpenDH file in a folder named OpenDH on a USB drive, then "
                        "plug it into the front USB port.", 236);
        else if (!m->pkg_count)
            empty_state(c, "usb", "No OpenDH files on this drive",
                        "Put the .gdhb file in a folder named OpenDH and try again.", 236);
        else {
            int okpkg = 0;
            for (i = 0; i < m->pkg_count; i++) okpkg += !strcmp(m->pkgs[i].status, "ok");
            if (okpkg)
                empty_state(c, "check", "No apps to add",
                            "Everything on this drive is already installed or is OpenDH "
                            "software. Open Updates for OpenDH core updates.", 236);
            else
                empty_state(c, "warning", "No apps to show",
                            "This drive has no usable apps. Open the file list for the reason.",
                            236);
        }
    }
    pages = (n + 7) / 8;
    if (u->page >= pages) u->page = pages ? pages - 1 : 0;
    for (i = u->page * 8; i < n && i < u->page * 8 + 8; i++) {
        int k = i - u->page * 8, x = 40 + (k % 4) * 304, y = 216 + (k / 4) * 196;
        int idx = list[i], w = 288, h = 184, f;
        const mg_app *a = &m->apps[idx];
        char state[48];
        uint32_t col;
        if (!u->focus_act) focus(u, A_APP, idx);
        f = focused(u, A_APP, idx);
        card(c, x, y, w, h, 24);
        if (u->picking && u->picked[idx]) {
            cv_round(c, x, y, w, h, 24, 0x3F2C10, 0x2B2012, 255);
            cv_ring(c, x, y, w, h, 24, 2, C_AMBER, 255);
        }
        if (f) focus_ring(c, x, y, w, h, 24);
        cv_light(c, x + w / 2, y + 60, 72, C_AMBER, f ? 80 : 30);
        icon(c, app_icon(a), x + w / 2 - 44, y + 16, 88,
             u->picking && !mg_can_get(a) ? 90 : 255);
        app_state(a, state, sizeof(state), &col);
        text_center(c, x + w / 2, y + 136, T_BODY_B, a->name, C_SNOW, w - 28);
        text_center(c, x + w / 2, y + 168, T_SMALL, state, col, w - 28);
        if (u->picking && mg_can_get(a)) {
            cv_round(c, x + w - 56, y + 14, 40, 40, 12,
                     u->picked[idx] ? C_AMBER : 0x141A22, u->picked[idx] ? C_AMBER : 0x141A22, 255);
            cv_ring(c, x + w - 56, y + 14, 40, 40, 12, 2, u->picked[idx] ? C_AMBER_HI : C_DIM, 255);
            if (u->picked[idx]) icon(c, "tick", x + w - 52, y + 18, 32, 255);
        }
        hit(u, A_APP, idx, x, y, w, h);
    }
    if (pages > 1) {
        char p[40];
        button(u, c, A_PREV, 0, 40, 624, 112, 76, "<", u->page ? BTN_PLAIN : BTN_OFF);
        snprintf(p, sizeof(p), "%d of %d", u->page + 1, pages);
        text_center(c, 226, 672, T_BODY, p, C_DIM, 120);
        button(u, c, A_NEXT, 0, 300, 624, 112, 76, ">", u->page < pages - 1 ? BTN_PLAIN : BTN_OFF);
    }
    if (u->picking) {
        char label[48];
        /* Count what the owner ticked; requirements are listed on Review. */
        for (i = 0; i < m->app_count; i++) npick += u->picked[i] != 0;
        if (npick) snprintf(label, sizeof(label), "%d app%s selected", npick, npick == 1 ? "" : "s");
        else snprintf(label, sizeof(label), "Tap an app to choose it");
        text_draw(c, 420, 672, T_BODY, label, npick ? C_SNOW : C_DIM);
        button(u, c, A_PICK_CANCEL, 0, 760, 624, 170, 76, "Cancel", BTN_PLAIN);
        button(u, c, A_REVIEW, 0, 950, 624, 290, 76, "Review changes",
               npick ? BTN_PRIMARY : BTN_OFF);
    } else if (!u->removing_pick) {
        int can = 0;
        for (i = 0; i < m->app_count; i++)
            can += mg_app_category(&m->apps[i]) == MG_CAT_APP && mg_can_get(&m->apps[i]) &&
                   !mg_installed(&m->apps[i]);
        if (can) button(u, c, A_PICK_MODE, 0, 940, 624, 300, 76, "Choose apps", BTN_PRIMARY);
        button(u, c, A_RESCAN, 0, 700, 624, 220, 76, "Check USB", BTN_PLAIN);
    }
}

/* ---------------------------------------------------------------- detail --- */

static void fact(cv *c, int y, const char *label, const char *value, uint32_t col)
{
    text_draw(c, 376, y, T_SMALL, label, C_DIM);
    text_fit(c, 600, y, T_BODY_B, value, col, 290);
}

static void requirement_names(const mg_catalog *m, const char *reqs, char *out, size_t n)
{
    const char *p = reqs;
    size_t used = 0;
    out[0] = 0;
    while (*p && used < n) {
        char id[64];
        size_t len = strcspn(p, ":,");
        int j;
        if (len >= sizeof(id)) len = sizeof(id) - 1;
        memcpy(id, p, len);
        id[len] = 0;
        j = mg_find(m, id);
        used += (size_t)snprintf(out + used, n - used, "%s%s", used ? ", " : "",
                                 j < 0 ? id : m->apps[j].name);
        p += strcspn(p, ",");
        if (*p) p++;
    }
}

static void detail(ui *u, cv *c)
{
    const mg_catalog *m = cat(u);
    int i = mg_find(m, u->app_id), y = 156;
    const mg_app *a;
    char buf[200], size[32];
    uint32_t col;
    if (i < 0) { header(u, c, "App", NULL); return; }
    a = &m->apps[i];
    header(u, c, a->name, a->summary[0] ? a->summary : NULL);
    card(c, 40, 140, 296, 296, 28);
    cv_light(c, 188, 268, 130, C_AMBER, 60);
    icon(c, app_icon(a), 108, 208, 160, 255);
    app_state(a, buf, sizeof(buf), &col);
    text_center(c, 188, 478, T_LARGE, buf, col, 300);
    if (a->description[0])
        y += 36 * text_wrap(c, 376, y + 24, T_BODY, a->description, C_SILVER, 510, 36, 5, 0) + 36;
    else
        y += 36 * text_wrap(c, 376, y + 24, T_BODY, a->summary[0] ? a->summary :
                            "No description was supplied for this app.", C_DIM, 510, 36, 3, 0) + 36;
    if (y < 370) y = 370;
    if (mg_installed(a)) { fact(c, y, "Installed version", a->installed, C_SNOW); y += 44; }
    if (a->available[0]) { fact(c, y, "On USB drive", a->available, C_SNOW); y += 44; }
    mg_size_text(a->size_kib ? a->size_kib : a->installed_kib, size, sizeof(size));
    fact(c, y, "Space needed", size, C_SNOW);
    y += 44;
    if (a->requires[0]) {
        requirement_names(m, a->requires, buf, sizeof(buf));
        fact(c, y, "Needs", buf, C_SNOW);
        y += 44;
    }
    if (a->available[0] && !a->compatible)
        fact(c, y, "This car", "Not supported", C_BAD);
    else if (a->available[0])
        fact(c, y, "This car", "Compatible", C_OK);
    if (a->notes[0] && mg_has_update(a)) {
        text_draw(c, 40, 540, T_SMALL_B, "WHAT'S NEW", C_AMBER_HI);
        text_wrap(c, 40, 578, T_SMALL, a->notes, C_SILVER, 850, 30, 3, 0);
    }
    y = 140;
    if (mg_has_update(a)) {
        button(u, c, A_GET, i, 936, y, 304, 92, "Update", BTN_PRIMARY);
        y += 108;
    } else if (!mg_installed(a) && mg_can_get(a)) {
        button(u, c, A_GET, i, 936, y, 304, 92, "Install", BTN_PRIMARY);
        y += 108;
    }
    if (mg_installed(a)) {
        mg_category cat = mg_app_category(a);
        const char *note = NULL;
        if (cat == MG_CAT_CORE || a->protected_)
            note = "Part of OpenDH core. It stays on the car. Use Remove OpenDH in Recovery "
                   "to remove everything.";
        else if (cat == MG_CAT_DEV)
            note = "Development component, not for owners. It stays on the car until OpenDH "
                   "is removed.";
        else if (cat == MG_CAT_SYSTEM)
            note = "Supports other OpenDH software. It stays on the car while OpenDH is "
                   "installed.";
        else if (cat == MG_CAT_HIDDEN)
            note = "Not offered to owners.";
        if (note) {
            text_wrap(c, 936, y + 26, T_SMALL, note, C_DIM, 304, 30, 4, 0);
            y += 132;
        } else {
            button(u, c, A_REMOVE, i, 936, y, 304, 92, "Remove", BTN_PLAIN);
            y += 108;
        }
    }
    button(u, c, A_APPINFO, 0, 936, y, 304, 92, "Details", BTN_PLAIN);
    if (!u->focus_act && u->n_items > 1) focus(u, u->items[1].act, u->items[1].arg);
    if (mg_installed(a))
        text_draw(c, 40, 696, T_SMALL,
                  sv_find_text(find_now(u)), C_FAINT);
}

static void row(cv *c, int y, const char *label, const char *value, uint32_t col)
{
    text_draw(c, 72, y, T_SMALL, label, C_DIM);
    text_fit(c, 400, y, T_BODY_B, value && value[0] ? value : "\xE2\x80\x93", col, 800);
}

static void appinfo(ui *u, cv *c)
{
    const mg_catalog *m = cat(u);
    int i = mg_find(m, u->app_id);
    const mg_app *a;
    header(u, c, "Advanced details", i < 0 ? NULL : m->apps[i].name);
    if (i < 0) return;
    a = &m->apps[i];
    card(c, 40, 132, 1200, 540, 26);
    row(c, 188, "Component ID", a->id, C_SNOW);
    row(c, 240, "Installed", a->installed, C_SNOW);
    row(c, 292, "Available", a->available, C_SNOW);
    row(c, 344, "Update file", strrchr(a->package, '/') ? strrchr(a->package, '/') + 1
                                                       : a->package, C_SNOW);
    row(c, 396, "Requires", a->requires, C_SNOW);
    row(c, 448, "Conflicts with", a->conflicts, C_SNOW);
    row(c, 500, "Required by", a->required_by, C_SNOW);
    row(c, 552, "Changes Home screen", a->home ? "Yes" : "No", C_SNOW);
    text_draw(c, 72, 604, T_SMALL, "Compatibility", C_DIM);
    text_wrap(c, 400, 604, T_SMALL, a->why[0] ? a->why : "No problems found.", C_SILVER,
              800, 30, 2, 0);
}

static void files(ui *u, cv *c)
{
    const mg_catalog *m = cat(u);
    int i, y = 132;
    header(u, c, "Files on the USB drive", NULL);
    for (i = 0; i < m->pkg_count && y < 620; i++) {
        const mg_package *p = &m->pkgs[i];
        int ok = !strcmp(p->status, "ok");
        card(c, 40, y, 1200, 124, 20);
        icon(c, ok ? "check" : "warning", 64, y + 34, 56, 255);
        text_fit(c, 148, y + 48, T_BODY_B, p->file, C_SNOW, 1060);
        text_fit(c, 148, y + 84, T_SMALL, ok ? "Ready to use" : p->title, ok ? C_OK : C_AMBER_HI, 1060);
        if (!ok) text_fit(c, 148, y + 112, T_SMALL, p->reason, C_FAINT, 1060);
        y += 136;
    }
}

/* ---------------------------------------------------------------- review --- */

/* 0: apps the owner chose, 1: updates, 2: what OpenDH needs alongside them. */
static int plan_group(const mg_catalog *m, const mg_plan *p, int k)
{
    const mg_app *a = &m->apps[p->app[k]];
    if (p->added_for[k] != -1) return 2;
    if (mg_installed(a)) return 1;
    return mg_app_category(a) == MG_CAT_APP ? 0 : 2;
}

static void review_screen(ui *u, cv *c)
{
    static const char *const HEAD[3] = { "APPS YOU CHOSE", "UPDATES",
                                         "REQUIRED OPENDH COMPONENTS" };
    const mg_catalog *m = cat(u);
    const mg_plan *p = &u->plan;
    int count[3] = { 0, 0, 0 }, g, k, y = 122, row = 0;
    int start = 4 * u->review_page;
    char line[200], size[32];
    if (u->from_hint && u->hint_current)
        snprintf(line, sizeof(line), "Chosen on your computer. %d already installed. "
                 "Nothing has changed yet.", u->hint_current);
    else
        snprintf(line, sizeof(line), "%sNothing has changed yet.",
                 u->from_hint ? "Chosen on your computer. " : "");
    header(u, c, "Review changes", line);
    for (k = 0; k < p->count; k++) count[plan_group(m, p, k)]++;
    int kept, pages = review_pages(u);
    kept = u->checked > 0 ? kept_lines(u, 1) : 0;
    for (g = 0; g < 3; g++) {
        int drawn = 0;
        for (k = 0; k < p->count; k++) {
            const mg_app *a = &m->apps[p->app[k]];
            if (plan_group(m, p, k) != g) continue;
            if (row++ < start || row > start + 4) continue;
            if (!drawn++) {
                snprintf(line, sizeof(line), "%s (%d)", HEAD[g], count[g]);
                text_draw(c, 44, y + 22, T_SMALL_B, line, g == 2 ? C_DIM : C_AMBER_HI);
                y += 30;
            }
            card(c, 40, y, 800, 66, 16);
            icon(c, app_icon(a), 56, y + 9, 48, 255);
            text_fit(c, 122, y + 30, T_BODY_B, a->name, C_SNOW, 470);
            if (p->added_for[k] >= 0)
                snprintf(line, sizeof(line), "Added because %s needs it",
                         m->apps[p->added_for[k]].name);
            else if (p->added_for[k] == -2)
                snprintf(line, sizeof(line), "OpenDH core, needed to open your apps");
            else
                snprintf(line, sizeof(line), "%s", a->summary);
            text_fit(c, 122, y + 57, T_SMALL, line, C_DIM, 470);
            if (mg_installed(a)) snprintf(line, sizeof(line), "Update to %s", a->available);
            else snprintf(line, sizeof(line), "Version %s", a->available);
            text_fit(c, 610, y + 42, T_SMALL, line, C_SILVER, 214);
            y += 72;
        }
        y += 4;
    }
    if (kept > 0 && (kept_under(u, kept) ? u->review_page == plan_pages(u) - 1
                                         : u->review_page >= plan_pages(u))) {
        int first = kept_under(u, kept) ? 0 : (u->review_page - plan_pages(u)) * REVIEW_LINES;
        int ky = kept_under(u, kept) ? y : 122;
        text_draw(c, 44, ky + 22, T_SMALL_B, "STAYS ON THE CAR", C_DIM);
        ky += 52;
        for (k = first; k < kept && k < first + REVIEW_LINES; k++, ky += 30)
            text_fit(c, 44, ky, T_SMALL, kept_text[k], C_SILVER, 800);
    }
    card(c, 864, 128, 376, 372, 22);
    mg_size_text(p->size_kib, size, sizeof(size));
    text_draw(c, 896, 176, T_SMALL, "Space needed", C_DIM);
    text_draw(c, 896, 216, T_LARGE, size, C_SNOW);
    text_draw(c, 896, 266, T_SMALL, "Afterwards", C_DIM);
    text_wrap(c, 896, 302, T_BODY_B, p->restart || p->home ? "Restart the car to finish"
                                                           : "No restart needed",
              C_SNOW, 320, 34, 2, 0);
    if (u->checked == 0) {
        static const char *const dots[4] = { "Checking", "Checking.", "Checking..", "Checking..." };
        text_draw(c, 896, 420, T_BODY_B, dots[(int)(u->now * 4) % 4], C_AMBER_HI);
    } else if (u->checked > 0) {
        icon(c, "check", 896, 394, 40, 255);
        text_draw(c, 948, 423, T_BODY_B, "Checked and ready", C_OK);
    } else {
        const char *why = p->blocker[0] ? p->blocker : u->be->res.title;
        text_wrap(c, 896, 400, T_BODY_B, why, C_BAD, 320, 34, 3, 0);
        if (u->show_details && u->be->res.detail[0]) {
            card(c, 40, 128, 800, 372, 22);
            text_wrap(c, 68, 172, T_SMALL, u->be->res.detail, C_SILVER, 744, 30, 11, 0);
        }
    }
    if (pages > 1) {
        if (u->review_page) button(u, c, A_REVIEW_PAGE, u->review_page - 1, 44, 522, 240, 70,
                                   "Previous", BTN_PLAIN);
        if (u->review_page < plan_pages(u) && p->count > 4)
            snprintf(line, sizeof(line), "%d to %d of %d", start + 1,
                     start + 4 < p->count ? start + 4 : p->count, p->count);
        else
            snprintf(line, sizeof(line), "Page %d of %d", u->review_page + 1, pages);
        text_center(c, 440, 568, T_BODY_B, line, C_SNOW, 260);
        if (u->review_page + 1 < pages)
            button(u, c, A_REVIEW_PAGE, u->review_page + 1, 600, 522, 240, 70, "Next", BTN_PRIMARY);
    } else parked(c, 528);
    if (u->checked < 0 && u->be->res.detail[0])
        button(u, c, A_DETAILS, 0, 40, 612, 220, 84, "Details", BTN_PLAIN);
    button(u, c, A_CANCEL, 0, 300, 608, 320, 88, u->checked < 0 ? "Back" : "Cancel", BTN_PLAIN);
    button(u, c, A_INSTALL, 0, 660, 608, 320, 88, "Install",
           u->checked > 0 && u->review_page + 1 >= pages ? BTN_PRIMARY : BTN_OFF);
}

/* -------------------------------------------------------------- progress --- */

/* Unknown duration: a moving block, never a made-up percentage. */
static void bar(cv *c, int y, double now)
{
    int pos = (int)(now * 420) % 600;
    cv_round(c, 240, y, 800, 24, 12, 0x2A323D, 0x2A323D, 255);
    cv_round(c, 240 + pos, y, 200, 24, 12, C_AMBER_TOP, C_AMBER, 255);
}

static void progress(ui *u, cv *c)
{
    backend *b = u->be;
    const mg_catalog *m = cat(u);
    sv_state s;
    sv_init(&s, SV_INSTALLING);
    s.find = find_now(u);
    if (b->op == OP_APPLY) {
        const char *ph = b->phase;
        if (!strcmp(ph, "starting") || !strcmp(ph, "finding") || !strcmp(ph, "copying"))
            s.stage = SV_PREPARING;
        else if (!strcmp(ph, "verifying") || !strcmp(ph, "checking"))
            s.stage = SV_COMPATIBILITY;
        else if (!strcmp(ph, "checking-health"))
            s.stage = SV_VERIFYING;
        const char *label = installer_phase_label(ph);
        snprintf(s.happening, sizeof(s.happening), "%s%s", label,
                 label[strlen(label) - 1] == '.' ? "" : ".");
        s.percent = b->have_st ? b->percent : -1;
        s.usb = b->safe_to_remove ? SV_USB_REMOVE : SV_USB_KEEP;
        s.restart = u->plan.restart || u->plan.home ? SV_RESTART_LATER : SV_RESTART_NO;
        if (u->plan.home && s.find != SV_FIND_HOME) s.find = SV_FIND_AFTER_RESTART;
    } else {
        const char *title = b->op == OP_REMOVE ? "Removing the app" :
            b->op == OP_REMOVE_ALL ? "Removing OpenDH" : b->op == OP_UNDO ? "Undoing the change" :
            b->op == OP_RESTORE ? "Restoring files" : "Recovering";
        snprintf(s.title, sizeof(s.title), "%s", title);
        mg_copy(s.happening, sizeof(s.happening), "This takes a moment.");
        s.usb = b->op == OP_RESTORE ? SV_USB_KEEP : SV_USB_NOT_NEEDED;
        s.restart = m->mounted && b->op != OP_RESTORE ? SV_RESTART_LATER : SV_RESTART_NO;
        if (b->op == OP_REMOVE_ALL) s.find = SV_FIND_UNSTATED;
    }
    sv_draw(c, &s, art("mark"), C_AMBER, NULL, u->now);
    text_center(c, UI_W / 2, 654, T_SMALL,
                "If you leave this screen, the work carries on in the background.", C_FAINT, 1000);
}

/* What the finished change means, from gdh's outcome and, after a failure or a
 * restore, a second read of the unit. */
static void result_state(const ui *u, sv_state *s)
{
    const be_result *r = &u->be->res;
    const mg_catalog *m = cat(u);
    int apply = u->result_op == OP_APPLY, all = u->result_op == OP_REMOVE_ALL;
    sv_init(s, r->outcome == RES_FAILED ? SV_FAILED :
               r->outcome == RES_RESTART ? SV_RESTART : SV_SUCCESS);
    s->verified = (r->outcome == RES_OK || r->outcome == RES_CURRENT) &&
                  (u->result_op != OP_RESTORE ||
                   (u->post_known && m->installed && !m->problem_count && !m->interrupted[0]));
    mg_copy(s->title, sizeof(s->title), r->title);
    mg_copy(s->happening, sizeof(s->happening), r->message);
    mg_copy(s->todo, sizeof(s->todo), r->action);
    s->usb = apply ? (u->be->safe_to_remove ? SV_USB_REMOVE : SV_USB_KEEP) :
             u->result_op == OP_RESTORE ? (s->verified ? SV_USB_REMOVE : SV_USB_KEEP) :
             SV_USB_NOT_NEEDED;
    s->restart = r->outcome == RES_RESTART ? SV_RESTART_NOW : SV_RESTART_NO;
    s->find = all ? SV_FIND_UNSTATED : find_now(u);
    if (r->outcome == RES_RESTART && apply && u->plan.home && s->find != SV_FIND_HOME)
        s->find = SV_FIND_AFTER_RESTART;
    if (r->outcome == RES_FAILED) {
        if (strstr(r->message, "Nothing") && strstr(r->message, "changed"))
            s->change = SV_CHANGE_NONE;
        else if (strstr(r->message, "software was restored") ||
                 strstr(r->message, "still in place"))
            s->change = SV_CHANGE_ROLLED_BACK;
        else
            s->restart = SV_RESTART_UNKNOWN;
    }
    if (u->post_check) {
        sv_init(s, SV_VERIFYING);
        s->usb = SV_USB_KEEP;
    } else if ((!u->post_known && r->outcome == RES_FAILED) ||
               (u->result_op == OP_RESTORE && (!u->post_known || !m->installed))) {
        s->stage = SV_FAILED;
        s->restart = SV_RESTART_UNKNOWN;
        s->find = SV_FIND_UNKNOWN;
        mg_copy(s->title, sizeof(s->title), "Could not check the result");
        mg_copy(s->happening, sizeof(s->happening), r->outcome == RES_OK ?
                "The restore command finished. Remaining file damage is unknown." :
                "The command failed. What changed could not be checked.");
        mg_copy(s->todo, sizeof(s->todo), "Check again. If Manager will not open, use HOME then Repair.");
    } else if (u->post_known && m->interrupted[0]) {
        s->stage = SV_RECOVERY;
        s->restart = SV_RESTART_UNKNOWN;
        mg_copy(s->title, sizeof(s->title), "Recovery needed");
        mg_copy(s->happening, sizeof(s->happening),
                "The change was interrupted and is not finished.");
        mg_copy(s->todo, sizeof(s->todo),
                "Recover the interrupted change in Recovery. If Manager will not open, use HOME then Repair.");
    } else if (u->post_known && m->problem_count) {
        int restored = r->outcome == RES_OK;
        s->stage = SV_FAILED;
        s->change = restored ? SV_CHANGE_PARTIAL : SV_CHANGE_UNKNOWN;
        mg_copy(s->title, sizeof(s->title), "Some files are still changed");
        mg_copy(s->happening, sizeof(s->happening), restored ?
                "Some files were restored and checked. Others still differ." :
                "The files were not restored.");
        int i;
        mg_copy(s->todo, sizeof(s->todo), "Use Recovery to check the files. If Manager will not open, use HOME then Repair.");
        for (i = 0; i < m->app_count; i++) {
            const mg_app *a = &m->apps[i];
            size_t n = strlen(a->id);
            if (n && !strncmp(a->id, m->problems[0], n) && m->problems[0][n] == ':') {
                snprintf(s->todo, sizeof(s->todo),
                         "Use the drive with %s %s. Check Recovery for all issues, or HOME then Repair.",
                         a->name, a->installed);
                break;
            }
        }
    }
}

static void result(ui *u, cv *c)
{
    const be_result *r = &u->be->res;
    sv_state s;
    int failed, good;
    result_state(u, &s);
    failed = r->outcome == RES_FAILED || s.stage == SV_FAILED || s.stage == SV_RECOVERY;
    good = !failed && s.stage == SV_SUCCESS;
    sv_draw(c, &s, art(failed ? "warning" : s.stage == SV_RESTART ? "restart" :
                       good ? "check" : "mark"),
            failed ? C_BAD : good ? C_OK : C_AMBER,
            u->show_details ? (r->detail[0] ? r->detail : "No more detail was supplied.") : NULL,
            u->now);
    if (u->post_check) return;
    if (failed) {
        /* Plain options: leave, look at Recovery, or try the same change again. */
        int installing = u->confirm == CF_INSTALL;
        int retry = r->outcome == RES_FAILED && u->post_known && !mg_change_blocker(cat(u));
        if (!u->post_known) {
            button(u, c, A_DONE, 0, 300, 612, 320, 84, "Done", BTN_PLAIN);
            button(u, c, A_RECHECK, 0, 660, 612, 320, 84, "Check again", BTN_PRIMARY);
            return;
        }
        button(u, c, installing ? A_BACK_APPS : A_DONE, 0, 40, 612, 280, 84,
               installing ? "Back to apps" : "Done", BTN_PLAIN);
        button(u, c, A_RECOVERY_GO, 0, 340, 612, 300, 84, "Open Recovery",
               retry ? BTN_PLAIN : BTN_PRIMARY);
        if (retry) button(u, c, A_RETRY, 0, 660, 612, 300, 84, "Try again", BTN_PRIMARY);
        button(u, c, A_DETAILS, 0, 980, 612, 260, 84,
               u->show_details ? "Hide details" : "Details", BTN_PLAIN);
    } else if (r->detail[0]) {
        button(u, c, A_DETAILS, 0, 340, 612, 280, 84, u->show_details ? "Hide details" : "Details",
               BTN_PLAIN);
        button(u, c, A_DONE, 0, 660, 612, 280, 84, "Done", BTN_PRIMARY);
    } else {
        button(u, c, A_DONE, 0, 500, 612, 280, 84, "Done", BTN_PRIMARY);
    }
}

/* --------------------------------------------------------------- updates --- */

static const char *core_part_name(const mg_app *a)
{
    if (!strcmp(a->id, "engine")) return "Core engine";
    if (!strcmp(a->id, "home-route")) return "Home";
    if (!strcmp(a->id, "dashboard")) return "Dashboard";
    return a->name;
}

/* OpenDH's own parts are updated together, as one item; apps one by one. */
static void updates(ui *u, cv *c)
{
    const mg_catalog *m = cat(u);
    int i, y = 132, n = 0, cores = 0, apps = 0, total = mg_count_owner_updates(m);
    char parts[320];
    size_t used = 0;
    parts[0] = 0;
    header(u, c, "Updates", total ? "From your USB drive" : NULL);
    for (i = 0; i < m->app_count; i++) {
        const mg_app *a = &m->apps[i];
        if (!mg_has_update(a) || mg_app_category(a) != MG_CAT_CORE) continue;
        if (used < sizeof(parts))
            used += (size_t)snprintf(parts + used, sizeof(parts) - used, "%s%s %s",
                                     cores ? "  \xC2\xB7  " : "", core_part_name(a), a->available);
        cores++;
    }
    if (cores) {
        card(c, 40, y, 1200, 196, 22);
        icon(c, "mark", 66, y + 34, 80, 255);
        text_draw(c, 176, y + 48, T_LARGE, "OpenDH system update", C_SNOW);
        text_fit(c, 176, y + 88, T_BODY_B, parts, C_AMBER_HI, 1040);
        text_draw(c, 176, y + 128, T_SMALL, "Your apps and settings stay. A restart finishes it.",
                  C_SILVER);
        text_draw(c, 176, y + 160, T_SMALL,
                  "If it does not start properly, the version you have now comes back.", C_DIM);
        button(u, c, A_UPDATE_ONE, -1, 1000, y + 100, 212, 76, "Update", BTN_PLAIN);
        y += 208;
    }
    for (i = 0; i < m->app_count; i++) {
        const mg_app *a = &m->apps[i];
        char line[96];
        mg_category cat = mg_app_category(a);
        if (!mg_has_update(a)) continue;
        if (cat == MG_CAT_DEV || cat == MG_CAT_HIDDEN || cat == MG_CAT_CORE) continue;
        apps++;
        if (n >= (cores ? 2 : 3)) continue;
        n++;
        card(c, 40, y, 1200, 132, 22);
        icon(c, app_icon(a), 66, y + 26, 80, 255);
        text_fit(c, 176, y + 42, T_LARGE, a->name, C_SNOW, 500);
        snprintf(line, sizeof(line), "%s  \xE2\x86\x92  %s  \xC2\xB7  %s", a->installed,
                 a->available, cat == MG_CAT_SYSTEM ? "Supporting component" : "App");
        text_draw(c, 176, y + 78, T_BODY_B, line, C_AMBER_HI);
        text_fit(c, 176, y + 114, T_SMALL, a->notes[0] ? a->notes : "No release notes were supplied.",
                 C_DIM, 780);
        button(u, c, A_UPDATE_ONE, i, 1000, y + 24, 212, 84, "Update", BTN_PLAIN);
        y += 140;
    }
    if (!total)
        empty_state(c, u->drives ? "check" : "usb",
                    u->drives ? "Everything is up to date" : "No USB drive",
                    u->drives ? "The drive has nothing newer for your apps or OpenDH core."
                             : "Updates come from a USB drive. Plug it into the front USB port.", 220);
    else {
        char more[64];
        if (apps > n) {
            snprintf(more, sizeof(more), "and %d more", apps - n);
            text_draw(c, 62, 660, T_BODY, more, C_DIM);
        }
        button(u, c, A_UPDATE_ALL, 0, 900, 628, 340, 80, "Update all", BTN_PRIMARY);
    }
    if (!u->focus_act && total) focus(u, A_UPDATE_ALL, 0);
}

/* -------------------------------------------------------------- recovery --- */

static void tile(ui *u, cv *c, ui_action act, int x, int y, int w, const char *a,
                 const char *title, const char *sub, int danger)
{
    int f = focused(u, act, 0);
    text_style ts = text_width(T_LARGE, title) > w - 24 ? T_BODY_B : T_LARGE;
    if (text_width(ts, title) > w - 12) ts = T_SMALL_B;     /* never cut a tile's name */
    card(c, x, y, w, 232, 24);
    if (danger) cv_ring(c, x, y, w, 232, 24, 1, C_BAD, 140);
    if (f) focus_ring(c, x, y, w, 232, 24);
    icon(c, a, x + w / 2 - 44, y + 30, 88, 255);
    text_center(c, x + w / 2, y + 164, ts, title, C_SNOW, w - 12);
    text_wrap(c, x + w / 2, y + 196, T_SMALL, sub, C_DIM, w - 16, 26, 2, 1);
    hit(u, act, 0, x, y, w, 232);
}

static void recovery(ui *u, cv *c)
{
    header(u, c, "Recovery", "Each step asks before it changes anything.");
    if (!u->focus_act) focus(u, A_HEALTH, 0);
    tile(u, c, A_HEALTH, 40, 140, 389, "check", "Check OpenDH",
         "Changes nothing. Restoring needs the same-version drive.", 0);
    tile(u, c, A_REPAIR, 445, 140, 390, "recovery", "Recover interrupted change",
         "Finishes it or puts things back. Not for damaged files.", 0);
    tile(u, c, A_UNDO, 851, 140, 389, "restart", "Undo last change",
         "Go back to the version before the last change.", 0);
    tile(u, c, A_REMOVE_PICK, 40, 390, 592, "apps", "Remove an app",
         "To get it back, install it again from your USB drive.", 0);
    tile(u, c, A_REMOVE_ALL, 648, 390, 592, "trash", "Remove OpenDH",
         "Factory screens return. Reinstalling needs your USB drive.", 1);
    text_center(c, UI_W / 2, 684, T_SMALL,
                "If the Manager ever fails to open, the Installer app has the same repair tools.",
                C_FAINT, 1100);
}

static void health(ui *u, cv *c)
{
    const mg_catalog *m = cat(u);
    char buf[64];
    struct { const char *label, *value; int ok; } r[5];
    int i;
    header(u, c, "Check OpenDH", "Read only. Nothing is changed.");
    r[0].label = "Installed files";
    r[0].ok = !m->problem_count && !m->interrupted[0];
    r[0].value = m->interrupted[0] ? "Check after recovery" : m->problem_count ? "Some have changed" : "All match";
    r[1].label = "Interrupted changes";
    r[1].ok = !m->interrupted[0];
    r[1].value = m->interrupted[0] ? "One needs finishing" : "None";
    r[2].label = "Waiting for a restart";
    r[2].ok = !m->staged[0];
    r[2].value = m->staged[0] ? "Yes" : "Nothing";
    r[3].label = "Last update";
    r[3].ok = !m->pending[0];
    r[3].value = m->pending[0] ? "Still being checked" : "Confirmed";
    mg_size_text(m->free_kib, buf, sizeof(buf));
    r[4].label = "Free space";
    r[4].ok = m->free_kib > 8192;
    r[4].value = buf;
    for (i = 0; i < 5; i++) {
        int y = 132 + i * 92;
        card(c, 40, y, 1200, 80, 18);
        icon(c, r[i].ok ? "check" : "warning", 62, y + 16, 48, 255);
        text_draw(c, 132, y + 51, T_BODY, r[i].label, C_SILVER);
        text_fit(c, 720, y + 51, T_BODY_B, r[i].value, r[i].ok ? C_OK : C_AMBER_HI, 500);
    }
    if (m->problem_count) {
        char package[MG_PATH], ids[512], names[256], why[MG_TEXT];
        if (mg_restore_set(m, package, sizeof(package), ids, sizeof(ids),
                           names, sizeof(names), why, sizeof(why))) {
            snprintf(buf, sizeof(buf), "Changed: %d file%s. Paths are in Advanced details.",
                     m->problem_count, m->problem_count == 1 ? "" : "s");
            text_fit(c, 40, 640, T_SMALL, names, C_SNOW, 800);
            text_fit(c, 40, 672, T_SMALL, buf, C_DIM, 800);
            if (!u->focus_act) focus(u, A_RESTORE, 0);
            button(u, c, A_RESTORE, 0, 880, 610, 360, 88, "Restore files", BTN_PRIMARY);
        } else {
            text_wrap(c, 40, 620, T_BODY_B, why, C_AMBER_HI, 1200, 34, 2, 0);
            snprintf(buf, sizeof(buf), "%d changed. File paths are in Advanced details.",
                     m->problem_count);
            text_fit(c, 40, 696, T_SMALL, buf, C_DIM, 1200);
        }
    }
}

static void confirm_screen(ui *u, cv *c)
{
    const mg_catalog *m = cat(u);
    int i = mg_find(m, u->app_id), k, n, blocked_;
    char title[160], body[MG_LONG], why[MG_TEXT], list[320];
    const char *go = "Remove", *a = "trash";
    int style = BTN_DANGER;
    switch (u->confirm) {
    case CF_REMOVE_APP:
        snprintf(title, sizeof(title), "Remove %s?", i < 0 ? "this app" : m->apps[i].name);
        snprintf(body, sizeof(body), "It is removed from the car. OpenDH and your other apps "
                 "stay. To get it back, install it again from an OpenDH USB drive that has it.");
        if (i >= 0) a = app_icon(&m->apps[i]);
        break;
    case CF_REMOVE_ALL:
        snprintf(title, sizeof(title), "Remove OpenDH from this car?");
        list[0] = 0;
        for (k = 0, n = 0; k < m->app_count && n < (int)sizeof(list); k++)
            if (mg_installed(&m->apps[k]) && mg_is_user_app(&m->apps[k]))
                n += snprintf(list + n, sizeof(list) - (size_t)n, "%s%s", n ? ", " : "",
                              m->apps[k].name);
        if (list[0])
            snprintf(body, sizeof(body), "This removes OpenDH: your apps (%s) and the core "
                     "software. The factory screens come back. Your settings and unrelated "
                     "files stay. The one-time setup stays. Keep your OpenDH USB drive to reinstall.",
                     list);
        else
            snprintf(body, sizeof(body), "This removes OpenDH core software. The factory "
                     "screens come back. Your settings and unrelated files stay. The one-time "
                     "OpenDH setup stays on the car.");
        go = "Continue";
        break;
    case CF_REMOVE_ALL_2:
        snprintf(title, sizeof(title), "Are you sure?");
        snprintf(body, sizeof(body), "All OpenDH software is removed, including the buttons "
                 "that open it. Your settings and unrelated files stay. Setting OpenDH up "
                 "again needs the OpenDH USB drive.");
        go = "Remove everything";
        break;
    case CF_UNDO:
        snprintf(title, sizeof(title), "Undo the last change?");
        snprintf(body, sizeof(body), "The apps go back to how they were before your most recent "
                 "install or update. This undoes that whole change, not a single app.");
        go = "Undo"; a = "restart"; style = BTN_PRIMARY;
        break;
    case CF_RESTORE: {
        char package[MG_PATH], ids[512], names[256], none[MG_TEXT];
        mg_restore_set(m, package, sizeof(package), ids, sizeof(ids), names, sizeof(names),
                       none, sizeof(none));
        snprintf(title, sizeof(title), "Restore changed files?");
        snprintf(body, sizeof(body), "Changed files of %s are replaced with the same version "
                 "from the USB drive. Your other files stay, and the replaced ones are kept.",
                 names);
        go = "Restore files"; a = "recovery"; style = BTN_PRIMARY;
        break;
    }
    default:
        snprintf(title, sizeof(title), "Recover the interrupted change?");
        snprintf(body, sizeof(body), "An install, update or removal that was cut off is "
                 "finished, or the earlier software is put back. It does not repair damaged "
                 "files.");
        go = "Recover"; a = "recovery"; style = BTN_PRIMARY;
        break;
    }
    header(u, c, u->confirm == CF_RESTORE ? "Restore" :
                u->confirm == CF_REPAIR ? "Recovery" :
                u->confirm == CF_UNDO ? "Undo" : "Remove", NULL);
    icon(c, a, UI_W / 2 - 44, 100, 88, 255);
    text_center(c, UI_W / 2, 236, T_HERO, title, C_SNOW, 1160);
    blocked_ = confirm_blocked(u, why, sizeof(why));
    text_wrap(c, UI_W / 2, 276, T_SMALL, body, C_SILVER, 1040, 28, 3, 1);
    card(c, 40, 350, 1200, 162, 18);
    n = kept_lines(u, 0);
    if (n >= 0 && u->be->op != OP_PREVIEW) {
        int pages = confirm_pages(u);
        if (pages > 1) snprintf(list, sizeof(list), "AFTER THIS  (page %d of %d)",
                                u->kept_page + 1, pages);
        else snprintf(list, sizeof(list), "AFTER THIS");
        text_draw(c, 68, 380, T_SMALL_B, list, C_AMBER_HI);
        if (!n) text_draw(c, 68, 412, T_SMALL, "No OpenDH components are on the car.", C_SILVER);
        for (k = u->kept_page * CONFIRM_LINES; k < n && k < (u->kept_page + 1) * CONFIRM_LINES; k++)
            text_fit(c, 68, 412 + 30 * (k % CONFIRM_LINES), T_SMALL, kept_text[k], C_SILVER, 1144);
        if (u->confirm != CF_REPAIR && u->kept_seen < pages - 1) blocked_ = 1;
        if (pages > 1)
            button(u, c, A_KEPT_PAGE, 0, 40, 608, 220, 88, "More", BTN_PRIMARY);
    } else {
        if (u->be->op != OP_PREVIEW) {
            if (u->confirm != CF_REPAIR) blocked_ = 1;
            mg_copy(why, sizeof(why), u->be->res.detail[0] ? u->be->res.detail
                                      : "What stays on the car could not be listed.");
        }
        text_wrap(c, UI_W / 2, 420, T_BODY_B, why, u->be->op == OP_PREVIEW ? C_AMBER_HI : C_BAD,
                  1120, 34, 3, 1);
    }
    if (why[0] && n >= 0 && u->be->op != OP_PREVIEW)
        text_fit(c, 380, 380, T_SMALL, why, C_BAD, 832);   /* beside the title: the list fills the card */
    parked(c, 524);
    button(u, c, A_CANCEL, 0, 300, 608, 320, 88, "Cancel", BTN_PLAIN);
    button(u, c, A_CONFIRM, 0, 660, 608, 320, 88, go, blocked_ ? BTN_OFF : style);
}

/* -------------------------------------------------------------- settings --- */

/* Installed user-app names, at most `max`, then "and N more". */
static void app_names(const mg_catalog *c, char *out, size_t n, int max)
{
    int i, count = 0, shown = 0;
    size_t used = 0;
    if (n) out[0] = 0;
    for (i = 0; i < c->app_count; i++)
        if (mg_is_user_app(&c->apps[i]) && mg_installed(&c->apps[i])) count++;
    for (i = 0; i < c->app_count && shown < max; i++) {
        const mg_app *a = &c->apps[i];
        if (!mg_is_user_app(a) || !mg_installed(a)) continue;
        used += (size_t)snprintf(out + used, n - used, "%s%s", shown ? ", " : "", a->name);
        shown++;
    }
    if (count > shown && used < n)
        snprintf(out + used, n - used, " and %d more", count - shown);
}

/* The only software check an owner can rely on: does the drive's signed file
 * accept this unit. */
static const char *software_text(const mg_catalog *m, uint32_t *col)
{
    int i, other = 0;
    *col = C_SILVER;
    for (i = 0; i < m->pkg_count; i++) {
        if (!strcmp(m->pkgs[i].status, "ok")) { *col = C_OK; return "Matches the update file on the drive"; }
        other |= !strcmp(m->pkgs[i].status, "incompatible");
    }
    if (other) { *col = C_AMBER_HI; return "Does not match the update file"; }
    return "Could not be checked (no update file)";
}

static void settings(ui *u, cv *c)
{
    static const struct { const char *id, *label; } CORE[5] = {
        { "engine", "Core engine" },
        { "manager", "Manager" }, { "installer", "Installer" },
        { "home-route", "Home & launcher" }, { "dashboard", "Apps dashboard" }
    };
    const mg_catalog *m = cat(u);
    char space[32], apps[220], names[150], rest[48];
    int i, apps_n = mg_count_user_apps(m), dev_n = 0;
    header(u, c, "System information", NULL);
    card(c, 40, 132, 800, 568, 26);
    mg_size_text(m->free_kib, space, sizeof(space));
    icon(c, "mark", 64, 152, 64, 255);
    text_draw(c, 144, 188, T_LARGE, "OpenDH", C_SNOW);
    text_draw(c, 144, 220, T_SMALL, "Modern software. Original hardware.", C_DIM);
    snprintf(rest, sizeof(rest), "Manager %s", MANAGER_VERSION);
    text_draw(c, 640, 188, T_SMALL, rest, C_DIM);
    cv_rect(c, 72, 240, 736, 1, C_LINE, 190);

    /* Your apps: only user-facing apps, with their real names. */
    text_draw(c, 72, 272, T_SMALL_B, "YOUR APPS", C_AMBER_HI);
    if (apps_n) {
        app_names(m, names, sizeof(names), 3);
        snprintf(apps, sizeof(apps), "%d app%s installed: %s", apps_n, apps_n == 1 ? "" : "s", names);
    } else {
        snprintf(apps, sizeof(apps), "No apps installed yet");
    }
    text_fit(c, 72, 304, T_BODY_B, apps, C_SNOW, 730);

    /* OpenDH core software: installed versions and status. */
    text_draw(c, 72, 350, T_SMALL_B, "OPENDH CORE SOFTWARE", C_AMBER_HI);
    for (i = 0; i < 5; i++) {
        int y = 376 + i * 25, j = mg_find(m, CORE[i].id);
        const mg_app *a = j < 0 ? NULL : &m->apps[j];
        int have = a && mg_app_category(a) == MG_CAT_CORE && mg_installed(a);
        text_draw(c, 72, y, T_SMALL, CORE[i].label, C_SNOW);
        if (have) {
            text_draw(c, 320, y, T_SMALL, a->installed, C_SILVER);
            text_draw(c, 600, y, T_SMALL, "Installed", C_OK);
        } else {
            text_draw(c, 320, y, T_SMALL, "Not installed", C_FAINT);
        }
    }

    /* System: head-unit software, space, health and restart state. */
    text_draw(c, 72, 496, T_SMALL_B, "THIS CAR", C_AMBER_HI);
    text_draw(c, 72, 524, T_SMALL, "Vehicle model", C_DIM);
    text_draw(c, 280, 524, T_SMALL, "Could not be checked", C_SILVER);
    text_draw(c, 72, 550, T_SMALL, "Display", C_DIM);
    if (u->disp_w > 0) snprintf(apps, sizeof(apps), "%d x %d pixels", u->disp_w, u->disp_h);
    else snprintf(apps, sizeof(apps), "Could not be checked");
    text_draw(c, 280, 550, T_SMALL, apps, C_SNOW);
    text_draw(c, 72, 576, T_SMALL, "Software", C_DIM);
    {
        uint32_t col;
        const char *v = software_text(m, &col);
        text_fit(c, 280, 576, T_SMALL, v, col, 520);
    }
    text_draw(c, 72, 602, T_SMALL, "Storage", C_DIM);
    if (m->free_kib > 0) snprintf(apps, sizeof(apps), "%s free", space);
    else snprintf(apps, sizeof(apps), "Could not be checked");
    text_fit(c, 280, 602, T_SMALL, apps, C_SNOW, 520);
    text_draw(c, 72, 628, T_SMALL, "Installed files", C_DIM);
    if (m->problem_count)
        snprintf(apps, sizeof(apps), "%d file%s changed \xE2\x80\x94 open Recovery", m->problem_count,
                 m->problem_count == 1 ? "" : "s");
    else
        snprintf(apps, sizeof(apps), "All match their records");
    text_fit(c, 280, 628, T_SMALL, apps, m->problem_count ? C_AMBER_HI : C_OK, 520);
    text_draw(c, 72, 654, T_SMALL, "Restart", C_DIM);
    if (m->interrupted[0])
        snprintf(apps, sizeof(apps), "Unfinished change \xE2\x80\x94 open Recovery");
    else if (m->staged[0] || u->restart_due)
        snprintf(apps, sizeof(apps), "Restart needed to finish the change");
    else if (m->pending[0])
        snprintf(apps, sizeof(apps), "Last update is still being checked");
    else
        snprintf(apps, sizeof(apps), "Nothing pending");
    text_fit(c, 280, 654, T_SMALL, apps,
             (m->interrupted[0] || m->staged[0] || u->restart_due || m->pending[0]) ? C_AMBER_HI
                                                                                   : C_OK,
             520);

    /* Development components: only when installed, never owner apps. */
    for (i = 0; i < m->app_count; i++)
        if (mg_app_category(&m->apps[i]) == MG_CAT_DEV && mg_installed(&m->apps[i])) dev_n++;
    if (dev_n) {
        char dev[160];
        size_t used = 0;
        int shown = 0;
        dev[0] = 0;
        for (i = 0; i < m->app_count && shown < 2; i++) {
            const mg_app *a = &m->apps[i];
            if (mg_app_category(a) != MG_CAT_DEV || !mg_installed(a)) continue;
            used += (size_t)snprintf(dev + used, sizeof(dev) - used, "%s%s", shown ? ", " : "",
                                     a->name[0] ? a->name : a->id);
            shown++;
        }
        if (dev_n > shown && used < sizeof(dev))
            snprintf(dev + used, sizeof(dev) - used, " +%d more", dev_n - shown);
        text_draw(c, 72, 686, T_SMALL_B, "DEVELOPMENT, NOT FOR OWNERS", C_AMBER_HI);
        text_fit(c, 440, 686, T_SMALL, dev, C_SNOW, 380);
    }
    button(u, c, A_HISTORY, 0, 872, 132, 368, 96, "History", BTN_PLAIN);
    button(u, c, A_ADVANCED, 0, 872, 248, 368, 96, "Advanced details", BTN_PLAIN);
    button(u, c, A_REPORT, 0, 872, 364, 368, 96, "Save report to USB",
           u->drives ? BTN_PLAIN : BTN_OFF);
    button(u, c, A_SETUP, 0, 872, 480, 368, 96, "How setup works", BTN_PLAIN);
    button(u, c, A_STARTUP, 0, 872, 596, 368, 104, "Startup & Recovery", BTN_PLAIN);
    if (!u->focus_act) focus(u, A_HISTORY, 0);
}

static void mode_card(ui *u, cv *c, st_mode mode, int y, const char *title,
                      const char *what, const char *limit)
{
    int now = u->startup.mode == mode, f = focused(u, A_MODE, (int)mode);
    card(c, 40, y, 860, 200, 24);
    if (now) cv_ring(c, 40, y, 860, 200, 24, 3, C_OK, 200);
    if (f) focus_ring(c, 40, y, 860, 200, 24);
    text_draw(c, 72, y + 48, T_LARGE, title, C_SNOW);
    if (now) chip(c, 868, y + 20, "Selected", C_OK);
    text_wrap(c, 72, y + 90, T_BODY, what, C_SNOW, 796, 32, 2, 0);
    text_wrap(c, 72, y + 160, T_SMALL, limit, C_DIM, 796, 28, 2, 0);
    if (!u->mode_asked) hit(u, A_MODE, (int)mode, 40, y, 860, 200);
}

static void startup_screen(ui *u, cv *c)
{
    const char *status;
    uint32_t col = C_AMBER_HI;
    header(u, c, "Startup & Recovery", "What OpenDH does when the car starts");
    if (u->mode_asked) {
        int manual = u->mode_asked - 1 == ST_MANUAL;
        card(c, 190, 180, 900, 340, 28);
        text_center(c, UI_W / 2, 250, T_LARGE,
                    manual ? "Switch to Manual startup?" : "Switch to Standard startup?",
                    C_SNOW, 840);
        text_wrap(c, UI_W / 2, 310, T_BODY,
                  "Only this choice is saved. Your apps and their settings stay as they are, "
                  "and it applies from the next time the car starts.", C_DIM, 780, 34, 3, 1);
        button(u, c, A_MODE_KEEP, 0, 250, 420, 370, 84, "Cancel", BTN_PLAIN);
        button(u, c, A_MODE_SWITCH, 0, 660, 420, 370, 84,
               manual ? "Use Manual" : "Use Standard", BTN_PRIMARY);
        if (!u->focus_act) focus(u, A_MODE_KEEP, 0);
        return;
    }
    mode_card(u, c, ST_STANDARD, 132, "Standard (default)",
              "OpenDH starts with the car, including any app made to start by itself.",
              "The factory screens come up first either way.");
    mode_card(u, c, ST_MANUAL, 348, "Manual",
              "OpenDH apps do not start by themselves. An app set up by hand still does.",
              "Home shortcut and repair still start. An older car startup ignores this choice.");

    if (u->startup.unreadable)
        status = "The saved choice could not be read, so Standard is used. Choose a mode to save it again.";
    else if (u->startup.status == ST_IN_EFFECT)
        status = "In effect since the car last started.", col = C_OK;
    else if (u->startup.status == ST_NEXT_START)
        status = "Saved. It takes effect the next time the car starts.";
    else
        status = "Saved, but not enforced: this car's startup does not read this setting yet.";
    card(c, 40, 564, 860, 132, 22);
    text_wrap(c, 68, 604, T_BODY_B, status, col, 804, 30, 2, 0);
    text_wrap(c, 68, 660, T_SMALL,
              "No app in this release starts by itself, so both modes start the same things today.",
              C_DIM, 804, 26, 2, 0);

    card(c, 924, 132, 316, 564, 24);
    text_draw(c, 950, 176, T_BODY_B, "Recovery", C_SNOW);
    text_wrap(c, 950, 216, T_SMALL, "Neither mode removes anything or turns off repair. If the "
              "Manager will not open, the Installer app has the same repair tools.",
              C_DIM, 266, 30, 8, 0);
    if (u->wheel)                /* only true with OpenDH's own HOME icons on screen */
        text_wrap(c, 950, 468, T_SMALL, "If Apps doesn't work, tap its HOME icon three times "
                  "within 30 seconds to open Repair.", C_SNOW, 266, 30, 4, 0);
    if (u->icons == 1)
        button(u, c, A_ICONS_ON, 0, 948, 480, 268, 84, "Turn Home icons on", BTN_PLAIN);
    else if (u->icons)
        text_wrap(c, 950, 500, T_SMALL, u->icons == 2 ?
                  "Restart the car to turn the Home icons back on." :
                  "Could not ask for the Home icons back. Nothing changed.",
                  C_AMBER_HI, 266, 30, 3, 0);
    button(u, c, A_RECOVERY, 0, 948, 588, 268, 84, "Open Recovery", BTN_PLAIN);
    if (!u->focus_act) focus(u, A_MODE, (int)u->startup.mode);
}

static void advanced(ui *u, cv *c)
{
    const mg_catalog *m = cat(u);
    int y = 188, i;
    char files_n[160];
    size_t used = 0;
    header(u, c, "Advanced details", "For troubleshooting");
    card(c, 40, 132, 1200, 540, 26);
    row(c, y, "Kernel", m->kernel, C_SNOW); y += 52;
    row(c, y, "Factory screens", m->mounted ? "OpenDH changes active" : "Unchanged", C_SNOW); y += 52;
    row(c, y, "Installer", u->be->gdh, C_SNOW); y += 52;
    row(c, y, "USB drive", u->drive, C_SNOW); y += 52;
    row(c, y, "Waiting change", m->staged, C_SNOW); y += 52;
    files_n[0] = 0;
    for (i = 0; i < m->pkg_count && used < sizeof(files_n); i++)
        used += (size_t)snprintf(files_n + used, sizeof(files_n) - used, "%s%s", i ? ", " : "",
                                 m->pkgs[i].file);
    row(c, y, "Update files", files_n, C_SNOW); y += 52;
    for (i = 0; i < m->pkg_count; i++)
        if (m->pkgs[i].key[0]) break;
    row(c, y, "Signing key", i < m->pkg_count ? m->pkgs[i].key : "", C_SNOW); y += 52;
    for (i = 0; i < m->problem_count && i < 3; i++, y += 34)
        text_fit(c, 72, y, T_SMALL, m->problems[i], C_AMBER_HI, 1140);
}

static const char *event_text(const char *e)
{
    if (!strcmp(e, "installed")) return "Installed";
    if (!strcmp(e, "uninstalled")) return "Removed";
    if (!strcmp(e, "rolled-back")) return "Went back a version";
    if (!strcmp(e, "install-failed")) return "Install did not finish";
    if (!strcmp(e, "staged-failed")) return "Change after restart failed";
    if (!strcmp(e, "recovering")) return "Repaired an interrupted change";
    if (!strcmp(e, "confirmed")) return "Update confirmed";
    return e;
}

static void history(ui *u, cv *c)
{
    const mg_catalog *m = cat(u);
    int i, y = 132;
    header(u, c, "History", "Newest first");
    if (!m->event_count)
        empty_state(c, "restart", "Nothing yet", "Installs and removals are listed here.", 220);
    for (i = m->event_count - 1; i >= 0 && y < 640; i--, y += 86) {
        const mg_event *e = &m->events[i];
        char when[32], what[220];
        card(c, 40, y, 1200, 76, 16);
        snprintf(when, sizeof(when), "%.10s  %.5s UTC", e->time, strlen(e->time) > 11 ? e->time + 11 : "");
        snprintf(what, sizeof(what), "%s%s%s %s", e->apps, e->apps[0] ? "  " : "", e->bundle,
                 e->version);
        text_draw(c, 66, y + 48, T_SMALL, when, C_DIM);
        text_fit(c, 360, y + 48, T_BODY_B, event_text(e->event), C_SNOW, 420);
        text_fit(c, 800, y + 48, T_SMALL, what, C_SILVER, 420);
    }
}

static void error_screen(ui *u, cv *c)
{
    const be_result *r = &u->be->res;
    int old = strstr(r->detail, "unknown command") != NULL;
    icon(c, "warning", UI_W / 2 - 70, 100, 140, 255);
    text_center(c, UI_W / 2, 318, T_HERO,
                old ? "OpenDH needs an update first" : r->title, C_SNOW, 1160);
    text_wrap(c, UI_W / 2, 374, T_BODY,
              old ? "This car's OpenDH installer is older than the Manager. Update OpenDH with "
                    "the Installer app, then open the Manager again." : r->message,
              C_SILVER, 900, 38, 3, 1);
    if (u->show_details) text_wrap(c, UI_W / 2, 494, T_SMALL, r->detail, C_DIM, 1000, 30, 3, 1);
    else if (!old) text_wrap(c, UI_W / 2, 494, T_BODY_B, r->action, C_AMBER_HI, 900, 36, 2, 1);
    button(u, c, A_EXIT, 0, 220, 612, 260, 84, "Exit", BTN_PLAIN);
    button(u, c, A_DETAILS, 0, 510, 612, 260, 84, "Details", BTN_PLAIN);
    button(u, c, A_RESCAN, 0, 800, 612, 260, 84, "Try again", BTN_PRIMARY);
    if (!u->focus_act) focus(u, A_RESCAN, 0);
}

/* ============================================================ first run ==== */

/* One plain line about what is actually on this car, for Welcome. */
static void car_state_line(const ui *u, char *out, size_t n)
{
    const mg_catalog *c = cat(u);
    int apps = mg_count_user_apps(c), fresh = mg_count_user_available(c);
    char names[150];
    if (!c->installed) {
        snprintf(out, n, "On this car: OpenDH is not installed yet.%s",
                 fresh ? " Apps are ready on the USB drive." : "");
        return;
    }
    if (apps) {
        app_names(c, names, sizeof(names), 3);
        snprintf(out, n, "On this car: %d app%s installed (%s).", apps, apps == 1 ? "" : "s", names);
    } else {
        snprintf(out, n, "On this car: OpenDH core is installed. No apps yet.");
    }
    if (fresh) {
        size_t used = strlen(out);
        if (used + 48 < n)
            snprintf(out + used, n - used, " %d more ready on the USB drive.", fresh);
    }
}

static void welcome(ui *u, cv *c)
{
    char state[MG_LONG];
    usb_chip(u, c);
    cv_light(c, 232, 300, 260, C_AMBER, 70);
    icon(c, "mark", 72, 140, 320, 255);
    cv_image(c, 108, 486, 248, 248 * art("wordmark")->h / art("wordmark")->w, art("wordmark"), 255);
    text_draw(c, 440, 212, T_HERO, "Welcome to OpenDH", C_SNOW);
    text_wrap(c, 440, 272, T_BODY,
              "Add apps to your car's screen from a USB drive. The factory screens you use stay.",
              C_SILVER, 760, 38, 2, 0);
    text_wrap(c, 440, 372, T_BODY,
              "You choose what is installed, and nothing changes until you press Install.",
              C_SILVER, 760, 38, 2, 0);
    car_state_line(u, state, sizeof(state));
    text_wrap(c, 440, 476, T_BODY_B, state, C_SNOW, 800, 34, 2, 0);
    button(u, c, A_NOT_NOW, 0, 440, 600, 220, 96, "Not now", BTN_PLAIN);
    button(u, c, A_GET_STARTED, 0, 690, 600, 400, 96, "Get started", BTN_PRIMARY);
    if (!u->focus_act) focus(u, A_GET_STARTED, 0);
}

/* The first start after something is already on the car: ready, or what is still
 * outstanding. */
static void welcome_back(ui *u, cv *c)
{
    const mg_catalog *m = cat(u);
    char names[150];
    int apps = mg_count_user_apps(m), recover = 0, ready = 0;
    const char *a = "warning";
    uint32_t tone = C_AMBER;
    sv_state s;

    sv_init(&s, SV_WELCOME_BACK);
    s.usb = SV_USB_NOT_NEEDED;
    s.restart = SV_RESTART_NO;
    s.find = find_now(u);
    if (m->interrupted[0] || m->problem_count) {
        s.stage = SV_RECOVERY;
        recover = 1;
        if (!m->interrupted[0]) {
            mg_copy(s.happening, sizeof(s.happening), "Some installed files have changed.");
            mg_copy(s.todo, sizeof(s.todo), "Open Recovery and check OpenDH.");
        }
    } else if (m->staged[0] || u->restart_due || m->pending[0]) {
        s.stage = SV_RESTART;
        s.restart = SV_RESTART_NOW;
        a = "restart";
    } else if (u->verified < 0) {
        s.stage = SV_FAILED;
        recover = 1;
        mg_copy(s.title, sizeof(s.title), "A change did not take effect");
        if (mg_rolled_back(m)) {
            mg_copy(s.title, sizeof(s.title), "The update did not start properly");
            mg_copy(s.happening, sizeof(s.happening),
                    "The version before is back. Apps and settings are unchanged.");
        } else
            mg_copy(s.happening, sizeof(s.happening),
                    "The car restarted, but the change you asked for is not there.");
        mg_copy(s.todo, sizeof(s.todo), "Open Recovery to check what happened.");
    } else {
        ready = 1;
        s.verified = 1;
        a = "check";
        tone = C_OK;
        if (u->verified > 0) s.restart = SV_RESTART_DONE;
        mg_copy(s.title, sizeof(s.title), "OpenDH is ready");
        if (apps) {
            app_names(m, names, sizeof(names), 3);
            snprintf(s.happening, sizeof(s.happening), "%d app%s installed: %s.", apps,
                     apps == 1 ? "" : "s", names);
        } else {
            mg_copy(s.happening, sizeof(s.happening), "OpenDH core is installed. No apps yet.");
        }
        mg_copy(s.todo, sizeof(s.todo), u->verified > 0 ? "Your last change was applied and checked."
                                                        : "Installed files match their records.");
    }
    usb_chip(u, c);
    sv_draw(c, &s, art(a), tone, NULL, u->now);
    button(u, c, A_DONE, 0, 300, 608, 320, 88, "Done", recover ? BTN_PLAIN : BTN_PRIMARY);
    if (recover)
        button(u, c, A_RECOVERY_GO, 0, 660, 608, 320, 88, "Open Recovery", BTN_PRIMARY);
    else if (ready)
        button(u, c, A_OPEN_APPS, 0, 660, 608, 320, 88, apps ? "Manage apps" : "Add apps",
               BTN_PLAIN);
    if (!u->focus_act) focus(u, recover ? A_RECOVERY_GO : A_DONE, 0);
}

static void overview(ui *u, cv *c)
{
    static const struct { const char *art, *title, *sub; } STEPS[5] = {
        { "usb", "Check USB", "Find your signed package." },
        { "apps", "Choose apps", "Pick apps. Core is included." },
        { "check", "Review", "Check the list, then confirm." },
        { "updates", "Install", "Keep the car on and USB in." },
        { "restart", "Restart", "Some changes finish at restart." },
    };
    int i;
    header(u, c, "How setup works",
           "A few short steps. Nothing changes until you install.");
    for (i = 0; i < 5; i++) {
        int x = 40 + i * 244, w = 228, y = 144, h = 236;
        char num[4];
        card(c, x, y, w, h, 22);
        cv_round(c, x + 16, y + 14, 40, 40, 20, C_GRAPHITE, C_GRAPHITE, 235);
        snprintf(num, sizeof(num), "%d", i + 1);
        text_center(c, x + 36, y + 43, T_BODY_B, num, C_AMBER_HI, 34);
        icon(c, STEPS[i].art, x + w / 2 - 36, y + 62, 72, 255);
        text_center(c, x + w / 2, y + 168, T_BODY_B, STEPS[i].title, C_SNOW, w - 20);
        text_wrap(c, x + w / 2, y + 198, T_SMALL, STEPS[i].sub, C_DIM, w - 26, 26, 2, 1);
    }
    card(c, 40, 398, 592, 150, 22);
    icon(c, "check", 64, 420, 48, 255);
    text_draw(c, 132, 452, T_BODY_B, "What stays factory", C_SNOW);
    text_wrap(c, 64, 490, T_SMALL,
              "Your car's own home screen, camera, phone and settings stay as they are.",
              C_SILVER, 544, 30, 2, 0);
    card(c, 648, 398, 592, 150, 22);
    icon(c, "recovery", 672, 420, 48, 255);
    text_draw(c, 740, 452, T_BODY_B, "If something goes wrong", C_SNOW);
    text_wrap(c, 672, 490, T_SMALL,
              "Recovery can put back an interrupted change. The Installer app stays.",
              C_SILVER, 544, 30, 2, 0);
    button(u, c, A_NOT_NOW, 0, 300, 608, 320, 88, "Not now", BTN_PLAIN);
    button(u, c, A_CHECK_CAR, 0, 660, 608, 320, 88, "Check my car", BTN_PRIMARY);
    if (!u->focus_act) focus(u, A_CHECK_CAR, 0);
}

static void ready_screen(ui *u, cv *c)
{
    const mg_catalog *m = cat(u);
    mg_ready_row rows[6];
    int n = mg_readiness(m, u->drives, u->restart_due, rows);
    int i, ok = mg_readiness_ok(rows, n), choices = mg_count_user_choices(m);
    int recovery = m->interrupted[0] || m->problem_count || m->staged[0] || m->pending[0];
    header(u, c, "Check before you start", "Read only. Nothing has changed yet.");
    for (i = 0; i < n; i++) {
        int y = 124 + i * 80;
        uint32_t col = rows[i].state == MG_READY_PASS ? C_OK :
                       rows[i].state == MG_READY_WARN ? C_AMBER_HI : C_BAD;
        card(c, 40, y, 1200, 74, 18);
        if (rows[i].state == MG_READY_REFUSE) cv_ring(c, 40, y, 1200, 74, 18, 1, C_BAD, 170);
        icon(c, rows[i].state == MG_READY_PASS ? "check" : "warning", 62, y + 17, 40, 255);
        text_draw(c, 132, y + 46, T_SMALL, rows[i].label, C_DIM);
        text_fit(c, 400, rows[i].why[0] ? y + 34 : y + 46, T_BODY_B, rows[i].value, col, 780);
        if (rows[i].why[0]) text_fit(c, 400, y + 62, T_SMALL, rows[i].why, C_DIM, 780);
    }
    button(u, c, A_BACK, 0, 40, 612, 280, 84, "Back", BTN_PLAIN);
    if (ok) {
        button(u, c, A_CHECK_AGAIN, 0, 660, 612, 260, 84, "Check again", BTN_PLAIN);
        if (choices > 0)
            button(u, c, A_CHOOSE, 0, 944, 612, 296, 84, "Choose apps", BTN_PRIMARY);
        else
            button(u, c, A_UPDATES, 0, 944, 612, 296, 84, "Open Updates", BTN_PRIMARY);
        if (!u->focus_act) focus(u, choices > 0 ? A_CHOOSE : A_CHECK_AGAIN, 0);
    } else {
        if (recovery)
            button(u, c, A_RECOVERY_GO, 0, 660, 612, 260, 84, "Open Recovery", BTN_PLAIN);
        button(u, c, A_CHECK_AGAIN, 0, 944, 612, 296, 84, "Check again", BTN_PRIMARY);
        if (!u->focus_act) focus(u, A_CHECK_AGAIN, 0);
    }
}

void ui_draw(ui *u, cv *c)
{
    ui_action before = u->focus_act;
    int before_arg = u->focus_arg;
    u->n_items = 0;
    background(c);
    switch (slow_read(u) ? SC_LOADING : u->scr) {
    case SC_LOADING:
        icon(c, "mark", UI_W / 2 - 80, 150, 160, 255);
        text_center(c, UI_W / 2, 390, T_LARGE, u->drives ? "Reading your USB drive"
                                                         : "Getting things ready", C_SNOW, 900);
        bar(c, 430, u->now);
        if (slow_read(u)) {
            text_center(c, UI_W / 2, 500, T_BODY,
                        "This is taking longer than usual. Nothing is being changed.",
                        C_AMBER_HI, 1100);
            text_center(c, UI_W / 2, 540, T_BODY,
                        "Wait, or close the Manager and open it again.", C_DIM, 1100);
            focus(u, A_EXIT, 0);
            button(u, c, A_EXIT, 0, 440, 588, 400, 88, "Close Manager", BTN_PLAIN);
        }
        break;
    case SC_HOME:     home(u, c); break;
    case SC_APPS:     apps(u, c); break;
    case SC_DETAIL:   detail(u, c); break;
    case SC_APPINFO:  appinfo(u, c); break;
    case SC_FILES:    files(u, c); break;
    case SC_REVIEW:   review_screen(u, c); break;
    case SC_PROGRESS: progress(u, c); break;
    case SC_RESULT:   result(u, c); break;
    case SC_UPDATES:  updates(u, c); break;
    case SC_RECOVERY: recovery(u, c); break;
    case SC_HEALTH:   health(u, c); break;
    case SC_CONFIRM:  confirm_screen(u, c); break;
    case SC_SETTINGS: settings(u, c); break;
    case SC_STARTUP:  startup_screen(u, c); break;
    case SC_ADVANCED: advanced(u, c); break;
    case SC_HISTORY:  history(u, c); break;
    case SC_ERROR:    error_screen(u, c); break;
    case SC_WELCOME:      welcome(u, c); break;
    case SC_WELCOME_BACK: welcome_back(u, c); break;
    case SC_OVERVIEW:     overview(u, c); break;
    case SC_READY:        ready_screen(u, c); break;
    }
    if (u->toast[0]) {
        int w = text_width(T_BODY_B, u->toast) + 72;
        if (w > 1160) w = 1160;
        cv_glow(c, (UI_W - w) / 2, 544, w, 66, 33, 18, 0x000000, 200);
        cv_round(c, (UI_W - w) / 2, 544, w, 66, 33, 0x39424F, 0x2F3743, 255);
        cv_ring(c, (UI_W - w) / 2, 544, w, 66, 33, 2, C_AMBER, 200);
        text_center(c, UI_W / 2, 586, T_BODY_B, u->toast, C_SNOW, w - 40);
    }
    /* The focused control can vanish (a filter, a page): keep the knob usable. */
    if (u->n_items && focus_index(u) < 0) {
        focus(u, u->items[u->n_items > 1 && u->items[0].act == A_BACK].act,
              u->items[u->n_items > 1 && u->items[0].act == A_BACK].arg);
        u->dirty = 2;
    } else if (u->focus_act != before || u->focus_arg != before_arg) {
        u->dirty = 2;            /* a default was chosen while drawing: draw again */
    } else {
        u->dirty = 0;
    }
}
