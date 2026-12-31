/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/* odh_app.c - see odh_app.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "odh_app.h"
#include "odh_hardkeys.h"

#define ODH_RUN_DIR "/tmp/opendh"
#define ODH_FOREGROUND_FILE ODH_RUN_DIR "/foreground"

static volatile sig_atomic_t g_odh_signal;
static void odh_on_signal(int s) { g_odh_signal = s; }

int odh_exit_code_for(const char *r)
{
    if (!r) return ODH_EXIT_BACK;
    if (!strcmp(r, ODH_LEAVE_HOME) || !strcmp(r, ODH_LEAVE_BUTTON) || !strcmp(r, ODH_LEAVE_CAMERA) ||
        !strcmp(r, ODH_LEAVE_COVERED) || !strcmp(r, ODH_LEAVE_UNMAPPED))
        return ODH_EXIT_FACTORY;
    if (!strcmp(r, ODH_LEAVE_ERROR)) return ODH_EXIT_ERROR;
    return ODH_EXIT_BACK;
}

static void odh_state(odh_app *a, const char *state)
{
    char tmp[160];
    FILE *f;
    if (!a->state_path[0]) return;
    snprintf(tmp, sizeof(tmp), "%s.tmp", a->state_path);
    f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "id=%s\npid=%d\nstate=%s\nreason=%s\ncode=%d\nlifecycle=%d.%d\n", a->id, (int)getpid(),
            state, a->reason ? a->reason : "", a->code, ODH_LIFECYCLE_VERSION_MAJOR,
            ODH_LIFECYCLE_VERSION_MINOR);
    fclose(f);
    rename(tmp, a->state_path);
}

static void odh_fg_read(char *out, size_t n)
{
    FILE *f = fopen(ODH_FOREGROUND_FILE, "r");
    size_t r;
    out[0] = 0;
    if (!f) return;
    r = fread(out, 1, n - 1, f);
    fclose(f);
    out[r] = 0;
    out[strcspn(out, " \r\n")] = 0;
}

static void odh_fg_write(const char *id)
{
    char tmp[64];
    FILE *f;
    if (!id || !id[0]) { unlink(ODH_FOREGROUND_FILE); return; }
    snprintf(tmp, sizeof(tmp), ODH_FOREGROUND_FILE ".%d", (int)getpid());
    f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "%s\n", id);
    fclose(f);
    chmod(tmp, 0666);
    rename(tmp, ODH_FOREGROUND_FILE);
}

/* A name to give the foreground back to must still be running. An app that left out of order
 * (switches) or was killed would otherwise stay the owner of the knob for everyone who reads
 * this file. Names without an App Kit state file are not ours to judge. */
static int odh_app_alive(const char *id)
{
    char path[160], line[64];
    FILE *f;
    int pid = 0, running = 0;
    if (!id[0]) return 0;
    snprintf(path, sizeof(path), ODH_RUN_DIR "/%s.state", id);
    f = fopen(path, "r");
    if (!f) return 1;
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "pid=", 4)) pid = atoi(line + 4);
        else if (!strcmp(line, "state=running\n")) running = 1;
    }
    fclose(f);
    return running && pid > 1 && (kill((pid_t)pid, 0) == 0 || errno == EPERM);
}

int odh_app_init(odh_app *a, const char *id, unsigned flags, FILE *log)
{
    struct sigaction sa;
    memset(a, 0, sizeof(*a));
    snprintf(a->id, sizeof(a->id), "%s", id);
    a->log = log ? log : stdout;
    a->lock_fd = -1;
    mkdir(ODH_RUN_DIR, 0777);
    snprintf(a->lock_path, sizeof(a->lock_path), ODH_RUN_DIR "/%s.lock", a->id);
    snprintf(a->stop_path, sizeof(a->stop_path), ODH_RUN_DIR "/%s.stop", a->id);
    snprintf(a->state_path, sizeof(a->state_path), ODH_RUN_DIR "/%s.state", a->id);

    if (flags & ODH_APP_SINGLE) {
        a->lock_fd = open(a->lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0666);
        if (a->lock_fd >= 0 && flock(a->lock_fd, LOCK_EX | LOCK_NB) != 0) {
            fprintf(a->log, "[odh] %s already running (%s)\n", a->id, a->lock_path);
            fflush(a->log);
            close(a->lock_fd);
            a->lock_fd = -1;
            a->state_path[0] = 0;      /* the running copy owns the state file */
            return -1;
        }
    }
    if (flags & ODH_APP_PDEATHSIG) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() == 1) g_odh_signal = SIGTERM;   /* parent already gone */
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = odh_on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    unlink(a->stop_path);
    fprintf(a->log, "[odh] %s start pid=%d kit=%s lifecycle=%d.%d\n", a->id, (int)getpid(),
            ODH_KIT_VERSION, ODH_LIFECYCLE_VERSION_MAJOR, ODH_LIFECYCLE_VERSION_MINOR);
    fflush(a->log);
    odh_state(a, "running");
    odh_fg_read(a->prev_fg, sizeof(a->prev_fg));
    if (!strcmp(a->prev_fg, a->id)) a->prev_fg[0] = 0;
    odh_fg_write(a->id);
    return 0;
}

void odh_app_stop_file(odh_app *a, const char *legacy)
{
    snprintf(a->legacy_stop, sizeof(a->legacy_stop), "%s", legacy ? legacy : "");
    if (a->legacy_stop[0]) unlink(a->legacy_stop);
}

void odh_app_leave(odh_app *a, const char *reason, const char *detail)
{
    if (a->reason) return;
    a->reason = reason;
    a->code = odh_exit_code_for(reason);
    fprintf(a->log, "[odh] %s leaving: %s%s%s\n", a->id, reason, detail ? " - " : "", detail ? detail : "");
    fflush(a->log);
}

int odh_app_should_stop(odh_app *a)
{
    if (a->reason) return 1;
    if (g_odh_signal) {
        odh_app_leave(a, ODH_LEAVE_STOP, g_odh_signal == SIGINT ? "SIGINT" : "SIGTERM");
        return 1;
    }
    if (access(a->stop_path, F_OK) == 0) { odh_app_leave(a, ODH_LEAVE_STOP, a->stop_path); return 1; }
    if (a->legacy_stop[0] && access(a->legacy_stop, F_OK) == 0) {
        odh_app_leave(a, ODH_LEAVE_STOP, a->legacy_stop);
        return 1;
    }
    return 0;
}

int odh_app_key(odh_app *a, int cls, int code)
{
    char d[48];
    if (cls != HK_HOME && cls != HK_NAV) return 0;
    snprintf(d, sizeof(d), "%s (code %d)", hk_name(cls), code);
    odh_app_leave(a, cls == HK_HOME ? ODH_LEAVE_HOME : ODH_LEAVE_BUTTON, d);
    return 1;
}

void odh_app_hide(odh_app *a, void (*stop)(void *), void *ctx, Display *dpy, Window w)
{
    if (stop) stop(ctx);                     /* decoder first: EMGD planes outlive unmap */
    if (dpy && w) { XUnmapWindow(dpy, w); XFlush(dpy); }
    fprintf(a->log, "[odh] %s hidden (decoder %s, then unmap)\n", a->id, stop ? "stopped" : "none");
    fflush(a->log);
}

int odh_app_finish(odh_app *a)
{
    if (!a->reason) odh_app_leave(a, ODH_LEAVE_DONE, NULL);
    fprintf(a->log, "[odh] leave reason=%s code=%d\n", a->reason, a->code);
    fflush(a->log);
    odh_state(a, "exited");
    {
        char cur[32];
        odh_fg_read(cur, sizeof(cur));
        if (!strcmp(cur, a->id)) odh_fg_write(odh_app_alive(a->prev_fg) ? a->prev_fg : "");
    }
    unlink(a->stop_path);
    if (a->legacy_stop[0]) unlink(a->legacy_stop);
    if (a->lock_fd >= 0) { close(a->lock_fd); a->lock_fd = -1; }
    return a->code;
}
