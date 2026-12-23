/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Option G: a gate for the AMOS preload hook. OFFLINE PROTOTYPE, NOT INSTALLED.
 *
 * uxlaunch's AMOS hook preloads one library into every process of the UI session. This one is
 * that library, and it holds no navigation code. In the UI manager (UISH) it takes LD_PRELOAD
 * out of the environment, so the factory apps UISH starts load nothing of ours, and it adds
 * LD_PRELOAD=<navigation shim> for one program only: /navi/Bin/AppNavi. UISH's own signature
 * check of AppNavi runs before that, unchanged, on the unchanged factory file.
 * In every other process it does nothing. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifndef GATE_UISH
#define GATE_UISH "/app/bin/UIStateManagerDaemon"
#endif
#ifndef GATE_APP
#define GATE_APP "/navi/Bin/AppNavi"
#endif
#ifndef GATE_SHIM
#define GATE_SHIM "/home/meego/cnshim/libcnshim.so"
#endif
#define MAXENV 512
extern char **environ;
static int g_uish;
static int (*r_execve)(const char *, char *const[], char *const[]);
static int (*r_execv)(const char *, char *const[]);
static int (*r_execvp)(const char *, char *const[]);

__attribute__((constructor)) static void gate_init(void)
{
    char exe[256];
    int e = errno;
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    exe[n > 0 ? n : 0] = 0;
    /* resolved here: the exec wrappers run between fork and exec, where dlsym is not safe */
    r_execve = (int (*)(const char *, char *const[], char *const[]))dlsym(RTLD_NEXT, "execve");
    r_execv = (int (*)(const char *, char *const[]))dlsym(RTLD_NEXT, "execv");
    r_execvp = (int (*)(const char *, char *const[]))dlsym(RTLD_NEXT, "execvp");
    if (!strcmp(exe, GATE_UISH)) { g_uish = 1; unsetenv("LD_PRELOAD"); }
    errno = e;
}

/* The environment plus the shim, on the caller's stack: no allocation after fork. */
static int start_app(const char *path, char *const argv[], char *const envp[])
{
    char *env[MAXENV + 2];
    int i, n = 0;
    if (access(GATE_SHIM, R_OK)) return r_execve(path, argv, envp);      /* no shim: factory start */
    for (i = 0; envp[i]; i++) {
        if (n >= MAXENV) return r_execve(path, argv, envp);
        if (strncmp(envp[i], "LD_PRELOAD=", 11)) env[n++] = envp[i];
    }
    env[n++] = "LD_PRELOAD=" GATE_SHIM;
    env[n] = NULL;
    return r_execve(path, argv, env);
}
static int ours(const char *path) { return g_uish && path && !strcmp(path, GATE_APP); }

int execve(const char *p, char *const a[], char *const e[]) { return ours(p) ? start_app(p, a, e) : r_execve(p, a, e); }
int execv(const char *p, char *const a[]) { return ours(p) ? start_app(p, a, environ) : r_execv(p, a); }
int execvp(const char *p, char *const a[]) { return ours(p) ? start_app(p, a, environ) : r_execvp(p, a); }
