/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/* odh_grab_watch.h - a second process that lets an EVIOCGRAB go when its owner cannot.
 *
 * The kernel drops a grab when its owner dies, not when it is suspended or hung: the factory
 * then has no knob, and with the hard-key node grabbed no HOME, until somebody kills it. The
 * watcher shares the grabbed open files and ungrabs them when the owner stops calling
 * odh_watch_beat() or exits. It is a python process, not a fork of the owner, so that whoever
 * counts the owner by name or binary still finds one.
 *
 * The other way round: odh_watch_beat() returns 1 when the watcher has let go, or has stopped
 * reporting (suspended, killed). The owner must then ungrab itself and start over. Both being
 * suspended at once leaves the grab in place until either resumes or the owner is killed.
 */
#ifndef ODH_GRAB_WATCH_H
#define ODH_GRAB_WATCH_H

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ODH_WATCH_PYTHON "/usr/bin/python"
#define ODH_WATCH_MAX_FD 4
#define ODH_WATCH_STALE "1.5"          /* watcher: seconds without a beat */
#define ODH_WATCH_SILENT_MS 1000       /* owner: longest silence from the watcher */
#define ODH_WATCH_START_MS 3000        /* python on the unit's Atom */

/* Python 2.6 on the unit. 0x40044590 is EVIOCGRAB. */
static const char odh_watch_script[] =
    "import fcntl,os,select,sys\n"
    "hb,st=int(sys.argv[1]),int(sys.argv[2])\n"
    "fds=[int(x) for x in sys.argv[3:]]\n"
    "def now(): return os.times()[4]\n"
    "def say(c):\n"
    "    try: os.write(st,c)\n"
    "    except OSError: pass\n"
    "def let():\n"
    "    for f in fds:\n"
    "        try: fcntl.ioctl(f,0x40044590,0)\n"
    "        except (IOError,OSError): pass\n"
    "last=now()\n"
    "gone=0\n"
    "say(b'.')\n"
    "while 1:\n"
    "    if select.select([hb],[],[],0.2)[0]:\n"
    "        if not os.read(hb,512): break\n"
    "        if not gone: last=now()\n"
    "    if not gone and now()-last>" ODH_WATCH_STALE ":\n"
    "        let()\n"
    "        gone=1\n"
    "    say(gone and b'X' or b'.')\n"
    "let()\n";

typedef struct { int on, hb, st; long long heard; } odh_watch;

static long long odh_watch_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);           /* only differences under a second or so matter */
    return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static void odh_watch_stop(odh_watch *w)
{
    if (!w->on) return;
    close(w->hb);
    close(w->st);
    w->on = 0;
}

/* 0: watching (or the descriptors are not input devices, as under test: nothing to watch).
 * -1: no watcher; the caller decides whether to keep the grab. */
static int odh_watch_start(odh_watch *w, const int *fds, int n)
{
    int hb[2], st[2], i, version = 0;
    pid_t pid;
    char c;
    fd_set set;
    struct timeval tv = { ODH_WATCH_START_MS / 1000, 0 };

    odh_watch_stop(w);
    if (n < 1 || n > ODH_WATCH_MAX_FD) return -1;
    if (ioctl(fds[0], 0x80044501UL /* EVIOCGVERSION */, &version) != 0) return 0;
    if (access(ODH_WATCH_PYTHON, X_OK) != 0 || pipe(hb) != 0) return -1;
    if (pipe(st) != 0) { close(hb[0]); close(hb[1]); return -1; }
    fcntl(st[1], F_SETFL, O_NONBLOCK);
    pid = fork();                       /* the child only makes system calls until exec */
    if (pid == 0) {
        int keep[2 + ODH_WATCH_MAX_FD];
        static const char *const num[] = { "3", "4", "5", "6", "7", "8" };
        const char *argv[8 + ODH_WATCH_MAX_FD];
        int a = 0;
        if (fork() != 0) _exit(0);      /* the owner never waits for it */
        setsid();                       /* a signal to the owner's group is not for us */
        keep[0] = fcntl(hb[0], F_DUPFD, 32);
        keep[1] = fcntl(st[1], F_DUPFD, 32);
        for (i = 0; i < n; i++) keep[2 + i] = fcntl(fds[i], F_DUPFD, 32);
        for (i = 0; i < 2 + n; i++) if (dup2(keep[i], 3 + i) != 3 + i) _exit(1);
        for (i = 3 + 2 + n; i < 1024; i++) close(i);
        argv[a++] = "python"; argv[a++] = "-S"; argv[a++] = "-E"; argv[a++] = "-c";
        argv[a++] = odh_watch_script;
        for (i = 0; i < 2 + n; i++) argv[a++] = num[i];
        argv[a] = NULL;
        execv(ODH_WATCH_PYTHON, (char *const *)argv);
        _exit(127);
    }
    close(hb[0]);
    close(st[1]);
    if (pid < 0) { close(hb[1]); close(st[0]); return -1; }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) ;
    fcntl(hb[1], F_SETFD, FD_CLOEXEC);
    fcntl(st[0], F_SETFD, FD_CLOEXEC);
    fcntl(hb[1], F_SETFL, O_NONBLOCK);
    FD_ZERO(&set);
    FD_SET(st[0], &set);
    if (select(st[0] + 1, &set, NULL, NULL, &tv) != 1 || read(st[0], &c, 1) != 1) {
        close(hb[1]);
        close(st[0]);
        return -1;
    }
    fcntl(st[0], F_SETFL, O_NONBLOCK);
    w->on = 1;
    w->hb = hb[1];
    w->st = st[0];
    w->heard = odh_watch_ms();
    return 0;
}

/* Call several times a second while grabbed. 1: the grab is gone or unguarded. */
static int odh_watch_beat(odh_watch *w)
{
    char buf[256];
    ssize_t r;
    int lost = 0;
    if (!w->on) return 0;
    while ((r = read(w->st, buf, sizeof(buf))) > 0) {
        if (memchr(buf, 'X', (size_t)r)) lost = 1;
        w->heard = odh_watch_ms();
    }
    if (r == 0 || odh_watch_ms() - w->heard > ODH_WATCH_SILENT_MS) lost = 1;
    if (!lost && write(w->hb, "", 1) < 0 && errno != EAGAIN) lost = 1;
    return lost;
}

#endif
