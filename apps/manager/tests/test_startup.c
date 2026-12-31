/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* test_startup.c - the startup preference: defaults, damage, writes, status. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "startup.h"

static int fails, checks;
#define CHECK(x) do { checks++; if (!(x)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) { fputs(text, f); fclose(f); }
}

int main(void)
{
    char dir[] = "/tmp/odh-startup-XXXXXX", pref[256], used[256], sub[256];
    st_state s;
    if (!mkdtemp(dir)) return 1;
    snprintf(pref, sizeof(pref), "%s/startup", dir);
    snprintf(used, sizeof(used), "%s/startup-applied", dir);

    st_read(pref, used, "b1", &s);
    CHECK(s.mode == ST_STANDARD && !s.unreadable && s.status == ST_NOT_ENFORCED);

    CHECK(st_write(pref, ST_MANUAL) == 0);
    st_read(pref, used, "b1", &s);
    CHECK(s.mode == ST_MANUAL && !s.unreadable && s.status == ST_NOT_ENFORCED);

    put(used, "mode manual\nboot b1\n");
    st_read(pref, used, "b1", &s);
    CHECK(s.status == ST_IN_EFFECT);
    st_read(pref, used, "b2", &s);                 /* a marker from an earlier start */
    CHECK(s.status == ST_NOT_ENFORCED);
    put(used, "mode standard\nboot b1\n");
    st_read(pref, used, "b1", &s);
    CHECK(s.status == ST_NEXT_START);
    st_read(pref, used, "", &s);
    CHECK(s.status == ST_NOT_ENFORCED);

    put(pref, "mode sd-card\n");
    st_read(pref, used, "b1", &s);
    CHECK(s.mode == ST_STANDARD && s.unreadable);
    put(pref, "");
    st_read(pref, used, "b1", &s);
    CHECK(s.mode == ST_STANDARD && s.unreadable);
    CHECK(st_write(pref, ST_STANDARD) == 0);
    st_read(pref, used, "b1", &s);
    CHECK(s.mode == ST_STANDARD && !s.unreadable);

    unlink(pref);                                  /* a directory in its place */
    mkdir(pref, 0755);
    st_read(pref, used, "b1", &s);
    CHECK(s.mode == ST_STANDARD && s.unreadable);
    CHECK(st_write(pref, ST_MANUAL) != 0);
    rmdir(pref);

    snprintf(sub, sizeof(sub), "%s/new/startup", dir);
    CHECK(st_write(sub, ST_MANUAL) == 0);
    unlink(sub);
    snprintf(sub, sizeof(sub), "%s/new", dir);
    rmdir(sub);
    unlink(used);
    rmdir(dir);
    printf("test_startup: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
