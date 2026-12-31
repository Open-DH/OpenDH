/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * installer_core.h - pure parsing, command and safety logic for the OpenDH
 * Installer applet (no X11, no process creation; host-testable).
 *
 * The applet is a data-only USB update UI for an already-provisioned unit. It
 * never runs media code and never passes gdh override flags (see
 * installer_argv_*). All strings are bounded, NUL-terminated C strings.
 */
#ifndef ODH_INSTALLER_CORE_H
#define ODH_INSTALLER_CORE_H

#include <stddef.h>

#define INSTALLER_MAX_CANDIDATES 5
#define INSTALLER_PATH_MAX       512
#define INSTALLER_TEXT_MAX       512
#define INSTALLER_LINE_MAX       240
#define INSTALLER_PLAN_MAX       4
#define INSTALLER_REASON_MAX     4
#define INSTALLER_VERDICT_MAX    3
#define INSTALLER_STATUS_MAX     16384

#define INSTALLER_GDH_DEFAULT    "/home/meego/opendh/gdh/bin/gdh"
#define INSTALLER_STATUS_DEFAULT "/home/meego/.gdh/logs/update-status.json"

typedef struct {
    char path[INSTALLER_PATH_MAX];
    long long size;
} installer_candidate;

/* What a change leaves on the car and why, from gdh's `final` lines
 * (gdh/retain.py). `installed` ties the approval to the set it was made from. */
#define INSTALLER_RETAIN_MAX  48
#define INSTALLER_RETAIN_LINES 96

typedef struct {
    char action[12];
    char name[64];
    char why[200];
} installer_retained_row;

typedef struct {
    int count;
    int dropped;           /* rows that did not fit: the list is not complete */
    char installed[65];
    installer_retained_row row[INSTALLER_RETAIN_MAX];
} installer_retained;

typedef struct {
    char id[64];
    char version[32];
    char created[40];
    char key_id[40];
} installer_bundle_info;

/* Result of one read-only `gdh check BUNDLE` run. */
typedef struct {
    char archive_sha256[65], selection_sha256[65];
    installer_retained retained;
    int have_bundle;
    installer_bundle_info bundle;
    char gate_line[INSTALLER_LINE_MAX];                /* "gate: ..." */
    char verdicts[INSTALLER_VERDICT_MAX][INSTALLER_LINE_MAX];
    int verdict_count;
    char reasons[INSTALLER_REASON_MAX][INSTALLER_LINE_MAX];
    int reason_count;
    int reasons_more;
    char error[INSTALLER_TEXT_MAX];                    /* "gdh: ..." or generic */
    char plan[INSTALLER_PLAN_MAX][INSTALLER_LINE_MAX];
    int plan_count;                                    /* stored lines */
    int plan_total;                                    /* all plan lines seen */
    int ok;                                            /* 1 only on check OK */
    int exit_code;                                     /* raw wait status code, or -signal */
} installer_check;

/* Parsed `.gdh/logs/update-status.json` (written by `gdh update`). */
typedef struct {
    char phase[40];
    int writer_pid;
    int percent;
    int done;
    int ok;                /* -1 unknown/null, 0 false, 1 true */
    int safe_to_remove;
    int pending;
    int have_pending;
    char title[INSTALLER_TEXT_MAX];
    char message[INSTALLER_TEXT_MAX];
    char action[INSTALLER_TEXT_MAX];
    char reason[64];
    char detail[INSTALLER_TEXT_MAX];
    char bundle[64];
    char version[32];
    int valid;
} installer_status;

typedef enum {
    INSTALLER_RESULT_NONE = 0,
    INSTALLER_RESULT_INSTALLED,
    INSTALLER_RESULT_RESTART_FINISH,
    INSTALLER_RESULT_RESTART_INSTALL,
    INSTALLER_RESULT_UP_TO_DATE,
    INSTALLER_RESULT_FAILED
} installer_result_kind;

/* Outcome of a `gdh rollback --yes` or `gdh uninstall --all --yes` run. Both
 * are synchronous and print one plain line; neither uses update-status.json. */
typedef enum {
    INSTALLER_LIFECYCLE_NONE = 0,
    INSTALLER_LIFECYCLE_DONE,      /* completed now: exit 0, recognized success line */
    INSTALLER_LIFECYCLE_STAGED,    /* overlay mounted: will run at the next restart */
    INSTALLER_LIFECYCLE_REFUSED,   /* Refused: nothing was changed */
    INSTALLER_LIFECYCLE_FAILED     /* unexpected exit code, signal or output */
} installer_lifecycle_kind;

typedef struct {
    installer_lifecycle_kind kind;
    char message[INSTALLER_TEXT_MAX]; /* the line to show the owner */
    int exit_code;
} installer_lifecycle;

/* ---- paths, fixed argv and child environment ------------------------------ */
int installer_path_absolute(const char *p);
int installer_path_is_media(const char *p);
int installer_path_safe(const char *p);
int installer_gdh_path_valid(const char *p);
int installer_status_path_valid(const char *p);
void installer_default_gdh_path(const char *env_override, char *out, size_t n);
void installer_default_status_path(const char *env_override, char *out, size_t n);

/* The one-time installation's engine is never updated. Before 0.3.7 it cannot
 * list what a change keeps (`preview`, --expected-installed), and this applet
 * is its independent repair tool, so it must still work with it. */
int installer_engine_legacy(const char *gdh);
void installer_set_legacy(int on);
void installer_legacy_retained(installer_retained *out);

/* Fixed argv; returns argc (excluding NULL) or -1 on bad input. The bundle path
 * must be absolute/safe so it can never be read as an option. */
int installer_argv_scan(const char *gdh, const char **argv, int max);
int installer_argv_check(const char *gdh, const char *bundle, const char **argv, int max);
int installer_argv_update(const char *gdh, const char *bundle, const char *sha,
                          const char *selection, const char **argv, int max);

/* Roll back: restore the previous installed slot (a DIFFERENT version from
 * the one now installed). No bundle argument. Always passes --at-restart:
 * gdh stages it for the next start when an overlay is mounted (the normal
 * running state from the first reboot after any install onward) instead of
 * refusing outright, and still runs it now when nothing is mounted. */
int installer_argv_rollback(const char *gdh, const char *installed, const char **argv, int max);
/* Remove: uninstall every tracked component, verified against pre-install
 * records. No bundle argument; never partial (the applet offers no COMPONENT
 * form). Always passes --at-restart, for the same reason as Roll back above. */
int installer_argv_uninstall(const char *gdh, const char *installed, const char **argv, int max);
/* Read only: what "rollback", "remove" (everything) or "recover" leaves. */
int installer_argv_preview(const char *gdh, const char *what, const char **argv, int max);

void installer_parse_retained(const char *text, installer_retained *out);
/* One line per (action, reason) group, wrapped at `cols`, every component named.
 * Returns the line count, or -1 when the whole list cannot be shown. */
int installer_retained_lines(const installer_retained *r, int cols,
                             char lines[][INSTALLER_LINE_MAX], int max);
/* Repair: finish or safely undo an interrupted installer operation, without
 * changing which version is installed. Never passes --force: that escapes a
 * corrupt factory snapshot and the applet never makes that call unattended.
 * Always passes --at-restart, for the same reason as Roll back/Remove above:
 * without it, gdh refuses outright whenever an overlay is mounted (the normal
 * running state of the car) even when nothing is interrupted at all. With it,
 * and only when something is genuinely interrupted, gdh stages the repair for
 * the next start instead of refusing; still runs immediately when nothing is
 * mounted. */
int installer_argv_recover(const char *gdh, const char **argv, int max);

/* Whitelisted child environment: PATH, HOME, LD_LIBRARY_PATH, locale, USER and
 * LOGNAME only. GDH_* overrides and PYTHONPATH are deliberately not inherited. */
int installer_envp_build(char **out, int max_out, char *storage, size_t storage_n);

/* Safe mode: ask the boot guard to try OpenDH again at the next start. */
#define INSTALLER_RESUME_REQUEST "/home/meego/.gdh/resume_request"
#define INSTALLER_NOTICE_CLOSED "/home/meego/.gdh/notice_closed"
int installer_request_resume(const char *path);    /* 0 written and synced */

/* ---- parsers -------------------------------------------------------------- */
/* `gdh scan-media`: each valid line is "<absolute path>\t<size>". Returns stored
 * candidates (<= max, <= INSTALLER_MAX_CANDIDATES); *total gets all valid ones. */
int installer_parse_scan(const char *text, installer_candidate *out, int max, int *total);

/* Parses combined stdout/stderr and exit status of `gdh check BUNDLE`.
 * `exit_code` is WEXITSTATUS when normal, 0 if signaled; `signaled` is the
 * signal number or 0. */
void installer_parse_check(const char *text, int exit_code, int signaled, installer_check *out);

/* Parses combined stdout/stderr and exit status of `gdh rollback --yes` or
 * `gdh uninstall --all --yes`. `exit_code` is WEXITSTATUS when normal, 0 if
 * signaled; `signaled` is the signal number or 0. */
void installer_parse_lifecycle(const char *text, int exit_code, int signaled,
                                installer_lifecycle *out);

/* Parses combined stdout/stderr and exit status of `gdh recover` (no --force).
 * Exit codes: 0 nothing to recover, 5 recovered, 3 abandoned (manual recovery
 * needed). `exit_code` is WEXITSTATUS when normal, 0 if signaled; `signaled`
 * is the signal number or 0. */
void installer_parse_recover(const char *text, int exit_code, int signaled,
                             installer_lifecycle *out);

/* Parses update-status.json; returns 1 when it is a well-formed top-level
 * object (out->valid set), 0 otherwise. */
int installer_parse_status(const char *json, installer_status *out);

/* Reads a small status file read-only. Returns 1 when read, 0 when absent,
 * -1 on error/too large. */
int installer_read_status_file(const char *path, char *out, size_t n, int *exists);

int installer_json_get_string(const char *json, const char *key, char *out, size_t n);
int installer_json_get_int(const char *json, const char *key, int *out);
int installer_json_get_bool(const char *json, const char *key, int *out);

installer_result_kind installer_status_result(const installer_status *st);
const char *installer_phase_label(const char *phase);
const char *installer_phase_detail(const char *phase);
int installer_phase_in_progress(const char *phase);

/* ---- text helpers --------------------------------------------------------- */
/* Word-wraps at `cols` display columns; returns total logical lines (which may
 * exceed max_lines, in which case only the first max_lines are stored). */
int installer_wrap_text(const char *src, int cols, char lines[][INSTALLER_LINE_MAX], int max_lines);
void installer_fit_text(const char *src, char *out, size_t n, size_t max_cols);
const char *installer_basename(const char *path);

#endif
