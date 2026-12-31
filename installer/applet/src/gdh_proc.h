/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * gdh_proc.h - fixed-argv fork/execve runner for the installer child.
 *
 * No shell is ever involved. Read-only commands (scan-media, check) are captured
 * through a pipe; `gdh update --bundle PATH --yes` is detached with /dev/null
 * stdio so it can finish safely if the applet leaves the screen (its progress and
 * result travel in .gdh/logs/update-status.json).
 */
#ifndef ODH_INSTALLER_GDH_PROC_H
#define ODH_INSTALLER_GDH_PROC_H

#include <stddef.h>
#include <sys/types.h>

typedef struct {
    pid_t pid;
    int out_fd;          /* read end of the captured pipe, -1 when none */
    int capture;         /* 1: stdout/stderr captured; 0: /dev/null + detached */
    char *buf;           /* capture buffer (owned by caller) */
    size_t cap;
    size_t len;
    int truncated;
    int running;
    int exited;
    int exit_code;       /* valid when !signaled && exited */
    int signaled;        /* signal number, or 0 */
} gdh_proc;

/* Start `argv[0]` (must equal gdh, absolute) with the sanitized envp.
 * Returns 0 when exec succeeded, -1 on spawn/exec failure (errno set; a child
 * that failed to exec is reaped). */
int gdh_proc_spawn(gdh_proc *p, const char *gdh, const char **argv, char **envp,
                   int capture, char *buf, size_t cap);

/* Reap without blocking. Returns 1 when the child has exited, 0 while running. */
int gdh_proc_poll(gdh_proc *p);

/* Read what is available from the captured pipe (non-blocking). Safe to call
 * repeatedly; discards excess after cap-1 and sets truncated. */
void gdh_proc_drain(gdh_proc *p);

/* Kill a read-only child and reap it (short wait, then SIGKILL). */
void gdh_proc_terminate(gdh_proc *p);

/* Close the captured fd (does not touch a running update child). */
void gdh_proc_close(gdh_proc *p);

/* Hand captured output off after hiding the UI. Never signal a write. */
void gdh_proc_finish_background(gdh_proc *p);
#endif
