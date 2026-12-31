/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * startup.h - the owner's startup preference. Pure files, no X, no gdh.
 *
 * <dir>/startup          "mode standard" or "mode manual", written here
 * gdh state dir startup-applied  "mode X" + "boot <id>", written by `gdh boot
 *                        --start-hooks` when the car's startup honoured it
 *
 * Manual only holds back hooks of kind "autostart". The Home shortcut and the
 * repair service ("boot" hooks) start in every mode. A missing or unreadable
 * preference is Standard.
 */
#ifndef ODH_MANAGER_STARTUP_H
#define ODH_MANAGER_STARTUP_H

typedef enum { ST_STANDARD = 0, ST_MANUAL = 1 } st_mode;

typedef enum {
    ST_NOT_ENFORCED = 0,    /* this car's startup did not read it */
    ST_IN_EFFECT,           /* the current start used the saved mode */
    ST_NEXT_START           /* saved since the car started */
} st_status;

typedef struct {
    st_mode mode;
    int unreadable;         /* a preference is there but makes no sense */
    st_status status;
} st_state;

void st_read(const char *pref, const char *applied, const char *boot_id, st_state *out);
/* 0 on success; the old preference survives any failure. */
int st_write(const char *pref, st_mode mode);
const char *st_name(st_mode mode);

#endif
