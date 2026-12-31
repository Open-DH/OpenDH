/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * model.h - what OpenDH Manager knows, parsed from `gdh catalog`, and the rules
 * for choosing apps. Pure C: no X11, no processes, host-testable.
 * Contract: installer/CATALOG.md.
 */
#ifndef ODH_MANAGER_MODEL_H
#define ODH_MANAGER_MODEL_H

#include <stddef.h>

#define MG_MAX_APPS 48
#define MG_MAX_PKGS 8
#define MG_MAX_HISTORY 12
#define MG_MAX_PROBLEMS 8
#define MG_PATH 512
#define MG_TEXT 240
#define MG_LONG 640

typedef struct {
    char id[64], status[12];
    char installed[32], available[32];
    char package[MG_PATH];
    char why[MG_TEXT];
    char requires[256], conflicts[256], required_by[256];
    int protected_;      /* a recovery tool: only Remove OpenDH takes it off */
    char name[64], summary[100], description[MG_LONG], notes[MG_LONG];
    char icon[24], category[32];
    int compatible, home;
    long size_kib, installed_kib;
} mg_app;

typedef struct {
    char sha256[65], path[MG_PATH], file[128], id[64], version[32], key[24];
    char status[16], title[100], reason[MG_TEXT];
} mg_package;

typedef struct {
    char time[24], event[24], bundle[64], version[32], apps[160], detail[MG_TEXT];
} mg_event;

typedef struct {
    int valid;
    char gdh[16], software[64], kernel[80];
    int mounted, drive, installed, undo;
    long free_kib;
    char pending[100], staged[16], staged_apps[256], interrupted[16];
    char problems[MG_MAX_PROBLEMS][MG_TEXT];
    int problem_count;
    mg_package pkgs[MG_MAX_PKGS];
    int pkg_count;
    mg_app apps[MG_MAX_APPS];
    int app_count, apps_dropped;
    mg_event events[MG_MAX_HISTORY];
    int event_count;
} mg_catalog;

typedef enum { MG_ALL = 0, MG_INSTALLED, MG_ON_DRIVE, MG_UPDATES } mg_filter;

/*
 * What a component is to the owner (display.category, or an id fallback for
 * bundles built before the field existed):
 *   app     user-facing applications: listed, counted and removable
 *   core    OpenDH itself: Manager, Installer, Home & launcher, Apps dashboard
 *   system  supporting dependencies: never offered as an app
 *   dev     emulator-only development components: System information only
 *   hidden  unqualified components: never shown to the owner
 */
typedef enum {
    MG_CAT_APP = 0, MG_CAT_CORE, MG_CAT_SYSTEM, MG_CAT_DEV, MG_CAT_HIDDEN
} mg_category;

/*
 * Readiness for the consumer install flow. Six rows: this car, OpenDH core,
 * USB drive, signed package, free space, restart/recovery state. PASS is
 * ready, WARN is usable with a plain caveat, REFUSE means no install may be
 * offered until it is fixed.
 */
typedef enum { MG_READY_PASS = 0, MG_READY_WARN, MG_READY_REFUSE } mg_ready_state;

typedef struct {
    mg_ready_state state;
    char label[24], value[120], why[MG_TEXT];
} mg_ready_row;

/* What the owner picked, plus what it needs. */
typedef struct {
    int count;
    int app[MG_MAX_APPS];          /* indexes into catalog apps */
    int added_for[MG_MAX_APPS];    /* -1: picked; else the app that needs it */
    char blocker[MG_TEXT];         /* non-empty: the set cannot be installed */
    char package[MG_PATH];
    long size_kib;
    int restart, home;
} mg_plan;

void mg_copy(char *dst, size_t n, const char *src);
/* 1 only for complete, current-format output. */
int mg_parse_catalog(const char *text, mg_catalog *c);
int mg_find(const mg_catalog *c, const char *id);
int mg_version_cmp(const char *a, const char *b);

int mg_installed(const mg_app *a);
int mg_has_update(const mg_app *a);      /* newer on the drive and usable */
int mg_can_get(const mg_app *a);         /* install or update is possible */
int mg_matches(const mg_app *a, mg_filter f);
int mg_count(const mg_catalog *c, mg_filter f);
mg_category mg_app_category(const mg_app *a);
const char *mg_category_name(mg_category cat);
int mg_is_user_app(const mg_app *a);     /* MG_CAT_APP */
/* User-facing apps only: the primary count, Apps list and removal. */
int mg_count_user_apps(const mg_catalog *c);       /* installed */
int mg_count_user_available(const mg_catalog *c);  /* new on the drive */
int mg_count_user_choices(const mg_catalog *c);    /* can be added or updated */
/* Updates the owner should see (apps and OpenDH core; never dev/hidden). */
int mg_count_owner_updates(const mg_catalog *c);
/* Up to 6 rows; returns how many. `drives` is the mounted USB drive count. */
int mg_readiness(const mg_catalog *c, int drives, int restart_due, mg_ready_row rows[6]);
int mg_readiness_ok(const mg_ready_row *rows, int n);
/* Changed files that a package on the drive can put back: 1 with the package,
 * "id,id" for gdh and the names; 0 with why[] saying what is needed. */
int mg_restore_set(const mg_catalog *c, char *package, size_t pn, char *ids, size_t in,
                   char *names, size_t nn, char *why, size_t wn);
/* Why changes are blocked right now (NULL: they are not). */
const char *mg_change_blocker(const mg_catalog *c);

/* picked[i] != 0 for every app the owner chose. */
void mg_resolve(const mg_catalog *c, const unsigned char *picked, mg_plan *p);
/* 1 when `i` cannot be picked alongside `picked`; why[] says so in plain words. */
int mg_pick_blocked(const mg_catalog *c, const unsigned char *picked, int i, char *why, size_t n);
/* Names of installed apps that need `i`; returns how many. */
int mg_needed_by(const mg_catalog *c, int i, char *out, size_t n);
/* "id,id" for gdh --components. 0 when it does not fit or an id is unsafe. */
int mg_components(const mg_catalog *c, const mg_plan *p, char *out, size_t n);
int mg_safe_id(const char *id);

void mg_size_text(long kib, char *out, size_t n);
/* 1 when gdh recently put the previous version back by itself. */
int mg_rolled_back(const mg_catalog *c);
/* Note of what should be true after a restart, and its check. */
int mg_expect_write(const mg_catalog *c, const mg_plan *p, const char *action,
                    const char *app_id, const char *now, char *out, size_t n);
/* 1 applied, -1 did not take effect, 0 still waiting or nothing to check. */
int mg_expect_check(const mg_catalog *c, const char *note);

#endif
