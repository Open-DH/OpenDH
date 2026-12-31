/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * gdh_proc.c - fixed-argv fork/execve child runner for the Installer applet.
 * Never uses a shell, system() or popen().
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <poll.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "gdh_proc.h"

static void child_reset_signals(void)
{
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
    signal(SIGPIPE, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
}

static void close_other_fds(int keep)
{
    long maxfd = sysconf(_SC_OPEN_MAX);
    int fd;
    if (maxfd < 0 || maxfd > 8192) maxfd = 8192;
    for (fd = 3; fd < (int)maxfd; fd++)
        if (fd != keep) close(fd);
}

int gdh_proc_spawn(gdh_proc *p, const char *gdh, const char **argv, char **envp,
                   int capture, char *buf, size_t cap)
{
    int outpipe[2] = { -1, -1 };
    int errp[2] = { -1, -1 };
    pid_t pid;
    if (!p || !gdh || !argv) { errno = EINVAL; return -1; }
    memset(p, 0, sizeof(*p));
    p->out_fd = -1;
    p->capture = capture;
    p->buf = buf;
    p->cap = cap;
    if (buf && cap) buf[0] = 0;
    if (capture && pipe(outpipe) != 0) return -1;
    if (pipe(errp) != 0) {
        int e = errno;
        if (capture) { close(outpipe[0]); close(outpipe[1]); }
        errno = e;
        return -1;
    }
    fcntl(errp[0], F_SETFD, FD_CLOEXEC);
    fcntl(errp[1], F_SETFD, FD_CLOEXEC);
    pid = fork();
    if (pid < 0) {
        int e = errno;
        if (capture) { close(outpipe[0]); close(outpipe[1]); }
        close(errp[0]);
        close(errp[1]);
        errno = e;
        return -1;
    }
    if (pid == 0) {
        int e;
        if (capture) {
            if (dup2(outpipe[1], STDOUT_FILENO) < 0 || dup2(outpipe[1], STDERR_FILENO) < 0) {
                e = errno;
                (void)!write(errp[1], &e, sizeof e);
                _exit(127);
            }
            close(outpipe[0]);
            close(outpipe[1]);
        } else {
            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                (void)dup2(devnull, STDIN_FILENO);
                (void)dup2(devnull, STDOUT_FILENO);
                (void)dup2(devnull, STDERR_FILENO);
                if (devnull > 2) close(devnull);
            } else {
                close(STDIN_FILENO);
                close(STDOUT_FILENO);
                close(STDERR_FILENO);
            }
            (void)setsid();   /* an update keeps running if this applet leaves */
        }
        child_reset_signals();
        close_other_fds(errp[1]);
        execve(gdh, (char *const *)argv, envp);
        e = errno;
        (void)!write(errp[1], &e, sizeof e);
        _exit(127);
    }

    /* Parent: the close-on-exec error pipe tells us whether execve succeeded. */
    close(errp[1]);
    if (capture) close(outpipe[1]);
    {
        int e = 0, st;
        ssize_t n;
        do {
            n = read(errp[0], &e, sizeof e);
        } while (n < 0 && errno == EINTR);
        close(errp[0]);
        if (n == (ssize_t)sizeof e) {
            if (capture) close(outpipe[0]);
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
            errno = e;
            return -1;
        }
    }
    p->pid = pid;
    if (capture) {
        int flags = fcntl(outpipe[0], F_GETFL, 0);
        if (flags >= 0) (void)fcntl(outpipe[0], F_SETFL, flags | O_NONBLOCK);
        p->out_fd = outpipe[0];
    }
    p->running = 1;
    return 0;
}

int gdh_proc_poll(gdh_proc *p)
{
    int st;
    pid_t r;
    if (!p || p->exited) return 1;
    if (!p->running) return 1;
    r = waitpid(p->pid, &st, WNOHANG);
    if (r == 0) return 0;
    p->running = 0;
    p->exited = 1;
    if (r < 0) {
        p->exit_code = -1;
        p->signaled = 0;
    } else if (WIFEXITED(st)) {
        p->exit_code = WEXITSTATUS(st);
        p->signaled = 0;
    } else if (WIFSIGNALED(st)) {
        p->signaled = WTERMSIG(st);
        p->exit_code = 128 + p->signaled;
    } else {
        p->exit_code = -1;
        p->signaled = 0;
    }
    if (p->capture) gdh_proc_drain(p);
    return 1;
}

void gdh_proc_drain(gdh_proc *p)
{
    char tmp[1024];
    if (!p || p->out_fd < 0) return;
    for (;;) {
        ssize_t n = read(p->out_fd, tmp, sizeof tmp);
        if (n > 0) {
            size_t room = 0;
            if (p->buf && p->cap > 0)
                room = (p->len + 1 < p->cap) ? (p->cap - 1 - p->len) : 0;
            if (room) {
                size_t take = (size_t)n < room ? (size_t)n : room;
                memcpy(p->buf + p->len, tmp, take);
                p->len += take;
                p->buf[p->len] = 0;
            }
            if ((size_t)n > room) p->truncated = 1;
            continue;
        }
        if (n == 0) {
            close(p->out_fd);
            p->out_fd = -1;
            break;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        close(p->out_fd);
        p->out_fd = -1;
        break;
    }
}

void gdh_proc_terminate(gdh_proc *p)
{
    int st, i;
    if (!p) return;
    if (p->running && p->pid > 0) {
        (void)kill(p->pid, SIGTERM);
        for (i = 0; i < 40; i++) {
            pid_t r = waitpid(p->pid, &st, WNOHANG);
            if (r == p->pid) {
                p->running = 0;
                p->exited = 1;
                if (WIFEXITED(st)) {
                    p->exit_code = WEXITSTATUS(st);
                    p->signaled = 0;
                } else if (WIFSIGNALED(st)) {
                    p->signaled = WTERMSIG(st);
                    p->exit_code = 128 + p->signaled;
                }
                break;
            }
            if (r < 0 && errno != EINTR) break;
            {
                struct timespec ts;
                ts.tv_sec = 0;
                ts.tv_nsec = 50 * 1000 * 1000;
                nanosleep(&ts, NULL);
            }
        }
        if (p->running) {
            (void)kill(p->pid, SIGKILL);
            while (waitpid(p->pid, &st, 0) < 0 && errno == EINTR) { }
            p->running = 0;
            p->exited = 1;
            p->exit_code = -1;
            p->signaled = 0;
        }
    }
    if (p->capture) gdh_proc_drain(p);
    gdh_proc_close(p);
}

void gdh_proc_close(gdh_proc *p)
{
    if (!p) return;
    if (p->out_fd >= 0) {
        close(p->out_fd);
        p->out_fd = -1;
    }
}

void gdh_proc_finish_background(gdh_proc *p)
{
    int fd = p->out_fd;
    pid_t child;
    char sink[1024];
    if (!p->running || !p->capture || fd < 0) return;
    child = fork();
    if (child > 0) return;
    if (!child) {
        (void)setsid();
        close_other_fds(fd);
    }
    /* If fork failed, the hidden process itself drains until EOF. */
    for (;;) {
        struct pollfd wait = {fd, POLLIN, 0};
        if (poll(&wait, 1, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (read(fd, sink, sizeof(sink)) > 0) continue;
        if (wait.revents & (POLLHUP | POLLERR | POLLNVAL)) break;
    }
    if (!child) _exit(0);
}
