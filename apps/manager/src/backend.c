/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* backend.c - see backend.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "backend.h"

/* The updatable engine's front door; it runs the installed base engine itself
 * whenever the updated copy is damaged or cannot start. */
#define CORE_GDH "/home/meego/opendh/apps/engine/bin/gdh"
#define NOTE_DEFAULT "/home/meego/.gdh-manager/expect"
#define WELCOME_DEFAULT "/home/meego/.gdh-manager/welcome"
#define STARTUP_DEFAULT "/home/meego/.gdh-manager/startup"
#define APPLIED_DEFAULT "/home/meego/.gdh/startup-applied"
#define READ_TIMEOUT_S 300.0

static void env_path(const char *name, const char *fallback, char *out, size_t n)
{
    const char *v = getenv(name);
    mg_copy(out, n, v && v[0] == '/' && !installer_path_is_media(v) ? v : fallback);
}

void be_init(backend *b)
{
    memset(b, 0, sizeof(*b));
    installer_default_gdh_path(getenv("ODH_GDH"), b->gdh, sizeof(b->gdh));
    mg_copy(b->base_gdh, sizeof(b->base_gdh), b->gdh);
    {
        const char *core = getenv("ODH_GDH_CORE");
        if (!core && !getenv("ODH_GDH")) core = CORE_GDH;
        if (core && installer_gdh_path_valid(core) && access(core, X_OK) == 0) {
            mg_copy(b->gdh, sizeof(b->gdh), core);
            b->core = 1;
        }
    }
    installer_default_status_path(getenv("ODH_GDH_STATUS"), b->status, sizeof(b->status));
    if (!installer_status_path_valid(b->status))
        mg_copy(b->status, sizeof(b->status), INSTALLER_STATUS_DEFAULT);
    env_path("ODH_MANAGER_NOTE", NOTE_DEFAULT, b->note, sizeof(b->note));
    env_path("ODH_MANAGER_WELCOME", WELCOME_DEFAULT, b->welcome, sizeof(b->welcome));
    env_path("ODH_MANAGER_STARTUP", STARTUP_DEFAULT, b->startup, sizeof(b->startup));
    env_path("ODH_MANAGER_STARTUP_APPLIED", APPLIED_DEFAULT, b->startup_applied,
             sizeof(b->startup_applied));
    env_path("ODH_MOUNTS", "/proc/mounts", b->mounts, sizeof(b->mounts));
    b->env_ok = installer_envp_build(b->envp, 16, b->env_storage, sizeof(b->env_storage)) >= 0;
}

static const char *wheel_path(const char *env, const char *fallback)
{
    const char *v = getenv(env);
    return v && v[0] == '/' ? v : fallback;
}

/* The HOME icons are in use when the boot guard's wrapper is mounted over the factory
 * HOME program and that HOME stayed up: a fallback to the plain wheel never says so. */
int be_wheel_active(const backend *b)
{
    char line[512], at[256];
    FILE *f = fopen(b->mounts, "r");
    int found = 0;
    if (!f) return 0;
    while (!found && fgets(line, sizeof(line), f))
        found = sscanf(line, "%*s %255s", at) == 1 && !strcmp(at, "/app/bin/AppHomeMenu");
    fclose(f);
    return found && access(wheel_path("ODH_MANAGER_WHEEL_HEALTHY", "/tmp/opendh-home/healthy"),
                           F_OK) == 0;
}

/* Turned off after repeated failures: the guard says so in its start log, which only
 * root writes. */
int be_icons_disabled(void)
{
    char line[512];
    FILE *f = fopen(wheel_path("ODH_MANAGER_HOME_LOG", "/tmp/opendh-boot/log"), "r");
    int off = 0;
    if (!f) return 0;
    while (!off && fgets(line, sizeof(line), f))
        off = strstr(line, "disabled after failures") != NULL;
    fclose(f);
    return off;
}

/* The guard reads and removes this at the next start. 0 once written and synced. */
int be_icons_retry(void)
{
    return installer_request_resume(wheel_path("ODH_MANAGER_ICONS_REQUEST",
                                               "/home/meego/.gdh/home_icons_request"));
}

static void fail(backend *b, const char *title, const char *message, const char *action)
{
    memset(&b->res, 0, sizeof(b->res));
    b->res.outcome = RES_FAILED;
    mg_copy(b->res.title, sizeof(b->res.title), title);
    mg_copy(b->res.message, sizeof(b->res.message), message);
    mg_copy(b->res.action, sizeof(b->res.action), action);
}

/* args: NULL-terminated list after "gdh". capture=0 detaches (a change that must
 * finish even if the owner leaves the screen). */
/* Stop waiting for a read. A gdh stuck on a pulled drive cannot die until the
 * kernel gives up, so this never waits for it: the screen must stay usable. */
static void abandon_read(backend *b)
{
    if (b->proc.running && b->proc.pid > 0) (void)kill(b->proc.pid, SIGKILL);
    b->proc.running = 0;
    gdh_proc_close(&b->proc);
    b->op = OP_NONE;
    b->started = 0;
}

static int start(backend *b, be_op op, const char *const *args, int capture)
{
    const char *argv[14];
    int n = 1;
    if (b->op != OP_NONE) return -1;
    memset(&b->res, 0, sizeof(b->res));
    argv[0] = b->gdh;
    while (*args && n < 13) argv[n++] = *args++;
    argv[n] = NULL;
    if (!b->env_ok || !installer_gdh_path_valid(b->gdh) || access(b->gdh, X_OK) != 0) {
        fail(b, "OpenDH is not set up",
             "The OpenDH installer was not found on this screen. Nothing was changed.",
             "OpenDH has to be set up once before the Manager can be used. Open the "
             "Installer app or use an OpenDH USB drive.");
        snprintf(b->res.detail, sizeof(b->res.detail), "%s: %s", b->gdh, strerror(errno));
        return -1;
    }
    if (gdh_proc_spawn(&b->proc, b->gdh, argv, b->envp, capture,
                       capture ? b->buf : NULL, capture ? sizeof(b->buf) : 0) != 0) {
        fail(b, "That could not be started", "Nothing was changed.", "Try again.");
        mg_copy(b->res.detail, sizeof(b->res.detail), strerror(errno));
        return -1;
    }
    b->started = 0;
    b->op = op;
    return 0;
}

int be_catalog(backend *b)
{
    static const char *const args[] = { "catalog", NULL };
    b->cat_error[0] = 0;
    return start(b, OP_CATALOG, args, 1);
}

static int refuse_path(backend *b, const char *package)
{
    if (installer_path_safe(package) && access(package, R_OK) == 0) return 0;
    fail(b, "The USB drive was removed",
         "The update file can no longer be read. Nothing was changed.",
         "Insert the drive again, then press Try again.");
    return 1;
}

/* Read the digest from the same immutable catalog snapshot as the choice.
 * A missing digest (older engine) must fail closed even for a manual install. */
static const char *expected(const backend *b, const char *path)
{
    int i;
    for (i = 0; i < b->cat.pkg_count; i++)
        if (!strcmp(path, b->cat.pkgs[i].path)) return b->cat.pkgs[i].sha256;
    return "";
}

/* A change needs the set the owner was shown; without it, nothing starts. */
static int reviewed(backend *b)
{
    if (b->retained.installed[0]) return 1;
    fail(b, "Review this again", "What stays on the car was not listed. Nothing was changed.",
         "Go back and open it again.");
    return 0;
}

int be_preview(backend *b, const char *what, const char *id)
{
    const char *args[5] = { "preview", NULL, NULL, NULL, NULL };
    if (b->op != OP_NONE) return -1;
    memset(&b->retained, 0, sizeof(b->retained));
    if (!strcmp(what, "uninstall")) {
        if (!id || !mg_safe_id(id)) return -1;
        args[1] = "uninstall";
        args[2] = id;
    } else if (!strcmp(what, "remove-all")) {
        args[1] = "uninstall";
        args[2] = "--all";
    } else {
        args[1] = what;
    }
    return start(b, OP_PREVIEW, args, 1);
}

int be_check(backend *b, const char *package, const char *components)
{
    const char *args[] = { "check", package, "--components", components,
                           "--expected-sha256", expected(b, package), NULL };
    if (b->op != OP_NONE || refuse_path(b, package)) return -1;
    memset(&b->retained, 0, sizeof(b->retained));
    return start(b, OP_CHECK, args, 1);
}

int be_apply(backend *b, const char *package, const char *components)
{
    const char *args[] = { "update", "--bundle", package, "--components", components,
                           "--yes",
                           "--expected-sha256", expected(b, package),
                           "--expected-installed", b->retained.installed,
                           b->core && b->apply_now ? "--apply-now" : NULL, NULL };
    int exists = 0;
    if (b->op != OP_NONE || refuse_path(b, package) || !reviewed(b)) return -1;
    b->status_before[0] = 0;
    if (installer_read_status_file(b->status, b->status_before,
                                   sizeof(b->status_before), &exists) != 1)
        b->status_before[0] = 0;
    b->percent = 0;
    b->safe_to_remove = 0;
    b->have_st = 0;
    b->next_poll = 0;
    mg_copy(b->phase, sizeof(b->phase), "starting");
    return start(b, OP_APPLY, args, 0);
}

int be_remove(backend *b, const char *id)
{
    const char *args[] = { "uninstall", id, "--yes", "--at-restart",
                           "--expected-installed", b->retained.installed, NULL };
    if (!mg_safe_id(id) || !reviewed(b)) return -1;
    return start(b, OP_REMOVE, args, 1);
}

int be_remove_all(backend *b)
{
    const char *args[] = { "uninstall", "--all", "--yes", "--at-restart",
                           "--expected-installed", b->retained.installed, NULL };
    if (!reviewed(b)) return -1;
    return start(b, OP_REMOVE_ALL, args, 1);
}

int be_undo(backend *b)
{
    const char *args[] = { "rollback", "--yes", "--at-restart",
                           "--expected-installed", b->retained.installed, NULL };
    if (!reviewed(b)) return -1;
    return start(b, OP_UNDO, args, 1);
}

int be_repair(backend *b)
{
    static const char *const args[] = { "recover", "--at-restart", NULL };
    return start(b, OP_REPAIR, args, 1);
}

int be_restore(backend *b, const char *package, const char *components)
{
    const char *args[] = { "restore", package, "--components", components, "--yes",
                           "--expected-sha256", expected(b, package),
                           "--expected-installed", b->retained.installed, NULL };
    if (b->op != OP_NONE || refuse_path(b, package) || !reviewed(b)) return -1;
    return start(b, OP_RESTORE, args, 1);
}

int be_report(backend *b, const char *directory)
{
    const char *args[] = { "report", "--out", directory, NULL };
    if (!installer_path_safe(directory)) return -1;
    return start(b, OP_REPORT, args, 1);
}

int be_fd(const backend *b)
{
    return b->op != OP_NONE && b->proc.capture ? b->proc.out_fd : -1;
}

/* The line gdh printed after "gdh: ". */
static void gdh_error(const char *buf, char *out, size_t n)
{
    const char *p = strstr(buf, "gdh: "), *end;
    out[0] = 0;
    if (!p) return;
    p += 5;
    end = strchr(p, '\n');
    mg_copy(out, n, p);
    if (end && (size_t)(end - p) < n) out[end - p] = 0;
}

/* A damaged updated engine hands its arguments to the base one. An old base
 * cannot say what would stay, so nothing can be approved: say where to go. */
static void repair_first(backend *b)
{
    int e = b->have_cat ? mg_find(&b->cat, "engine") : -1;
    if (e < 0 || !mg_installed(&b->cat.apps[e]) ||
        !strcmp(b->cat.apps[e].installed, b->cat.gdh)) return;
    fail(b, "Repair OpenDH first", "Nothing was changed. The updated installer is damaged.",
         "Press HOME, then choose Repair.");
    mg_copy(b->res.detail, sizeof(b->res.detail),
            "The updated installer is damaged. Press HOME, then choose Repair.");
}

static void finish_read(backend *b, be_op op)
{
    int code = b->proc.signaled ? -1 : b->proc.exit_code;
    if (op == OP_CATALOG) {
        static mg_catalog next;
        if (code == 0 && !b->proc.truncated && strstr(b->buf, "\nunit\t") &&
            strstr(b->buf, "\nstate\t") && mg_parse_catalog(b->buf, &next)) {
            b->cat = next;
            b->have_cat = 1;
            b->res.outcome = RES_OK;
        } else {
            fail(b, "OpenDH could not be read",
                 "The Manager could not get the list of apps. Nothing was changed.",
                 "Try again. If it keeps happening, restart the screen.");
            gdh_error(b->buf, b->res.detail, sizeof(b->res.detail));
            mg_copy(b->cat_error, sizeof(b->cat_error), b->res.message);
        }
    } else if (op == OP_PREVIEW) {
        installer_parse_retained(b->buf, &b->retained);
        if (code == 0 && !b->proc.truncated && !b->retained.dropped && b->retained.installed[0]) {
            b->res.outcome = RES_OK;
            return;
        }
        memset(&b->retained, 0, sizeof(b->retained));
        fail(b, "That cannot be done now", "Nothing was changed.", "Go back and try again.");
        gdh_error(b->buf, b->res.detail, sizeof(b->res.detail));
        repair_first(b);
    } else if (op == OP_CHECK) {
        if (code == 0) {
            installer_parse_retained(b->buf, &b->retained);
            if (!b->proc.truncated && b->retained.count && !b->retained.dropped &&
                b->retained.installed[0]) {
                b->res.outcome = RES_OK;
                return;
            }
            memset(&b->retained, 0, sizeof(b->retained));
            fail(b, "This cannot be installed", "Nothing was changed.",
                 "What stays on the car could not be listed.");
            repair_first(b);
            return;
        }
        fail(b, code == 4 ? "Not made for this head unit" :
                code == 3 ? "This update file is damaged or not genuine" :
                "This cannot be installed", "Nothing was changed.",
             code == 3 ? "Copy the file to the drive again." : "See the details for the reason.");
        gdh_error(b->buf, b->res.detail, sizeof(b->res.detail));
        if (!b->res.detail[0]) mg_copy(b->res.detail, sizeof(b->res.detail), b->buf);
        repair_first(b);
    } else if (op == OP_REPORT) {
        if (code == 0) {
            memset(&b->res, 0, sizeof(b->res));
            b->res.outcome = RES_OK;
            mg_copy(b->res.title, sizeof(b->res.title), "Report saved");
            mg_copy(b->res.message, sizeof(b->res.message),
                    "Report saved to your USB drive.");
        } else {
            fail(b, "The report was not saved", "The drive may be full or read-only.",
                 "Try another drive.");
            gdh_error(b->buf, b->res.detail, sizeof(b->res.detail));
        }
    }
}

static void finish_change(backend *b, be_op op)
{
    installer_lifecycle r;
    if (op == OP_RESTORE) {
        memset(&b->res, 0, sizeof(b->res));
        if (b->proc.exit_code == 0 && !b->proc.signaled) {
            b->res.outcome = RES_OK;
            mg_copy(b->res.title, sizeof(b->res.title), "Files restored");
            mg_copy(b->res.message, sizeof(b->res.message),
                    "Restored from the drive and checked. The replaced files were kept on the car.");
        } else {
            fail(b, "The files were not restored", "Check OpenDH shows what is still changed.",
                 "Use the drive with the same app versions.");
            gdh_error(b->buf, b->res.detail, sizeof(b->res.detail));
        }
        return;
    }
    if (op == OP_REPAIR)
        installer_parse_recover(b->buf, b->proc.exit_code, b->proc.signaled, &r);
    else
        installer_parse_lifecycle(b->buf, b->proc.exit_code, b->proc.signaled, &r);
    memset(&b->res, 0, sizeof(b->res));
    mg_copy(b->res.detail, sizeof(b->res.detail), r.message);
    switch (r.kind) {
    case INSTALLER_LIFECYCLE_DONE:
        b->res.outcome = RES_OK;
        mg_copy(b->res.title, sizeof(b->res.title),
                op == OP_REMOVE ? "App removed" : op == OP_REMOVE_ALL ? "OpenDH removed" :
                op == OP_UNDO ? "Last change undone" : "Recovered");
        mg_copy(b->res.message, sizeof(b->res.message),
                op == OP_REMOVE_ALL ? "OpenDH was removed and checked. Your factory screens are back." :
                op == OP_REPAIR ? "The interrupted change was recovered." : "Done and checked.");
        break;
    case INSTALLER_LIFECYCLE_STAGED:
        b->res.outcome = RES_RESTART;
        if (op == OP_REMOVE_ALL) {
            mg_copy(b->res.title, sizeof(b->res.title), "Restart to remove OpenDH");
            mg_copy(b->res.message, sizeof(b->res.message),
                    "OpenDH comes off, and the factory screens return, at the next start.");
            mg_copy(b->res.action, sizeof(b->res.action),
                    "Turn the car off, wait a moment, then turn it on again.");
        } else if (op == OP_REMOVE) {
            mg_copy(b->res.title, sizeof(b->res.title), "Restart to remove the app");
            mg_copy(b->res.message, sizeof(b->res.message),
                    "The app is removed when the screen starts again.");
            mg_copy(b->res.action, sizeof(b->res.action),
                    "Turn the car off and on, then open Manager to check it.");
        } else if (op == OP_UNDO) {
            mg_copy(b->res.title, sizeof(b->res.title), "Restart to undo the change");
            mg_copy(b->res.message, sizeof(b->res.message),
                    "Your apps go back to how they were at the next start.");
            mg_copy(b->res.action, sizeof(b->res.action),
                    "Turn the car off and on, then open Manager to check it.");
        } else {
            mg_copy(b->res.title, sizeof(b->res.title),
                    op == OP_REPAIR ? "Restart to finish the change" : "Restart to finish");
            mg_copy(b->res.message, sizeof(b->res.message),
                    "The change happens while the screen starts again.");
            mg_copy(b->res.action, sizeof(b->res.action),
                    "Turn the car off and on, then open Manager to check it.");
        }
        break;
    default:
        fail(b, r.kind == INSTALLER_LIFECYCLE_REFUSED ? "That was not done" : "Something went wrong",
             r.kind == INSTALLER_LIFECYCLE_REFUSED ? "Nothing was changed." :
             "The change may not be complete.",
             "Open Recovery and recover the interrupted change.");
        mg_copy(b->res.detail, sizeof(b->res.detail), r.message);
    }
}

static void poll_status(backend *b, int *changed)
{
    int exists = 0;
    if (installer_read_status_file(b->status, b->status_read, sizeof(b->status_read),
                                   &exists) != 1) return;
    if (!strcmp(b->status_read, b->status_before)) return;
    {
        installer_status current;
        if (!installer_parse_status(b->status_read, &current) || current.writer_pid != b->proc.pid)
            return;
        b->st = current;
    }
    b->have_st = 1;
    if (b->st.percent != b->percent || strcmp(b->phase, b->st.phase) ||
        b->st.safe_to_remove != b->safe_to_remove) *changed = 1;
    b->percent = b->st.percent;
    b->safe_to_remove = b->st.safe_to_remove;
    mg_copy(b->phase, sizeof(b->phase), b->st.phase);
}

static void finish_apply(backend *b)
{
    installer_result_kind k = b->have_st ? installer_status_result(&b->st) : INSTALLER_RESULT_NONE;
    memset(&b->res, 0, sizeof(b->res));
    if (k == INSTALLER_RESULT_NONE && b->have_st && b->st.done && b->st.ok == 1)
        k = INSTALLER_RESULT_INSTALLED;
    switch (k) {
    case INSTALLER_RESULT_INSTALLED:
        b->res.outcome = RES_OK;
        mg_copy(b->res.title, sizeof(b->res.title), "Installed");
        mg_copy(b->res.message, sizeof(b->res.message),
                "Installed and checked.");
        break;
    case INSTALLER_RESULT_UP_TO_DATE:
        b->res.outcome = RES_CURRENT;
        mg_copy(b->res.title, sizeof(b->res.title), "Already up to date");
        mg_copy(b->res.message, sizeof(b->res.message), "Nothing needed to change.");
        break;
    case INSTALLER_RESULT_RESTART_FINISH:
    case INSTALLER_RESULT_RESTART_INSTALL:
        b->res.outcome = RES_RESTART;
        mg_copy(b->res.title, sizeof(b->res.title), "Restart to finish");
        mg_copy(b->res.message, sizeof(b->res.message),
                "The change is saved and happens while the screen starts again.");
        mg_copy(b->res.action, sizeof(b->res.action),
                "Turn the car off and on, then open Manager to check it.");
        break;
    default:
        fail(b, b->have_st && b->st.title[0] ? b->st.title : "The install did not finish",
             b->have_st && b->st.message[0] ? b->st.message
                                            : "The installer stopped without saying why.",
             b->have_st && b->st.action[0] ? b->st.action
                                           : "Open Recovery and check OpenDH.");
        if (b->have_st) mg_copy(b->res.detail, sizeof(b->res.detail), b->st.detail);
    }
}

be_op be_poll(backend *b, double now, int *changed)
{
    be_op op = b->op;
    if (op == OP_NONE) return OP_NONE;
    if (b->proc.capture) gdh_proc_drain(&b->proc);
    if (op == OP_APPLY && now >= b->next_poll) {
        b->next_poll = now + 0.15;
        poll_status(b, changed);
    }
    if (!gdh_proc_poll(&b->proc)) {
        /* Only reading can be abandoned; a change is never killed half way. */
        if ((op == OP_CATALOG || op == OP_CHECK || op == OP_PREVIEW) && b->started && now - b->started > READ_TIMEOUT_S) {
            abandon_read(b);
            fail(b, "This took too long", "Nothing was changed.", "Try again.");
            return op;
        }
        if (!b->started) b->started = now;
        return OP_NONE;
    }
    if (b->proc.capture) gdh_proc_drain(&b->proc);
    b->op = OP_NONE;
    b->started = 0;
    if (op == OP_APPLY) {
        poll_status(b, changed);
        if (b->have_st && (!b->st.done ||
            (b->st.ok == 1 && (b->proc.signaled || b->proc.exit_code != 0)))) {
            b->have_st = 0;
            b->safe_to_remove = 0;
        }
        finish_apply(b);
    } else if (op == OP_CATALOG || op == OP_CHECK || op == OP_REPORT || op == OP_PREVIEW) {
        finish_read(b, op);
        if (op == OP_CATALOG && b->res.outcome == RES_FAILED && b->core) {
            /* The updated engine started but could not read the unit: ask the
             * base one, which no update touches. */
            gdh_proc_close(&b->proc);
            b->core = 0;
            mg_copy(b->gdh, sizeof(b->gdh), b->base_gdh);
            if (be_catalog(b) == 0) return OP_NONE;
        }
    } else {
        finish_change(b, op);
    }
    gdh_proc_close(&b->proc);
    return op;
}

void be_close(backend *b)
{
    if (b->op == OP_CATALOG || b->op == OP_CHECK || b->op == OP_PREVIEW) abandon_read(b);
    gdh_proc_close(&b->proc);
}

int be_drives(const backend *b, char *first, size_t n)
{
    FILE *f = fopen(b->mounts, "r");
    char line[512], dev[200], dir[300];
    int count = 0;
    if (first && n) first[0] = 0;
    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        /* The factory /media is a link to /rw_data/media: mounts show that. */
        if (sscanf(line, "%199s %299s", dev, dir) != 2 ||
            (strncmp(dir, "/media/", 7) && strncmp(dir, "/rw_data/media/", 15))) continue;
        /* A pulled stick can stay mounted for a while; its device node does not. */
        if (!strncmp(dev, "/dev/", 5) && access(dev, F_OK) != 0) continue;
        if (!count && first) mg_copy(first, n, dir);
        count++;
    }
    fclose(f);
    return count;
}

static void boot_id(char *out, size_t n)
{
    FILE *f = fopen("/proc/sys/kernel/random/boot_id", "r");
    out[0] = 0;
    if (!f) return;
    if (!fgets(out, (int)n, f)) out[0] = 0;
    fclose(f);
    out[strcspn(out, "\n")] = 0;
}

void be_note_write(const backend *b, const char *text)
{
    char dir[INSTALLER_PATH_MAX], tmp[INSTALLER_PATH_MAX + 8], *slash, boot[64];
    FILE *f;
    mg_copy(dir, sizeof(dir), b->note);
    slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = 0;
        (void)mkdir(dir, 0700);
    }
    snprintf(tmp, sizeof(tmp), "%s.tmp", b->note);
    f = fopen(tmp, "w");
    if (!f) return;
    boot_id(boot, sizeof(boot));
    fputs(text, f);
    if (boot[0]) fprintf(f, "boot %s\n", boot);
    fflush(f);
    (void)fsync(fileno(f));       /* the car may be switched off right away */
    fclose(f);
    (void)rename(tmp, b->note);
}

static void mark_write(const char *path, const char *text)
{
    char dir[INSTALLER_PATH_MAX], tmp[INSTALLER_PATH_MAX + 8], *slash;
    FILE *f;
    mg_copy(dir, sizeof(dir), path);
    slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = 0;
        (void)mkdir(dir, 0700);
    }
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "w");
    if (!f) return;
    fputs(text, f);
    fflush(f);
    (void)fsync(fileno(f));
    fclose(f);
    (void)rename(tmp, path);
}

void be_startup_read(const backend *b, st_state *out)
{
    char boot[64];
    boot_id(boot, sizeof(boot));
    st_read(b->startup, b->startup_applied, boot, out);
}

int be_startup_write(const backend *b, st_mode mode) { return st_write(b->startup, mode); }

int be_welcome_seen(const backend *b)
{
    char buf[16];
    size_t got = 0;
    FILE *f = fopen(b->welcome, "r");
    if (!f) return 0;
    got = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    return got > 0;
}

void be_welcome_mark(const backend *b) { mark_write(b->welcome, "welcome 1\n"); }

int be_note_read(const backend *b, char *out, size_t n)
{
    char boot[64], mark[80];
    FILE *f = fopen(b->note, "r");
    size_t got = 0;
    if (f) {
        got = fread(out, 1, n - 1, f);
        fclose(f);
    }
    out[got] = 0;
    boot_id(boot, sizeof(boot));
    snprintf(mark, sizeof(mark), "boot %s\n", boot);
    return boot[0] && strstr(out, mark) != NULL;
}

void be_note_clear(const backend *b) { (void)unlink(b->note); }
