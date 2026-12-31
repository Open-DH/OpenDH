/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * backend.h - the only part of the Manager that starts processes. Every change is
 * made by `gdh` with a fixed argv and no shell; the screens never touch installed
 * files. Parsing and safety checks are shared with the installer applet
 * (installer_core.c, gdh_proc.c).
 */
#ifndef ODH_MANAGER_BACKEND_H
#define ODH_MANAGER_BACKEND_H

#include "startup.h"
#include "installer_core.h"
#include "gdh_proc.h"
#include "model.h"

typedef enum {
    OP_NONE = 0,
    OP_CATALOG,      /* read-only */
    OP_CHECK,        /* read-only review of the chosen set */
    OP_APPLY,        /* gdh update --components */
    OP_REMOVE,       /* one app */
    OP_REMOVE_ALL,
    OP_UNDO,
    OP_REPAIR,
    OP_REPORT,
    OP_RESTORE,      /* put changed files back from the same version */
    OP_PREVIEW       /* read-only: what a removal, undo or recovery leaves */
} be_op;

typedef enum { RES_NONE = 0, RES_OK, RES_RESTART, RES_CURRENT, RES_FAILED } be_outcome;

typedef struct {
    be_outcome outcome;
    char title[MG_TEXT], message[MG_LONG], action[MG_TEXT], detail[MG_LONG];
} be_result;

typedef struct {
    char base_gdh[INSTALLER_PATH_MAX];  /* installed with OpenDH; never updated */
    int core;               /* `gdh` is the updatable engine */
    int apply_now;          /* this change updates what is installed */
    char gdh[INSTALLER_PATH_MAX], status[INSTALLER_PATH_MAX], note[INSTALLER_PATH_MAX];
    char startup[INSTALLER_PATH_MAX];   /* startup preference */
    char startup_applied[INSTALLER_PATH_MAX];
    char welcome[INSTALLER_PATH_MAX];   /* first-run marker, separate from `expect` */
    char mounts[INSTALLER_PATH_MAX];
    char env_storage[4096];
    char *envp[16];
    int env_ok;

    be_op op;               /* running operation, OP_NONE when idle */
    gdh_proc proc;
    double started;
    char buf[131072];

    mg_catalog cat;         /* last complete catalog */
    int have_cat;
    char cat_error[MG_TEXT];

    be_result res;

    /* What the change under review keeps or removes, from gdh (check/preview).
     * Its digest goes with the change so a different set is refused. */
    installer_retained retained;

    int percent;            /* OP_APPLY progress */
    int safe_to_remove;
    char phase[40];
    char status_before[INSTALLER_STATUS_MAX];
    char status_read[INSTALLER_STATUS_MAX];
    installer_status st;
    int have_st;
    double next_poll;
} backend;

void be_init(backend *b);
/* 0 started; -1 refused, with b->res filled. */
int be_catalog(backend *b);
int be_check(backend *b, const char *package, const char *components);
int be_apply(backend *b, const char *package, const char *components);
int be_remove(backend *b, const char *id);
int be_remove_all(backend *b);
int be_undo(backend *b);
int be_repair(backend *b);
int be_restore(backend *b, const char *package, const char *components);
int be_report(backend *b, const char *directory);
/* what: "uninstall" (id), "remove-all", "rollback" or "recover". */
int be_preview(backend *b, const char *what, const char *id);
/* Returns the operation that just finished (OP_NONE otherwise). Sets *changed
 * when progress moved. */
be_op be_poll(backend *b, double now, int *changed);
int be_fd(const backend *b);
/* Ends read-only children; a change in progress is left to finish. */
void be_close(backend *b);

/* Mounted removable drives; the first one in `first`. */
int be_drives(const backend *b, char *first, size_t n);
/* The owner's startup preference, see startup.h. */
int be_wheel_active(const backend *b);
int be_icons_disabled(void);
int be_icons_retry(void);
void be_startup_read(const backend *b, st_state *out);
int be_startup_write(const backend *b, st_mode mode);
/* First-run Welcome marker under /home/meego/.gdh-manager/welcome. */
int be_welcome_seen(const backend *b);
void be_welcome_mark(const backend *b);
void be_note_write(const backend *b, const char *text);
/* 1 when the note was written since the unit last started: too early to check. */
int be_note_read(const backend *b, char *out, size_t n);
void be_note_clear(const backend *b);

#endif
