/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* startup.c - see startup.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "startup.h"

const char *st_name(st_mode mode) { return mode == ST_MANUAL ? "manual" : "standard"; }

/* Whole small file; -1 missing, -2 present but not usable. */
static int slurp(const char *path, char *buf, size_t n)
{
    struct stat sb;
    FILE *f;
    size_t got;
    if (lstat(path, &sb) != 0) return errno == ENOENT ? -1 : -2;
    if (!S_ISREG(sb.st_mode) || sb.st_size >= (off_t)n) return -2;
    f = fopen(path, "r");
    if (!f) return -2;
    got = fread(buf, 1, n - 1, f);
    fclose(f);
    buf[got] = 0;
    return (int)got;
}

static int mode_line(const char *text, st_mode *mode)
{
    if (!strncmp(text, "mode standard\n", 14)) *mode = ST_STANDARD;
    else if (!strncmp(text, "mode manual\n", 12)) *mode = ST_MANUAL;
    else return -1;
    return 0;
}

void st_read(const char *pref, const char *applied, const char *boot_id, st_state *out)
{
    char buf[160], want[96];
    st_mode used;
    int n;
    memset(out, 0, sizeof(*out));
    n = slurp(pref, buf, sizeof(buf));
    if (n != -1 && (n < 0 || mode_line(buf, &out->mode) != 0)) {
        out->mode = ST_STANDARD;
        out->unreadable = 1;
    }
    if (slurp(applied, buf, sizeof(buf)) <= 0 || mode_line(buf, &used) != 0) return;
    snprintf(want, sizeof(want), "\nboot %s\n", boot_id);
    if (!boot_id[0] || !strstr(buf, want)) return;
    out->status = used == out->mode ? ST_IN_EFFECT : ST_NEXT_START;
}

int st_write(const char *pref, st_mode mode)
{
    char tmp[600], dir[600], *slash;
    FILE *f;
    int ok;
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", pref) >= (int)sizeof(tmp)) return -1;
    snprintf(dir, sizeof(dir), "%s", pref);
    slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = 0;
        if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
    }
    (void)unlink(tmp);
    f = fopen(tmp, "wx");
    if (!f) return -1;
    ok = fprintf(f, "mode %s\n", st_name(mode)) > 0 && fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = fclose(f) == 0 && ok;
    if (ok && rename(tmp, pref) == 0) return 0;
    (void)unlink(tmp);
    return -1;
}
