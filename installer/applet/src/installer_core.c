/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * installer_core.c - pure parsers, fixed-argv and safety helpers for the OpenDH
 * Installer applet. No X11 and no process creation here, so the host test can
 * compile and exercise it directly.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "installer_core.h"

/* ------------------------------------------------------------------ helpers */

static void copy_str(char *dst, size_t n, const char *src)
{
    size_t i = 0;
    if (!n) return;
    if (!src) { dst[0] = 0; return; }
    while (i + 1 < n && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static void copy_range(char *dst, size_t n, const char *start, size_t len)
{
    size_t i = 0;
    if (!n) return;
    if (!start) { dst[0] = 0; return; }
    while (i + 1 < n && i < len && start[i]) { dst[i] = start[i]; i++; }
    dst[i] = 0;
}

static int starts_with(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static int path_under(const char *p, const char *prefix)
{
    size_t n = strlen(prefix);
    return strncmp(p, prefix, n) == 0 && (p[n] == '\0' || p[n] == '/');
}

static const char *trim_left(const char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    return s;
}

static void trim_right(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' ||
                     s[n - 1] == '\n'))
        s[--n] = 0;
}

/* ------------------------------------------------------- paths and commands */

int installer_path_absolute(const char *p)
{
    size_t i, len;
    if (!p || p[0] != '/') return 0;
    len = strlen(p);
    if (len < 1 || len >= INSTALLER_PATH_MAX) return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c < 0x20 || c == 0x7f) return 0;
    }
    return 1;
}

int installer_path_is_media(const char *p)
{
    static const char *const roots[] = {
        "/media", "/mnt", "/run/media", "/var/media", "/var/run/media",
        "/rw_data/media", "/rw_data/mnt", "/rw_data/run/media", NULL
    };
    int i;
    if (!p) return 0;
    for (i = 0; roots[i]; i++)
        if (path_under(p, roots[i])) return 1;
    return 0;
}

int installer_path_safe(const char *p)
{
    const char *s;
    if (!installer_path_absolute(p)) return 0;
    /* Reject "." and ".." path segments outright. */
    s = p;
    while (*s) {
        const char *start;
        size_t len;
        while (*s == '/') s++;
        if (!*s) break;
        start = s;
        while (*s && *s != '/') s++;
        len = (size_t)(s - start);
        if ((len == 1 && start[0] == '.') || (len == 2 && start[0] == '.' && start[1] == '.'))
            return 0;
    }
    return 1;
}

int installer_gdh_path_valid(const char *p)
{
    return installer_path_safe(p) && !installer_path_is_media(p);
}

int installer_status_path_valid(const char *p)
{
    return installer_path_safe(p) && !installer_path_is_media(p);
}

void installer_default_gdh_path(const char *env_override, char *out, size_t n)
{
    if (!out || !n) return;
    if (env_override && env_override[0]) copy_str(out, n, env_override);
    else copy_str(out, n, INSTALLER_GDH_DEFAULT);
}

void installer_default_status_path(const char *env_override, char *out, size_t n)
{
    if (!out || !n) return;
    if (env_override && env_override[0]) copy_str(out, n, env_override);
    else copy_str(out, n, INSTALLER_STATUS_DEFAULT);
}

int installer_argv_scan(const char *gdh, const char **argv, int max)
{
    if (!installer_gdh_path_valid(gdh) || !argv || max < 3) return -1;
    argv[0] = gdh;
    argv[1] = "scan-media";
    argv[2] = NULL;
    return 2;
}

/* --keep-selection: this applet updates and repairs what the owner already has and
 * puts the Manager back. Choosing new apps is the Manager's job. */
int installer_argv_check(const char *gdh, const char *bundle, const char **argv, int max)
{
    if (!installer_gdh_path_valid(gdh) || !installer_path_safe(bundle) || !argv || max < 5)
        return -1;
    argv[0] = gdh;
    argv[1] = "check";
    argv[2] = bundle;
    argv[3] = "--keep-selection";
    argv[4] = NULL;
    return 4;
}

static int legacy_engine;

void installer_set_legacy(int on) { legacy_engine = on; }

/* <tree>/bin/gdh reports its version in <tree>/gdh/__init__.py. */
int installer_engine_legacy(const char *gdh)
{
    char path[INSTALLER_PATH_MAX + 32], text[512], *at;
    size_t len = gdh ? strlen(gdh) : 0, got;
    int major = 0, minor = 0, patch = 0;
    FILE *f;
    if (len < 8 || strcmp(gdh + len - 8, "/bin/gdh")) return 0;
    snprintf(path, sizeof(path), "%.*s/gdh/__init__.py", (int)(len - 8), gdh);
    f = fopen(path, "r");
    if (!f) return 0;
    got = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[got] = 0;
    at = strstr(text, "VERSION = \"");
    if (!at || sscanf(at + 11, "%d.%d.%d", &major, &minor, &patch) != 3) return 0;
    return major == 0 && (minor < 3 || (minor == 3 && patch < 7));
}

/* One honest note in place of the list an old engine cannot give. It claims
 * nothing stays: the same note sits under "uninstall everything". */
void installer_legacy_retained(installer_retained *out)
{
    memset(out, 0, sizeof(*out));
    out->count = 1;
    copy_str(out->row[0].action, sizeof(out->row[0].action), "note");
    copy_str(out->row[0].why, sizeof(out->row[0].why),
             "This older OpenDH base cannot list what stays or goes.");
    memset(out->installed, '0', 64);
}

static int valid_digest(const char *s)
{
    return s && strlen(s) == 64 && strspn(s, "0123456789abcdef") == 64;
}

int installer_argv_update(const char *gdh, const char *bundle, const char *sha,
                          const char *selection, const char **argv, int max)
{
    if (!installer_gdh_path_valid(gdh) || !installer_path_safe(bundle) || !valid_digest(sha) ||
        !valid_digest(selection) || !argv || max < 11)
        return -1;
    argv[0] = gdh;
    argv[1] = "update";
    argv[2] = "--bundle";
    argv[3] = bundle;
    argv[4] = "--yes";
    argv[5] = "--keep-selection";
    argv[6] = "--expected-sha256";
    argv[7] = sha;
    argv[8] = "--expected-selection";
    argv[9] = selection;
    argv[10] = NULL;
    return 10;
}

/* --at-restart: without it, `gdh rollback`/`gdh uninstall` refuse outright
 * ("factory UI overlay is mounted; reboot into maintenance mode first")
 * whenever any OpenDH component's overlay is mounted -- which is the normal
 * running state of the car from the first reboot after any install onward.
 * With it, gdh stages the operation for the next start instead of refusing
 * (STAGED_LINES below already parses that outcome), and still runs it
 * immediately when nothing is mounted, so it is always safe to pass. */
int installer_argv_rollback(const char *gdh, const char *installed, const char **argv, int max)
{
    if (!installer_gdh_path_valid(gdh) || !valid_digest(installed) || !argv || max < 7) return -1;
    argv[0] = gdh;
    argv[1] = "rollback";
    argv[2] = "--yes";
    argv[3] = "--at-restart";
    if (legacy_engine) { argv[4] = NULL; return 4; }
    argv[4] = "--expected-installed";
    argv[5] = installed;
    argv[6] = NULL;
    return 6;
}

int installer_argv_uninstall(const char *gdh, const char *installed, const char **argv, int max)
{
    if (!installer_gdh_path_valid(gdh) || !valid_digest(installed) || !argv || max < 8) return -1;
    argv[0] = gdh;
    argv[1] = "uninstall";
    argv[2] = "--all";
    argv[3] = "--yes";
    argv[4] = "--at-restart";
    if (legacy_engine) { argv[5] = NULL; return 5; }
    argv[5] = "--expected-installed";
    argv[6] = installed;
    argv[7] = NULL;
    return 7;
}

int installer_argv_preview(const char *gdh, const char *what, const char **argv, int max)
{
    int n = 2;
    if (!installer_gdh_path_valid(gdh) || !what || !argv || max < 5) return -1;
    argv[0] = gdh;
    argv[1] = "preview";
    if (!strcmp(what, "remove")) {
        argv[n++] = "uninstall";
        argv[n++] = "--all";
    } else if (!strcmp(what, "rollback") || !strcmp(what, "recover")) {
        argv[n++] = what;
    } else {
        return -1;
    }
    argv[n] = NULL;
    return n;
}

/* --at-restart (same reasoning as rollback/uninstall above):
 * without it, `gdh recover` refuses outright whenever an overlay is mounted --
 * the normal running state of the car -- even when there is nothing to repair
 * at all, since main()'s own mutating-command dispatch gates `recover`
 * unconditionally. With it, and only when something is actually interrupted,
 * gdh stages the repair for the next start instead of refusing; the next
 * `gdh boot` always finishes or undoes an interrupted transaction regardless
 * of staging, so the staged request is consumed there, not run separately.
 * Still runs immediately when nothing is mounted, so it is always safe to
 * pass. */
int installer_argv_recover(const char *gdh, const char **argv, int max)
{
    if (!installer_gdh_path_valid(gdh) || !argv || max < 4) return -1;
    argv[0] = gdh;
    argv[1] = "recover";
    argv[2] = "--at-restart";
    argv[3] = NULL;
    return 3;
}

/* A minimal, deliberate environment for the installer child. `gdh` reads
 * GDH_TRUSTED_KEYS, GDH_FAULT and GDH_DEBUG from the environment, and Python
 * reads PYTHONPATH; none of those are inherited by the applet's child. */
int installer_envp_build(char **out, int max_out, char *storage, size_t storage_n)
{
    static const char *const names[] = {
        "PATH", "HOME", "LD_LIBRARY_PATH", "LANG", "LC_ALL", "TZ", "USER", "LOGNAME", NULL
    };
    static const char *const fallbacks[] = {
        "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin:/app/bin", "/home/meego",
        NULL, NULL, NULL, NULL, NULL, NULL
    };
    size_t used = 0;
    int count = 0, i;
    if (!out || max_out < 1 || !storage || storage_n < 2) return -1;
    for (i = 0; names[i]; i++) {
        const char *v = getenv(names[i]);
        size_t nl, vl, need;
        char *slot;
        if ((!v || !v[0]) && fallbacks[i]) v = fallbacks[i];
        if (!v || !v[0]) continue;
        if (count + 2 > max_out) return -1;
        nl = strlen(names[i]);
        vl = strlen(v);
        need = nl + 1 + vl + 1;
        if (used + need > storage_n) return -1;
        slot = storage + used;
        memcpy(slot, names[i], nl);
        slot[nl] = '=';
        memcpy(slot + nl + 1, v, vl);
        slot[nl + 1 + vl] = 0;
        out[count++] = slot;
        used += need;
    }
    out[count] = NULL;
    return count;
}

/* ------------------------------------------------------------ scan-media ---- */

int installer_parse_scan(const char *text, installer_candidate *out, int max, int *total)
{
    int stored = 0, seen = 0, limit;
    const char *p;
    if (total) *total = 0;
    if (!text || !out || max <= 0) return 0;
    limit = max;
    if (limit > INSTALLER_MAX_CANDIDATES) limit = INSTALLER_MAX_CANDIDATES;
    p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[INSTALLER_PATH_MAX + 96];
        char *tab;
        if (len < sizeof(line)) {
            memcpy(line, p, len);
            line[len] = 0;
            while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n'))
                line[--len] = 0;
            tab = strrchr(line, '\t');
            if (tab) {
                char *end = NULL;
                long long sz;
                *tab = 0;
                tab++;
                if (*tab && installer_path_safe(line)) {
                    int duplicate = 0, i;
                    for (i = 0; i < stored; i++)
                        if (!strcmp(out[i].path, line)) duplicate = 1;
                    if (!duplicate) {
                        errno = 0;
                        sz = strtoll(tab, &end, 10);
                        if (end && *end == 0 && errno == 0 && sz >= 0) {
                            if (seen < limit) {
                                copy_str(out[stored].path, sizeof(out[stored].path), line);
                                out[stored].size = sz;
                                stored++;
                            }
                            seen++;
                        }
                    }
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (total) *total = seen;
    return stored;
}

/* ---------------------------------------------------------------- check ----- */

static int parse_bundle_line(const char *s, installer_bundle_info *b)
{
    const char *p = s + 7; /* after "bundle " */
    const char *sp1 = strchr(p, ' ');
    const char *sp2, *lp, *rp, *k;
    if (!sp1 || sp1 == p) return 0;
    sp2 = strchr(sp1 + 1, ' ');
    if (!sp2 || sp2 == sp1 + 1) return 0;
    lp = strchr(sp2 + 1, '(');
    if (!lp) return 0;
    rp = strchr(lp + 1, ')');
    if (!rp || rp == lp + 1) return 0;
    k = strstr(rp + 1, "signed by key ");
    if (!k) return 0;
    k += strlen("signed by key ");
    if (!*k) return 0;
    copy_range(b->id, sizeof(b->id), p, (size_t)(sp1 - p));
    copy_range(b->version, sizeof(b->version), sp1 + 1, (size_t)(sp2 - (sp1 + 1)));
    copy_range(b->created, sizeof(b->created), lp + 1, (size_t)(rp - (lp + 1)));
    {
        size_t kl = 0;
        while (k[kl] && k[kl] != ' ' && k[kl] != '\t' && k[kl] != '\r' && k[kl] != '\n') kl++;
        copy_range(b->key_id, sizeof(b->key_id), k, kl);
    }
    return b->id[0] && b->version[0] && b->key_id[0];
}

static int is_verdict(const char *s)
{
    static const char *const names[] = { "READY", "REVIEW", "UNKNOWN", "ADAPT", NULL };
    int i;
    for (i = 0; names[i]; i++) {
        size_t n = strlen(names[i]);
        if (!strncmp(s, names[i], n) && (s[n] == 0 || s[n] == ' ' || s[n] == '\t')) return 1;
    }
    return 0;
}

static int is_plan_line(const char *s)
{
    return starts_with(s, "install component ") || starts_with(s, "upgrade component ") ||
           starts_with(s, "downgrade component ") || starts_with(s, "nothing to do:") ||
           starts_with(s, "backups:") || starts_with(s, "space near ") ||
           starts_with(s, "write ") || starts_with(s, "enable hook ") ||
           starts_with(s, "remove ");
}

static void add_plan(installer_check *out, const char *s)
{
    if (out->plan_count < INSTALLER_PLAN_MAX)
        copy_str(out->plan[out->plan_count++], INSTALLER_LINE_MAX, s);
    out->plan_total++;
}

void installer_parse_check(const char *text, int exit_code, int signaled, installer_check *out)
{
    const char *p;
    int ok_seen = 0, hashes = 0, selections = 0;
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->exit_code = exit_code;
    if (!text) text = "";
    p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char raw[1024];
        char line[1024];
        int indented;
        if (len >= sizeof(raw)) len = sizeof(raw) - 1;
        memcpy(raw, p, len);
        raw[len] = 0;
        while (len > 0 && (raw[len - 1] == '\r' || raw[len - 1] == '\n')) raw[--len] = 0;
        copy_str(line, sizeof(line), raw);
        trim_right(line);
        indented = (line[0] == ' ' || line[0] == '\t');
        {
            const char *t = trim_left(line);
            copy_str(line, sizeof(line), t);
        }
        if (!line[0]) {
            /* skip blank */
        } else if (starts_with(line, "bundle ") && !out->have_bundle) {
            if (parse_bundle_line(line, &out->bundle)) out->have_bundle = 1;
        } else if (starts_with(line, "selection-sha256 ")) {
            ++selections;
            if (valid_digest(line + 17)) memcpy(out->selection_sha256, line + 17, 65);
        } else if (starts_with(line, "archive-sha256 ")) {
            ++hashes;
            if (valid_digest(line + 15)) memcpy(out->archive_sha256, line + 15, 65);
        } else if (starts_with(line, "gate: ")) {
            if (!out->gate_line[0]) copy_str(out->gate_line, sizeof(out->gate_line), line);
        } else if (starts_with(line, "gdh: ")) {
            if (!out->error[0]) copy_str(out->error, sizeof(out->error), line);
        } else if (starts_with(line, "check OK")) {
            ok_seen = 1;
        } else if (indented && starts_with(line, "- ")) {
            if (out->reason_count < INSTALLER_REASON_MAX)
                copy_str(out->reasons[out->reason_count++], INSTALLER_LINE_MAX, line);
            else
                out->reasons_more++;
        } else if (indented && is_verdict(line)) {
            if (out->verdict_count < INSTALLER_VERDICT_MAX)
                copy_str(out->verdicts[out->verdict_count++], INSTALLER_LINE_MAX, line);
        } else if (is_plan_line(line)) {
            add_plan(out, line);
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (signaled) {
        if (!out->error[0]) snprintf(out->error, sizeof(out->error),
                                     "The installer stopped (signal %d).", signaled);
    } else if (exit_code != 0) {
        if (!out->error[0] && out->reason_count == 0)
            snprintf(out->error, sizeof(out->error), "Compatibility check failed (exit %d).", exit_code);
    } else if (!out->have_bundle) {
        if (!out->error[0]) copy_str(out->error, sizeof(out->error),
                                     "Unexpected output from the installer.");
    }
    out->ok = ok_seen && exit_code == 0 && !signaled && out->have_bundle;
    installer_parse_retained(text, &out->retained);
    if (out->ok && legacy_engine) installer_legacy_retained(&out->retained);
    if (out->ok && (hashes != 1 || !valid_digest(out->archive_sha256) ||
                    selections != 1 || !valid_digest(out->selection_sha256))) {
        out->ok = 0;
        copy_str(out->error, sizeof(out->error), "Package identity unavailable. Check the drive and installer.");
    }
    if (out->ok && (!out->retained.count || out->retained.dropped || !out->retained.installed[0])) {
        out->ok = 0;
        copy_str(out->error, sizeof(out->error),
                 "What stays on the car could not be listed. Check the installer version.");
    }
    if (!out->ok && exit_code == 0 && !signaled && out->have_bundle && out->gate_line[0] &&
        !out->error[0] && out->reason_count == 0)
        copy_str(out->error, sizeof(out->error), "The installer did not confirm the check.");
}

/* ------------------------------------------------------------ lifecycle ---- */

/* These lines are exactly what gdh/cli.py's cmd_rollback/cmd_uninstall print
 * via out() on success; matching them verbatim (rather than any "ok"-looking
 * heuristic) keeps a message gdh never actually sent from ever being shown as
 * a success. */
static const char *const DONE_LINES[] = {
    "rolled back to the previous slot",
    "uninstalled; tracked files were verified against their pre-install records",
    "nothing is installed; nothing to do",
    NULL
};
static const char *const STAGED_LINES[] = {
    "the previous version will be restored at the next start; restart the unit",
    "will be removed at the next start; restart the unit",
    NULL
};

void installer_parse_lifecycle(const char *text, int exit_code, int signaled,
                                installer_lifecycle *out)
{
    const char *p;
    char refusal[INSTALLER_TEXT_MAX];
    int have_refusal = 0;
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->exit_code = exit_code;
    if (!text) text = "";
    refusal[0] = 0;
    p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char raw[1024];
        char line[1024];
        const char *t;
        int i;
        if (len >= sizeof(raw)) len = sizeof(raw) - 1;
        memcpy(raw, p, len);
        raw[len] = 0;
        while (len > 0 && (raw[len - 1] == '\r' || raw[len - 1] == '\n')) raw[--len] = 0;
        t = trim_left(raw);
        copy_str(line, sizeof(line), t);
        trim_right(line);
        if (line[0]) {
            if (starts_with(line, "gdh: ") && !have_refusal) {
                copy_str(refusal, sizeof(refusal), line + 5);
                have_refusal = 1;
            }
            for (i = 0; DONE_LINES[i] && out->kind == INSTALLER_LIFECYCLE_NONE; i++) {
                if (!strcmp(line, DONE_LINES[i])) {
                    out->kind = INSTALLER_LIFECYCLE_DONE;
                    copy_str(out->message, sizeof(out->message), line);
                }
            }
            for (i = 0; STAGED_LINES[i] && out->kind == INSTALLER_LIFECYCLE_NONE; i++) {
                if (!strcmp(line, STAGED_LINES[i])) {
                    out->kind = INSTALLER_LIFECYCLE_STAGED;
                    copy_str(out->message, sizeof(out->message), line);
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (out->kind != INSTALLER_LIFECYCLE_NONE) {
        /* A recognized line only counts when gdh actually reported success. */
        if (exit_code != 0 || signaled) {
            out->kind = INSTALLER_LIFECYCLE_NONE;
            out->message[0] = 0;
        }
    }
    if (out->kind != INSTALLER_LIFECYCLE_NONE) return;
    if (signaled) {
        snprintf(out->message, sizeof(out->message), "The installer stopped (signal %d).", signaled);
        out->kind = INSTALLER_LIFECYCLE_FAILED;
        return;
    }
    if (exit_code == 0) {
        copy_str(out->message, sizeof(out->message), "Unexpected output from the installer.");
        out->kind = INSTALLER_LIFECYCLE_FAILED;
        return;
    }
    if (have_refusal) copy_str(out->message, sizeof(out->message), refusal);
    else snprintf(out->message, sizeof(out->message), "The installer refused (exit %d).", exit_code);
    out->kind = (exit_code == 2) ? INSTALLER_LIFECYCLE_REFUSED : INSTALLER_LIFECYCLE_FAILED;
}

/* `gdh recover`'s own lines (gdh/cli.py cmd_recover): unlike Refused messages,
 * the exit-3 "abandoned" line has no "gdh: " prefix - cmd_recover returns the
 * code directly instead of raising, so main()'s exception handler never adds
 * one. Matched verbatim for the same reason installer_parse_lifecycle's
 * DONE_LINES/STAGED_LINES are: a message gdh never actually sent must never
 * be shown as a result. */
void installer_parse_recover(const char *text, int exit_code, int signaled,
                             installer_lifecycle *out)
{
    const char *p;
    int seen_nothing = 0, seen_recovered = 0, seen_abandoned = 0, seen_staged = 0;
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->exit_code = exit_code;
    if (!text) text = "";
    p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char raw[1024];
        char line[1024];
        const char *t;
        if (len >= sizeof(raw)) len = sizeof(raw) - 1;
        memcpy(raw, p, len);
        raw[len] = 0;
        while (len > 0 && (raw[len - 1] == '\r' || raw[len - 1] == '\n')) raw[--len] = 0;
        t = trim_left(raw);
        copy_str(line, sizeof(line), t);
        trim_right(line);
        if (!strcmp(line, "nothing to recover")) seen_nothing = 1;
        else if (!strcmp(line, "recovered from an interrupted transaction (state is consistent)"))
            seen_recovered = 1;
        else if (!strcmp(line, "recovery abandoned after verification failure; "
                               "manual restoration required"))
            seen_abandoned = 1;
        else if (!strcmp(line, "the interrupted transaction will be finished or undone at the next "
                               "start; restart the unit"))
            seen_staged = 1;
        if (!nl) break;
        p = nl + 1;
    }
    if (signaled) {
        snprintf(out->message, sizeof(out->message), "The installer stopped (signal %d).", signaled);
        out->kind = INSTALLER_LIFECYCLE_FAILED;
        return;
    }
    if (exit_code == 0 && seen_staged) {
        copy_str(out->message, sizeof(out->message),
                "Restart the unit to finish. An interrupted operation will be repaired "
                "automatically at the next start.");
        out->kind = INSTALLER_LIFECYCLE_STAGED;
        return;
    }
    if (exit_code == 0 && seen_nothing) {
        copy_str(out->message, sizeof(out->message),
                "Nothing needed repair. The installer's own state is consistent.");
        out->kind = INSTALLER_LIFECYCLE_DONE;
        return;
    }
    if (exit_code == 5 && seen_recovered) {
        copy_str(out->message, sizeof(out->message),
                "An interrupted operation was finished safely. Nothing was left half-done.");
        out->kind = INSTALLER_LIFECYCLE_DONE;
        return;
    }
    if (exit_code == 3 && seen_abandoned) {
        copy_str(out->message, sizeof(out->message),
                "Repair could not finish safely; manual recovery is needed. Contact support and "
                "keep this unit's diagnostic report (`gdh report`).");
        out->kind = INSTALLER_LIFECYCLE_FAILED;
        return;
    }
    snprintf(out->message, sizeof(out->message), "The installer did not report a repair result (exit %d).",
             exit_code);
    out->kind = INSTALLER_LIFECYCLE_FAILED;
}

/* ---------------------------------------------------------------- JSON ------ */

typedef enum { JSON_STR, JSON_BOOL, JSON_NUM, JSON_NULL, JSON_COMPLEX } json_kind;
typedef void (*json_cb)(void *ctx, const char *key, const char *val, json_kind kind);

static const char *jskip(const char *p)
{
    while (*p && (unsigned char)*p <= 0x20) p++;
    return p;
}

static int jhex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Parse a JSON string. out may be NULL to validate/skip. */
static int jparse_string(const char **pp, char *out, size_t n)
{
    const char *p = *pp;
    size_t o = 0;
    if (*p != '"') return 0;
    p++;
    while (*p && *p != '"') {
        char c;
        if (*p == '\\') {
            p++;
            switch (*p) {
            case '"': c = '"'; p++; break;
            case '\\': c = '\\'; p++; break;
            case '/': c = '/'; p++; break;
            case 'b': c = '\b'; p++; break;
            case 'f': c = '\f'; p++; break;
            case 'n': c = '\n'; p++; break;
            case 'r': c = '\r'; p++; break;
            case 't': c = '\t'; p++; break;
            case 'u': {
                int i, v = 0;
                p++;
                for (i = 0; i < 4; i++) {
                    int h = jhex(*p);
                    if (h < 0) return 0;
                    v = (v << 4) | h;
                    p++;
                }
                c = (v > 0 && v <= 0x7f) ? (char)v : '?';
                break;
            }
            default: return 0;
            }
        } else {
            c = *p++;
        }
        if (out && o + 1 < n) out[o++] = c;
    }
    if (*p != '"') return 0;
    p++;
    if (out && n) out[o] = 0;
    *pp = p;
    return 1;
}

static int jskip_complex(const char **pp)
{
    const char *p = *pp;
    char open = *p;
    char close = open == '{' ? '}' : ']';
    int depth = 0;
    while (*p) {
        if (*p == '"') {
            if (!jparse_string(&p, NULL, 0)) return 0;
            continue;
        }
        if (*p == '{' || *p == '[') depth++;
        else if (*p == '}' || *p == ']') {
            if (*p != close && depth == 1) return 0;
            depth--;
            if (depth == 0) { p++; *pp = p; return 1; }
        }
        p++;
    }
    return 0;
}

static int jparse_value(const char **pp, char *str, size_t strn, char *raw, size_t rawn,
                        json_kind *kind)
{
    const char *p = jskip(*pp);
    if (*p == '"') {
        if (!jparse_string(&p, str, strn)) return 0;
        *kind = JSON_STR;
        raw[0] = 0;
        *pp = p;
        return 1;
    }
    if (*p == '{' || *p == '[') {
        if (!jskip_complex(&p)) return 0;
        *kind = JSON_COMPLEX;
        str[0] = 0;
        raw[0] = 0;
        *pp = p;
        return 1;
    }
    {
        size_t r = 0;
        while (*p && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p)) {
            if (r + 1 < rawn) raw[r++] = *p;
            p++;
        }
        raw[r] = 0;
        if (!r) return 0;
        if (!strcmp(raw, "true") || !strcmp(raw, "false")) *kind = JSON_BOOL;
        else if (!strcmp(raw, "null")) *kind = JSON_NULL;
        else *kind = JSON_NUM;
        str[0] = 0;
        *pp = p;
        return 1;
    }
}

static int jscan(const char *json, json_cb cb, void *ctx)
{
    const char *p;
    if (!json) return 0;
    p = jskip(json);
    if (*p != '{') return 0;
    p++;
    for (;;) {
        char key[64];
        char str[INSTALLER_TEXT_MAX];
        char raw[64];
        json_kind kind = JSON_NULL;
        p = jskip(p);
        if (*p == '}') { p++; break; }
        if (!jparse_string(&p, key, sizeof(key))) return 0;
        p = jskip(p);
        if (*p != ':') return 0;
        p++;
        if (!jparse_value(&p, str, sizeof(str), raw, sizeof(raw), &kind)) return 0;
        if (cb) cb(ctx, key, kind == JSON_STR ? str : raw, kind);
        p = jskip(p);
        if (*p == ',') { p++; continue; }
        if (*p == '}') { p++; break; }
        return 0;
    }
    p = jskip(p);
    return *p == 0;
}

struct status_ctx { installer_status *st; };

static void status_cb(void *ctx, const char *key, const char *val, json_kind kind)
{
    installer_status *st = (installer_status *)ctx;
    if (kind == JSON_STR) {
        if (!strcmp(key, "phase")) copy_str(st->phase, sizeof(st->phase), val);
        else if (!strcmp(key, "title")) copy_str(st->title, sizeof(st->title), val);
        else if (!strcmp(key, "message")) copy_str(st->message, sizeof(st->message), val);
        else if (!strcmp(key, "action")) copy_str(st->action, sizeof(st->action), val);
        else if (!strcmp(key, "reason")) copy_str(st->reason, sizeof(st->reason), val);
        else if (!strcmp(key, "detail")) copy_str(st->detail, sizeof(st->detail), val);
        else if (!strcmp(key, "bundle")) copy_str(st->bundle, sizeof(st->bundle), val);
        else if (!strcmp(key, "version")) copy_str(st->version, sizeof(st->version), val);
    } else if (kind == JSON_BOOL) {
        int b = !strcmp(val, "true");
        if (!strcmp(key, "done")) st->done = b;
        else if (!strcmp(key, "ok")) st->ok = b;
        else if (!strcmp(key, "safe_to_remove")) st->safe_to_remove = b;
        else if (!strcmp(key, "pending")) { st->pending = b; st->have_pending = 1; }
    } else if (kind == JSON_NULL) {
        if (!strcmp(key, "ok")) st->ok = -1;
        else if (!strcmp(key, "pending")) { st->pending = 0; st->have_pending = 1; }
    } else if (kind == JSON_NUM) {
        if (!strcmp(key, "writer_pid")) {
            char *end = NULL;
            long value = strtol(val, &end, 10);
            if (end && !*end && value > 1 && value <= 4194304) st->writer_pid = (int)value;
        } else if (!strcmp(key, "percent")) {
            char *end = NULL;
            long v;
            errno = 0;
            v = strtol(val, &end, 10);
            if (end && *end == 0 && errno == 0) {
                if (v < 0) v = 0;
                if (v > 100) v = 100;
                st->percent = (int)v;
            }
        }
    }
}

int installer_parse_status(const char *json, installer_status *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    out->ok = -1;
    if (!jscan(json, status_cb, out)) return 0;
    out->valid = 1;
    return 1;
}

int installer_read_status_file(const char *path, char *out, size_t n, int *exists)
{
    int fd;
    struct stat st;
    size_t total = 0;
    if (exists) *exists = 0;
    if (!path || !out || n < 2) return -1;
    out[0] = 0;
    fd = open(path, O_RDONLY);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    if (exists) *exists = 1;
    if (fstat(fd, &st) != 0) { close(fd); return -1; }
    if (st.st_size < 0 || (unsigned long long)st.st_size >= (unsigned long long)n) {
        close(fd);
        return -1;
    }
    while (total + 1 < n) {
        ssize_t got = read(fd, out + total, n - 1 - total);
        if (got < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (got == 0) break;
        total += (size_t)got;
    }
    close(fd);
    out[total] = 0;
    return 1;
}

struct get_ctx {
    const char *key;
    int found;
    char *str;
    size_t strn;
    int value;
    int kind;
};

static void get_cb(void *ctx, const char *key, const char *val, json_kind kind)
{
    struct get_ctx *g = (struct get_ctx *)ctx;
    if (g->found || strcmp(key, g->key) != 0) return;
    if (kind == JSON_STR) {
        copy_str(g->str, g->strn, val);
        g->found = 1;
        g->kind = JSON_STR;
    } else if (kind == JSON_BOOL) {
        g->value = !strcmp(val, "true");
        g->found = 1;
        g->kind = JSON_BOOL;
    } else if (kind == JSON_NUM) {
        char *end = NULL;
        long v;
        errno = 0;
        v = strtol(val, &end, 10);
        if (end && *end == 0 && errno == 0) {
            g->value = (int)v;
            g->found = 1;
            g->kind = JSON_NUM;
        }
    }
}

int installer_json_get_string(const char *json, const char *key, char *out, size_t n)
{
    struct get_ctx g;
    if (!out || !n) return 0;
    out[0] = 0;
    memset(&g, 0, sizeof(g));
    g.key = key;
    g.str = out;
    g.strn = n;
    if (!jscan(json, get_cb, &g)) return 0;
    return g.found && g.kind == JSON_STR;
}

int installer_json_get_int(const char *json, const char *key, int *out)
{
    struct get_ctx g;
    if (!out) return 0;
    memset(&g, 0, sizeof(g));
    g.key = key;
    if (!jscan(json, get_cb, &g)) return 0;
    if (!g.found || g.kind != JSON_NUM) return 0;
    *out = g.value;
    return 1;
}

int installer_json_get_bool(const char *json, const char *key, int *out)
{
    struct get_ctx g;
    if (!out) return 0;
    memset(&g, 0, sizeof(g));
    g.key = key;
    if (!jscan(json, get_cb, &g)) return 0;
    if (!g.found || g.kind != JSON_BOOL) return 0;
    *out = g.value;
    return 1;
}

/* ------------------------------------------------------------ result map ---- */

installer_result_kind installer_status_result(const installer_status *st)
{
    if (!st || !st->valid || !st->done) return INSTALLER_RESULT_NONE;
    if (st->ok != 1) return INSTALLER_RESULT_FAILED;
    if (!strcmp(st->phase, "restart-to-install")) return INSTALLER_RESULT_RESTART_INSTALL;
    if (!strcmp(st->phase, "restart-needed")) return INSTALLER_RESULT_RESTART_FINISH;
    if (!strcmp(st->phase, "installed"))
        return st->pending ? INSTALLER_RESULT_RESTART_FINISH : INSTALLER_RESULT_INSTALLED;
    if (!strcmp(st->phase, "up-to-date")) return INSTALLER_RESULT_UP_TO_DATE;
    if (!strcmp(st->phase, "failed") || (st->done && st->ok == 0)) return INSTALLER_RESULT_FAILED;
    return INSTALLER_RESULT_NONE;
}

int installer_phase_in_progress(const char *phase)
{
    if (!phase || !phase[0]) return 1;
    if (!strcmp(phase, "starting") || !strcmp(phase, "finding") ||
        !strcmp(phase, "copying") || !strcmp(phase, "verifying") ||
        !strcmp(phase, "checking") || !strcmp(phase, "installing") ||
        !strcmp(phase, "checking-health"))
        return 1;
    return 0;
}

const char *installer_phase_label(const char *phase)
{
    if (!phase) return "Working...";
    if (!strcmp(phase, "starting")) return "Starting the update...";
    if (!strcmp(phase, "finding")) return "Looking for the update on the drive...";
    if (!strcmp(phase, "copying")) return "Copying the update from the drive";
    if (!strcmp(phase, "verifying")) return "Checking the update signature";
    if (!strcmp(phase, "checking")) return "Checking this unit";
    if (!strcmp(phase, "installing")) return "Installing the update";
    if (!strcmp(phase, "checking-health")) return "Finishing the installation";
    if (!strcmp(phase, "installed")) return "Update installed";
    if (!strcmp(phase, "up-to-date")) return "Already up to date";
    if (!strcmp(phase, "restart-needed")) return "Update installed: restart to finish";
    if (!strcmp(phase, "restart-to-install")) return "Restart the unit to install";
    if (!strcmp(phase, "failed")) return "The update did not complete";
    return "Working...";
}

const char *installer_phase_detail(const char *phase)
{
    if (!phase) return "Please wait.";
    if (!strcmp(phase, "starting") || !strcmp(phase, "finding"))
        return "Searching removable media for a signed update.";
    if (!strcmp(phase, "copying"))
        return "Copying the update to internal storage.";
    if (!strcmp(phase, "verifying"))
        return "The copy of the update is checked against its signature.";
    if (!strcmp(phase, "checking"))
        return "The update is checked again before anything is written.";
    if (!strcmp(phase, "installing"))
        return "Do not turn the vehicle off. Do not remove the drive.";
    if (!strcmp(phase, "checking-health"))
        return "Finishing the installation. Keep the unit on.";
    if (!strcmp(phase, "installed"))
        return "The update is installed.";
    if (!strcmp(phase, "up-to-date"))
        return "This version is already installed; nothing was changed.";
    if (!strcmp(phase, "restart-needed"))
        return "Restart the unit to finish. The previous version returns automatically if the new one does not start healthy.";
    if (!strcmp(phase, "restart-to-install"))
        return "The update is copied and checked. Restart the unit to install it.";
    if (!strcmp(phase, "failed"))
        return "Read the message below before doing anything else.";
    return "Please wait.";
}

/* ------------------------------------------------------------ text helpers -- */

static void store_wrap_line(char lines[][INSTALLER_LINE_MAX], int max_lines, int *total,
                            const char *cur)
{
    if (*total < max_lines && lines) copy_str(lines[*total], INSTALLER_LINE_MAX, cur);
    (*total)++;
}

int installer_wrap_text(const char *src, int cols, char lines[][INSTALLER_LINE_MAX], int max_lines)
{
    char cur[INSTALLER_LINE_MAX];
    size_t clen = 0;
    int total = 0;
    const char *p = src ? src : "";
    if (cols < 8) cols = 8;
    if (cols > INSTALLER_LINE_MAX - 1) cols = INSTALLER_LINE_MAX - 1;
    if (max_lines < 0) max_lines = 0;
    cur[0] = 0;
    while (*p) {
        const char *w;
        size_t wl;
        if (*p == '\n' || *p == '\r') {
            store_wrap_line(lines, max_lines, &total, cur);
            clen = 0;
            cur[0] = 0;
            p++;
            if (*p == '\n' && p[-1] == '\r') p++;
            continue;
        }
        if (*p == ' ' || *p == '\t') { p++; continue; }
        w = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') p++;
        wl = (size_t)(p - w);
        while (wl > 0) {
            int room = cols - (int)clen - (clen ? 1 : 0);
            if (room <= 0) {
                store_wrap_line(lines, max_lines, &total, cur);
                clen = 0;
                cur[0] = 0;
                continue;
            }
            if (clen > 0 && wl <= (size_t)room) {
                cur[clen++] = ' ';
                memcpy(cur + clen, w, wl);
                clen += wl;
                cur[clen] = 0;
                wl = 0;
            } else if (clen == 0 && wl <= (size_t)cols) {
                memcpy(cur, w, wl);
                clen = wl;
                cur[clen] = 0;
                wl = 0;
            } else if (clen == 0) {
                /* Word longer than a whole line: split it. */
                memcpy(cur, w, (size_t)cols);
                clen = (size_t)cols;
                cur[clen] = 0;
                w += cols;
                wl -= (size_t)cols;
                store_wrap_line(lines, max_lines, &total, cur);
                clen = 0;
                cur[0] = 0;
            } else {
                store_wrap_line(lines, max_lines, &total, cur);
                clen = 0;
                cur[0] = 0;
            }
        }
    }
    if (clen > 0 || total == 0) store_wrap_line(lines, max_lines, &total, cur);
    return total;
}

void installer_fit_text(const char *src, char *out, size_t n, size_t max_cols)
{
    size_t len;
    if (!out || !n) return;
    out[0] = 0;
    if (!src) return;
    len = strlen(src);
    if (len <= max_cols) {
        copy_str(out, n, src);
        return;
    }
    if (max_cols > 4 && n > 4) {
        size_t keep = max_cols - 3;
        if (keep + 3 >= n) keep = n - 4;
        copy_range(out, n, src, keep);
        strncat(out, "...", n - strlen(out) - 1);
    } else {
        copy_range(out, n, src, max_cols);
    }
}

const char *installer_basename(const char *path)
{
    const char *slash;
    if (!path) return "";
    slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* -------------------------------------------------------------- retained ---- */

/* The text between tabs, bounded; returns the start of the next field or NULL. */
static const char *field(const char *p, const char *end, char *out, size_t n)
{
    size_t i = 0;
    while (p < end && *p != '\t') {
        if (n && i + 1 < n) out[i++] = *p;
        p++;
    }
    if (n) out[i] = 0;
    return p < end ? p + 1 : NULL;
}

void installer_parse_retained(const char *text, installer_retained *out)
{
    const char *p = text ? text : "";
    memset(out, 0, sizeof(*out));
    while (*p) {
        const char *nl = strchr(p, '\n'), *end = nl ? nl : p + strlen(p);
        if (end - p > 6 && !strncmp(p, "final\t", 6)) {
            installer_retained_row row;
            char skip[64];
            const char *q = p + 6;
            memset(&row, 0, sizeof(row));
            q = field(q, end, row.action, sizeof(row.action));
            if (q) q = field(q, end, skip, sizeof(skip));       /* id */
            if (q) q = field(q, end, skip, sizeof(skip));       /* version */
            if (q) q = field(q, end, row.name, sizeof(row.name));
            if (q) (void)field(q, end, row.why, sizeof(row.why));
            if (row.name[0] && out->count < INSTALLER_RETAIN_MAX) out->row[out->count++] = row;
            else out->dropped++;
        } else if (end - p >= 81 && !strncmp(p, "installed-sha256 ", 17)) {
            char digest[65];
            memcpy(digest, p + 17, 64);
            digest[64] = 0;
            if (valid_digest(digest)) memcpy(out->installed, digest, sizeof(digest));
        }
        if (!nl) break;
        p = nl + 1;
    }
}

int installer_retained_lines(const installer_retained *r, int cols,
                             char lines[][INSTALLER_LINE_MAX], int max)
{
    static const char *const ACTION[] = { "remove", "install", "update", "downgrade",
                                          "revert", "repair", "keep" };
    static const char *const WORD[] = { "Removes", "Adds", "Updates", "Goes back",
                                        "Goes back", "Repairs", "Stays" };
    char done[INSTALLER_RETAIN_MAX];
    static char text[INSTALLER_RETAIN_MAX * 68 + 260];
    int total = 0, a, i, j;
    if (!r || r->dropped || max <= 0) return -1;
    memset(done, 0, sizeof(done));
    for (i = 0; i < r->count; i++) {
        int n;
        if (strcmp(r->row[i].action, "note")) continue;
        done[i] = 1;
        n = installer_wrap_text(r->row[i].why, cols, lines + total, max - total);
        if (n > max - total) return -1;
        total += n;
    }
    for (a = 0; a < (int)(sizeof(ACTION) / sizeof(ACTION[0])); a++) {
        for (i = 0; i < r->count; i++) {
            const installer_retained_row *first = &r->row[i];
            size_t used;
            int n, members = 0;
            if (done[i] || strcmp(first->action, ACTION[a])) continue;
            used = (size_t)snprintf(text, sizeof(text), "%s%s%s%s:", WORD[a],
                                    first->why[0] ? " (" : "", first->why,
                                    first->why[0] ? ")" : "");
            for (j = i; j < r->count; j++) {
                if (done[j] || strcmp(r->row[j].action, ACTION[a]) ||
                    strcmp(r->row[j].why, first->why)) continue;
                done[j] = 1;
                used += (size_t)snprintf(text + used, sizeof(text) - used, "%s %s",
                                         members++ ? "," : "", r->row[j].name);
            }
            n = installer_wrap_text(text, cols, lines + total, max - total);
            if (n > max - total) return -1;
            total += n;
        }
    }
    /* An action this build does not know would be silently left off. */
    for (i = 0; i < r->count; i++)
        if (!done[i]) return -1;
    return total;
}

int installer_request_resume(const char *path)
{
    char dir[PATH_MAX];
    char *slash;
    int fd, ok;

    if (!path || path[0] != '/' || strlen(path) >= sizeof(dir)) return -1;
    (void)unlink(path);                      /* never write through what is there */
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    ok = fsync(fd) == 0;
    if (close(fd) != 0) ok = 0;
    strcpy(dir, path);
    slash = strrchr(dir, '/');
    if (slash == dir) slash[1] = 0; else *slash = 0;
    fd = open(dir, O_RDONLY);
    if (fd < 0) return -1;
    if (fsync(fd) != 0) ok = 0;
    close(fd);
    return ok ? 0 : -1;
}
