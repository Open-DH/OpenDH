/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ad_applets.c — the applet launch contract.
 *
 * THE CONTRACT (also documented in ../README.md):
 *
 *  1. An applet is a *.applet manifest file in the directory given by
 *     --applet-dir.  The dashboard scans it at startup; nothing about the
 *     applet set is compiled in.  Keys:
 *
 *         id      short stable id (default: filename without .applet)
 *         name    display name on the tile
 *         sub     one-line description under the name
 *         icon    game | gauge | chevron | grid | play
 *         order   integer sort key (lower first)
 *         exec    program to run.  Absolute, or relative to the manifest dir
 *         args    argument string, split on whitespace (no quoting)
 *         env     extra KEY=VALUE pairs handed to the child, ';' separated
 *         note    free text shown in the details overlay
 *         input   managed (own input lease) | touch (touchscreen only)
 *         optional  1 = hide the tile while the exec is missing
 *         route   NAME: no exec; ask ao-launchd for /launch/NAME and leave
 *                 the dashboard (CarPlay).  [a-z0-9-] only
 *
 *  2. Launch = fork() + execv() of `exec` with `args`.  The dashboard does not
 *     use a shell, never kills an applet it did not start, and refuses to
 *     launch a manifest whose exec is missing/not executable (`installed=0`).
 *
 *  3. Environment handed to every applet (documented so an applet can rely on
 *     it; --verbose prints it, and the fake applet proves it):
 *         DISPLAY, HOME, PATH, LD_LIBRARY_PATH   inherited from the dashboard
 *         AO_DRIVE=1                 "I was started by the Apps dashboard"
 *         AO_APPLET_ID=<id>          manifest id
 *         AO_APPLET_NAME=<name>
 *         AO_APPLET_DIR=<dir>        directory containing the executable
 *         AO_DASHBOARD_PID=<pid>     the dashboard's pid
 *         AO_PANEL=<W>x<H>           visible front panel geometry
 *         AO_ROOT=<W>x<H>            full X root geometry (1280x1440 on the car)
 *         AO_STATE_FILE=<path>       dashboard state file (state=dashboard|applet|exited)
 *         + any `env=` pairs from the manifest
 *
 *  4. Control handoff: before exec the dashboard unmaps its window and stops
 *     reading the knob; the applet owns the panel.  When the child exits the
 *     dashboard reaps it, remaps, does ONE full-panel redraw and resumes.  A
 *     launch failure (missing/denied exec) is reported on the dashboard and
 *     never leaves it unmapped.
 *
 *  5. HOME leaves to the factory: the dashboard unmaps/releases before handing
 *     back a complete XTEST stroke. A child returns exit20 for HOME/factory
 *     takeover; ordinary exit returns to the dashboard. Parent death terminates
 *     the child so a crashed dashboard cannot strand the console grab.
 */
#include "ad.h"

#include <dirent.h>
#include <sys/stat.h>
#include <sys/prctl.h>

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' ||
                 s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = '\0';
}

const char *ad_applet_basename_id(const char *filename)
{
    static char buf[AD_APPLET_ID_MAX];
    const char *dot;
    snprintf(buf, sizeof(buf), "%s", filename);
    dot = strrchr(buf, '.');
    if (dot) ((char *)dot)[0] = '\0';
    return buf;
}

/* Resolve exec against the manifest directory and normalise it. */
static void resolve_exec(const char *dir, const char *raw, char *out, size_t outsz)
{
    char joined[AD_APPLET_PATH_MAX * 2];
    char real[AD_APPLET_PATH_MAX * 2];
    if (raw[0] == '/') {
        snprintf(joined, sizeof(joined), "%s", raw);
    } else {
        snprintf(joined, sizeof(joined), "%s/%s", dir, raw);
    }
    if (realpath(joined, real))
        snprintf(out, outsz, "%s", real);
    else
        snprintf(out, outsz, "%s", joined);
}

static int applet_cmp(const void *pa, const void *pb)
{
    const ADApplet *a = (const ADApplet *)pa;
    const ADApplet *b = (const ADApplet *)pb;
    if (a->order != b->order) return a->order - b->order;
    return strcasecmp(a->name, b->name);
}

static void parse_manifest(const char *dir, const char *path, ADApplet *a)
{
    FILE *f;
    char line[1024];
    int have_exec = 0;

    memset(a, 0, sizeof(*a));
    a->order = 1000;
    snprintf(a->icon, sizeof(a->icon), "grid");
    {
        const char *base = strrchr(path, '/');
        base = base ? base + 1 : path;
        snprintf(a->id, sizeof(a->id), "%s", ad_applet_basename_id(base));
    }

    f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *eq, *k, *v;
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r' || line[0] == ';')
            continue;
        trim(line);
        eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        k = line;
        v = eq + 1;
        while (*k == ' ' || *k == '\t') k++;
        {
            char *ke = k + strlen(k);
            while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) *--ke = '\0';
        }
        while (*v == ' ' || *v == '\t') v++;

        if (!strcmp(k, "id"))          snprintf(a->id, sizeof(a->id), "%s", v);
        else if (!strcmp(k, "name"))   snprintf(a->name, sizeof(a->name), "%s", v);
        else if (!strcmp(k, "sub"))    snprintf(a->sub, sizeof(a->sub), "%s", v);
        else if (!strcmp(k, "icon"))   snprintf(a->icon, sizeof(a->icon), "%s", v);
        else if (!strcmp(k, "note"))   snprintf(a->note, sizeof(a->note), "%s", v);
        else if (!strcmp(k, "args"))   snprintf(a->args, sizeof(a->args), "%s", v);
        else if (!strcmp(k, "env"))    snprintf(a->env, sizeof(a->env), "%s", v);
        else if (!strcmp(k, "order"))  a->order = atoi(v);
        else if (!strcmp(k, "input")) {
            a->manages_input = !strcmp(v, "managed");
            a->touch_ok = !strcmp(v, "touch");
        }
        else if (!strcmp(k, "optional")) a->optional = atoi(v) != 0;
        else if (!strcmp(k, "route")) {
            /* a fixed launcher route name: letters, digits and '-' only */
            const char *q = v;
            int okr = *v != '\0';
            for (; *q; q++)
                if (!((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9') || *q == '-')) okr = 0;
            if (okr) snprintf(a->route, sizeof(a->route), "%s", v);
        }
        else if (!strcmp(k, "exec")) { resolve_exec(dir, v, a->exec, sizeof(a->exec)); have_exec = 1; }
    }
    fclose(f);
    if (!have_exec) a->exec[0] = '\0';
    if (!a->name[0]) snprintf(a->name, sizeof(a->name), "%s", a->id);
    if (a->route[0]) a->installed = 1;   /* the launcher decides; it reports failures */
    else a->installed = (a->exec[0] && access(a->exec, X_OK) == 0) ? 1 : 0;
}

int ad_applets_scan(const char *dir, ADApplet *out, int max, int *count)
{
    DIR *d;
    struct dirent *de;
    int n = 0;

    *count = 0;
    if (!dir) return -1;
    d = opendir(dir);
    if (!d) {
        fprintf(stderr, "[ad] applet dir %s: %s\n", dir, strerror(errno));
        return -1;
    }
    while ((de = readdir(d)) != NULL && n < max) {
        size_t len = strlen(de->d_name);
        char path[AD_APPLET_PATH_MAX * 2];
        if (len < 8 || strcmp(de->d_name + len - 7, ".applet") != 0) continue;
        snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
        parse_manifest(dir, path, &out[n]);
        n++;
    }
    closedir(d);
    qsort(out, (size_t)n, sizeof(out[0]), applet_cmp);
    *count = n;
    return 0;
}

/* ------------------------------------------------------------------ launch */

#define AD_MAX_ARGV 40

static void split_args(char *buf, char **argv, int *argc, int max)
{
    char *p = buf;
    *argc = 0;
    while (*p && *argc < max - 1) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        argv[(*argc)++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = '\0';
    }
}

static void apply_extra_env(const char *spec)
{
    char buf[256];
    char *p, *semi;
    if (!spec || !spec[0]) return;
    snprintf(buf, sizeof(buf), "%s", spec);
    p = buf;
    while (p && *p) {
        semi = strchr(p, ';');
        if (semi) *semi = '\0';
        {
            char *eq = strchr(p, '=');
            if (eq) { *eq = '\0'; setenv(p, eq + 1, 1); }
        }
        if (!semi) break;
        p = semi + 1;
    }
}

pid_t ad_applet_spawn(const ADApplet *a, const ADOpts *o, int *exec_errno)
{
    int pfd[2];
    pid_t pid;
    pid_t self_pid = getpid();

    if (exec_errno) *exec_errno = 0;

    if (!a->installed) {
        if (exec_errno) *exec_errno = ENOENT;
        return -1;
    }
    if (pipe(pfd) < 0) {
        if (exec_errno) *exec_errno = errno;
        return -1;
    }
    fcntl(pfd[1], F_SETFD, FD_CLOEXEC);

    pid = fork();
    if (pid < 0) {
        close(pfd[0]); close(pfd[1]);
        if (exec_errno) *exec_errno = errno;
        return -1;
    }

    if (pid == 0) {
        /* ---- child: the applet ---- */
        char argbuf[AD_APPLET_ARGS_MAX];
        char *tmp[AD_MAX_ARGV];
        char *argv[AD_MAX_ARGV];
        int nargs = 0, k;
        char num[32];
        char dirbuf[AD_APPLET_PATH_MAX];
        char *slash;
        int e;

        /* A killed dashboard must not leave an orphan game holding the console. */
        if (prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() != self_pid) _exit(143);

        close(pfd[0]);

        snprintf(argbuf, sizeof(argbuf), "%s", a->args);
        split_args(argbuf, tmp, &nargs, AD_MAX_ARGV - 1);
        argv[0] = (char *)a->exec;
        for (k = 0; k < nargs; k++) argv[k + 1] = tmp[k];
        argv[nargs + 1] = NULL;

        snprintf(dirbuf, sizeof(dirbuf), "%s", a->exec);
        slash = strrchr(dirbuf, '/');
        if (slash) *slash = '\0'; else snprintf(dirbuf, sizeof(dirbuf), ".");

        setenv("AO_DRIVE", "1", 1);
        setenv("AO_APPLET_ID", a->id, 1);
        setenv("AO_APPLET_NAME", a->name, 1);
        setenv("AO_APPLET_DIR", dirbuf, 1);
        snprintf(num, sizeof(num), "%d", (int)self_pid);
        setenv("AO_DASHBOARD_PID", num, 1);
        snprintf(num, sizeof(num), "%d", (int)getpid());
        setenv("AO_APPLET_PID", num, 1);
        {
            char wh[32];
            snprintf(wh, sizeof(wh), "%dx%d", o->panel_w, o->panel_h);
            setenv("AO_PANEL", wh, 1);
            snprintf(wh, sizeof(wh), "%dx%d", o->root_w, o->root_h);
            setenv("AO_ROOT", wh, 1);
        }
        if (o->state_file) setenv("AO_STATE_FILE", o->state_file, 1);
        apply_extra_env(a->env);

        execv(a->exec, argv);
        e = errno;
        (void)!write(pfd[1], &e, sizeof(e));
        _exit(127);
    }

    /* ---- parent ---- */
    close(pfd[1]);
    {
        int e = 0;
        ssize_t n = read(pfd[0], &e, sizeof(e));
        close(pfd[0]);
        if (n == (ssize_t)sizeof(e)) {
            int st;
            /* exec failed: reap the 127 child now so we do not leave a zombie */
            waitpid(pid, &st, 0);
            if (exec_errno) *exec_errno = e;
            return -1;
        }
    }
    return pid;
}

int ad_applet_poll(pid_t pid, int *status)
{
    pid_t r;
    if (pid <= 0) return 0;
    r = waitpid(pid, status, WNOHANG);
    if (r == pid) return 1;
    return 0;
}

/* --------------------------------------------------------------- state file */

void ad_state_write(const ADOpts *o, const char *state, const ADApplet *a,
                    pid_t pid, int selected, int applet_count,
                    int seq, const char *selected_id)
{
    char tmp[512];
    FILE *f;

    if (!o->state_file) return;
    snprintf(tmp, sizeof(tmp), "%s.tmp", o->state_file);
    f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "state=%s\n", state);
    fprintf(f, "selected=%d\n", selected);
    fprintf(f, "selected_id=%s\n", selected_id ? selected_id : "");
    fprintf(f, "applets=%d\n", applet_count);
    fprintf(f, "applet_id=%s\n", a ? a->id : "");
    fprintf(f, "child_pid=%d\n", (int)pid);
    fprintf(f, "seq=%d\n", seq);
    fprintf(f, "panel=%dx%d\n", o->panel_w, o->panel_h);
    fprintf(f, "root=%dx%d\n", o->root_w, o->root_h);
    fprintf(f, "dashboard_pid=%d\n", (int)getpid());
    fclose(f);
    rename(tmp, o->state_file);
}
