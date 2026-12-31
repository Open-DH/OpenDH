/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
#define _GNU_SOURCE
#include "odh_route.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <sys/syscall.h>
#include <dirent.h>
#include <sys/prctl.h>

static void discover_bus(void)
{
    DIR *d;
    struct dirent *ent;
    if (getenv("DBUS_SESSION_BUS_ADDRESS")) return;
    d = opendir("/proc");
    if (!d) return;
    while ((ent = readdir(d))) {
        char path[128], buf[32768];
        const char prefix[] = "DBUS_SESSION_BUS_ADDRESS=";
        FILE *f;
        size_t n, i;
        if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "/proc/%.32s/environ", ent->d_name);
        f = fopen(path, "rb");
        if (!f) continue;
        n = fread(buf, 1, sizeof buf - 1, f); fclose(f); buf[n] = 0;
        for (i = 0; i < n; i += strlen(buf + i) + 1) {
            if (!strncmp(buf + i, prefix, sizeof prefix - 1)) {
                setenv("DBUS_SESSION_BUS_ADDRESS", buf + i + sizeof prefix - 1, 1);
                closedir(d); return;
            }
        }
    }
    closedir(d);
}

static long long now_ms(void)
{
    struct timespec t;
    if (syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &t)) return 0;
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void pause_ms(int ms)
{
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}
static int run(char *const argv[], int budget_ms)
{
    pid_t parent = getpid();
    pid_t p = fork();
    long long until = now_ms() + budget_ms;
    int status = 0;
    if (!p) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) _exit(127);
        int fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) { dup2(fd, 1); close(fd); }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (p < 0) return -1;
    while (now_ms() < until) {
        pid_t n = waitpid(p, &status, WNOHANG);
        if (n == p) return WIFEXITED(status) && !WEXITSTATUS(status) ? 0 : -1;
        if (n < 0 && errno != EINTR) return -1;
        pause_ms(10);
    }
    kill(p, SIGKILL);
    while (waitpid(p, &status, 0) < 0 && errno == EINTR) {}
    return -1;
}
static int channel(int c)
{
    char arg[32];
    char *args[] = { "dbus-send", "--session", "--type=method_call",
        "--dest=com.lge.car.micom", "/",
        "com.lge.car.micom.audioif.ProcessAudioControlMessage",
        "int32:272", arg, "int32:0", NULL };
    snprintf(arg, sizeof arg, "int32:%d", c);
    return run(args, 1500);
}
void ar_init(arcade_route *r)
{
    memset(r, 0, sizeof *r);
    r->fd = r->current = r->baseline = -1;
}
void ar_line(arcade_route *r, const char *s)
{
    unsigned c;
    char tail;
    if (strstr(s, "LgeDBus_AudioMainCHCtrl")) { r->signal_pending = 1; return; }
    if (!r->signal_pending) return;
    while (*s == ' ' || *s == '\t') s++;
    /* dbus-monitor prints an ay as 'array of bytes [' followed by hex pairs. */
    if (sscanf(s, "%2x%c", &c, &tail) == 2 &&
        (tail == ' ' || tail == '\t' || tail == '\n' || tail == '\r') &&
        c <= 255) {
        r->current = (int)c;
        if (!r->holding && c != 0x41) r->baseline = (int)c;
        r->signal_pending = 0;
        printf("[arcade-route] observed channel=0x%02x baseline=%d\n", c, r->baseline);
    } else if (strstr(s, "signal ")) r->signal_pending = 0;
}
int ar_start(arcade_route *r)
{
    int p[2];
    pid_t parent = getpid();
    discover_bus();
    if (pipe(p)) return -1;
    r->monitor = fork();
    if (!r->monitor) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) _exit(127);
        dup2(p[1], 1);
        close(p[0]); close(p[1]);
        execlp("dbus-monitor", "dbus-monitor", "--session",
            "type='signal',interface='com.lge.car.micom.sysinfo',member='LgeDBus_AudioMainCHCtrl'",
            (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    if (r->monitor < 0) { close(p[0]); return -1; }
    r->fd = p[0];
    fcntl(r->fd, F_SETFL, O_NONBLOCK);
    fcntl(r->fd, F_SETFD, FD_CLOEXEC);
    pause_ms(100); /* let dbus-monitor install its match before the first request */
    return 0;
}
void ar_poll(arcade_route *r)
{
    char b[1024];
    ssize_t n;
    int budget = 16;
    if (r->fd < 0) return;
    while (budget-- && (n = read(r->fd, b, sizeof b)) > 0) {
        ssize_t i;
        for (i = 0; i < n; i++) {
            if (b[i] == '\n') {
                r->line[r->used] = 0;
                ar_line(r, r->line);
                r->used = 0;
            } else if (r->used + 1 < sizeof r->line) r->line[r->used++] = b[i];
        }
    }
}
int ar_acquire(arcade_route *r, int inherited_baseline)
{
    long long until;
    ar_poll(r);
    if (r->baseline < 0 && inherited_baseline >= 0 && inherited_baseline <= 255 &&
        inherited_baseline != 0x41) r->baseline = inherited_baseline;
    r->holding = 1;
    r->current = -1; /* only a new acknowledgement can prove acquisition */
    if (channel(0x41)) { r->holding = 0; return -1; }
    until = now_ms() + 1500;
    while (now_ms() < until) {
        ar_poll(r);
        if (r->current == 0x41) {
            printf("[arcade-route] acquired SPDIF; restore=%d\n", r->baseline);
            return 0;
        }
        pause_ms(10);
    }
    /* Keep ownership bookkeeping so close can restore after a lost acknowledgement. */
    fprintf(stderr, "[arcade-route] no SPDIF acknowledgement\n");
    return -1;
}
void ar_close(arcade_route *r)
{
    ar_poll(r);
    /* A factory selection wins. Never restore over a newer Radio/Media choice. */
    if (r->holding && (r->current == 0x41 || r->current < 0)) {
        if (r->baseline >= 0 && r->baseline != 0x41)
            printf("[arcade-route] restore channel=%d rc=%d\n", r->baseline, channel(r->baseline));
        else
            fprintf(stderr, "[arcade-route] no observed baseline; factory source button restores audio\n");
    }
    r->holding = 0;
    if (r->fd >= 0) { close(r->fd); r->fd = -1; }
    if (r->monitor > 0) {
        int st;
        kill(r->monitor, SIGTERM);
        pause_ms(10);
        if (!waitpid(r->monitor, &st, WNOHANG)) {
            kill(r->monitor, SIGKILL);
            while (waitpid(r->monitor, &st, 0) < 0 && errno == EINTR) {}
        }
        r->monitor = 0;
    }
}
static int state_value(const char *key, char *out, size_t cap)
{
    FILE *f = fopen("/tmp/genesis_carplay_state", "r");
    char line[256];
    size_t len = strlen(key);
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, key, len) && line[len] == '=') {
            line[strcspn(line, "\r\n")] = 0;
            snprintf(out, cap, "%s", line + len + 1);
            fclose(f); return 0;
        }
    }
    fclose(f); return -1;
}
int ar_frontend_present(void)
{
    char pid[64];
    long p;
    if (state_value("pid", pid, sizeof pid)) return 0;
    p = strtol(pid, NULL, 10);
    return p > 1 && !kill((pid_t)p, 0);
}
int ar_factory_preempted(void)
{
    char v[64];
    if (!ar_frontend_present()) return 0;
    return (!state_value("camera", v, sizeof v) && !strcmp(v, "1")) ||
           (!state_value("source_selected", v, sizeof v) && !strcmp(v, "1")) ||
           (!state_value("video", v, sizeof v) && !strcmp(v, "playing"));
}
int ar_yield_carplay(arcade_route *r)
{
    long long until;
    char *args[] = { "curl", "--fail", "--silent", "--max-time", "2",
                     "http://127.0.0.1:8899/source/factory", NULL };
    if (!ar_frontend_present()) return 0;
    if (run(args, 2500)) return -1;
    until = now_ms() + 2500;
    while (now_ms() < until) {
        char video[64], selected[64], hidden[64], amp[64];
        ar_poll(r); /* capture the released source as the restoration baseline */
        if (!state_value("video", video, sizeof video) && !strcmp(video, "stopped") &&
            !state_value("source_selected", selected, sizeof selected) && !strcmp(selected, "0") &&
            !state_value("hidden", hidden, sizeof hidden) && !strcmp(hidden, "1") &&
            !state_value("amp", amp, sizeof amp) && !strcmp(amp, "none")) return 0;
        pause_ms(20);
    }
    return -1;
}
