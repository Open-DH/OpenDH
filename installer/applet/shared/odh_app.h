/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * odh_app.h - the lifecycle 1.x skeleton every OpenDH HU app shares (App Kit M3).
 *
 *   odh_app app;
 *   if (odh_app_init(&app, "airplay", ODH_APP_SINGLE | ODH_APP_PDEATHSIG, stdout))
 *       return ODH_EXIT_ERROR;                  // another copy runs
 *   while (!odh_app_should_stop(&app)) {
 *       ... hk_poll(): HK_HOME -> odh_app_leave(&app, ODH_LEAVE_HOME) ...
 *       ... odh_guard_check(): CAMERA -> odh_app_leave(&app, ODH_LEAVE_CAMERA) ...
 *   }
 *   odh_app_hide(&app, stop_decoder, ctx, dpy, win);   // decoder first, then unmap
 *   return odh_app_finish(&app);                     // logs and returns the exit code
 *
 * Contract: contracts/lifecycle.md. Exit code 20 (ODH_EXIT_FACTORY) for HOME, a
 * factory button, the camera, a covering factory screen and a lost window; 0 for the
 * app's own Back, a stop request or an idle timeout; 1 for errors. The reason is one
 * log line, `[odh] leave reason=<r> code=<n>`, and the state file, never a new code.
 *
 * Foreground (key-events 1.1): init writes the app id to /tmp/opendh/foreground, so
 * the knob reaches the app that is on screen even when the dashboard started it;
 * finish puts back what was there before, if the file still names this app.
 *
 * Header + one .c, C89 with POSIX, no allocation. Old conventions keep working:
 * the legacy stop file passed to odh_app_stop_file() is honoured as well.
 */
#ifndef ODH_APP_H
#define ODH_APP_H

#include <signal.h>
#include <stdio.h>
#include <X11/Xlib.h>
#include "odh_contract.h"

#define ODH_APP_SINGLE    0x1   /* flock /tmp/opendh/<id>.lock; a second copy exits 1 */
#define ODH_APP_PDEATHSIG 0x2   /* SIGTERM when the starting process (dashboard) dies */

/* Leave reasons (lifecycle.md). The first leave wins; later ones are ignored. */
#define ODH_LEAVE_HOME     "home"
#define ODH_LEAVE_BUTTON   "button"
#define ODH_LEAVE_CAMERA   "camera"
#define ODH_LEAVE_COVERED  "covered"
#define ODH_LEAVE_UNMAPPED "unmapped"
#define ODH_LEAVE_BACK     "back"
#define ODH_LEAVE_STOP     "stop"
#define ODH_LEAVE_IDLE     "idle"
#define ODH_LEAVE_DONE     "done"
#define ODH_LEAVE_ERROR    "error"

typedef struct {
    char id[32];
    FILE *log;
    int lock_fd;
    char lock_path[96];
    char stop_path[96];
    char legacy_stop[128];
    const char *reason;   /* NULL while running */
    int code;
    char state_path[128];
    char prev_fg[32];     /* /tmp/opendh/foreground before us ("" = no file) */
} odh_app;

/* 0 on success; -1 when ODH_APP_SINGLE finds another copy (logged). Installs
 * SIGTERM/SIGINT handlers (-> leave "stop"), ignores SIGPIPE, removes stale stop
 * files, writes state=running. log may be NULL (stdout). */
int odh_app_init(odh_app *a, const char *id, unsigned flags, FILE *log);
/* Also honour an app's pre-kit stop file (e.g. /tmp/airplay_hu.stop). */
void odh_app_stop_file(odh_app *a, const char *legacy_path);
/* 1 once a leave reason is set, a signal arrived or a stop file exists. */
int odh_app_should_stop(odh_app *a);
/* Record why we leave (first call wins) and the matching exit code. */
void odh_app_leave(odh_app *a, const char *reason, const char *detail);
/* Leave for a hard-key class from odh_hardkeys.h hk_class(): HOME/NAV only.
 * Returns 1 when the key made the app leave. */
int odh_app_key(odh_app *a, int hk_cls, int code);
/* The lifecycle teardown order for a window that shows video: stop the decoder
 * (EMGD overlay planes survive an unmap), then unmap and flush. stop may be NULL. */
void odh_app_hide(odh_app *a, void (*stop)(void *), void *ctx, Display *dpy, Window w);
/* Log `[odh] leave reason=... code=...`, write the state file, drop the lock and
 * return the exit code for main(). */
int odh_app_finish(odh_app *a);
/* Exit code for a reason (for callers that do their own logging). */
int odh_exit_code_for(const char *reason);

#endif
