/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/* odh_input.c - see odh_input.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "odh_input.h"
#include "odh_keysock.h"
#include "odh_knob_pipe.h"

#define ODH_FOREGROUND "/tmp/opendh/foreground"

static double odh_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int odh_subscribe(odh_input *in, const char *verb)
{
    struct sockaddr_un a;
    char msg[128];
    int len;
    if (in->fd < 0) return 0;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, ODH_KEYSOCK_PATH);
    len = snprintf(msg, sizeof(msg), "%s %s", verb, in->path);
    return sendto(in->fd, msg, (size_t)len, MSG_DONTWAIT | MSG_NOSIGNAL, (struct sockaddr *)&a,
                  sizeof(a)) == len;
}

int odh_input_open(odh_input *in, const char *app_id, FILE *log)
{
    struct sockaddr_un a;
    memset(in, 0, sizeof(*in));
    snprintf(in->id, sizeof(in->id), "%s", app_id ? app_id : "app");
    in->log = log;
    in->fd = -1;
    in->last_socket_event = -1e9;
    in->fg_checked_ms = -1;
    in->knob = ODH_KNOB_NONE;
    hk_open(&in->ev, 1, "", log);
    hk_open(&in->rl, 0, NULL, log);
    mkdir("/tmp/opendh", 0777);
    snprintf(in->path, sizeof(in->path), "/tmp/opendh/in.%s.%d", in->id, (int)getpid());
    unlink(in->path);
    in->fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (in->fd >= 0) {
        fcntl(in->fd, F_SETFD, FD_CLOEXEC);
        fcntl(in->fd, F_SETFL, fcntl(in->fd, F_GETFL) | O_NONBLOCK);
        memset(&a, 0, sizeof(a));
        a.sun_family = AF_UNIX;
        strcpy(a.sun_path, in->path);
        if (bind(in->fd, (struct sockaddr *)&a, sizeof(a)) != 0) { close(in->fd); in->fd = -1; }
        else chmod(in->path, 0666);
    }
    if (log) fprintf(log, "[odh] input %s: socket %s, evdev %d node(s), run.log %s\n", in->id,
                     in->fd >= 0 ? in->path : "unavailable", in->ev.nfd, in->rl.logfd >= 0 ? "tailing" : "none");
    return 0;
}

int odh_input_parse(const char *line, unsigned long *seq, char *source, size_t ns, int *code, int *value,
                    int *cls)
{
    char magic[8], src[16], c[16];
    long ms;
    if (sscanf(line, "%7s %lu %ld %15s %d %d %15s", magic, seq, &ms, src, code, value, c) != 7) return -1;
    if (strcmp(magic, ODH_KEYSOCK_MAGIC)) return -1;
    snprintf(source, ns, "%s", src);
    *cls = !strcmp(c, "home") ? HK_HOME : !strcmp(c, "knob") ? HK_KNOB : !strcmp(c, "wheel") ? HK_WHEEL : HK_NAV;
    return 0;
}

int odh_input_foreground(odh_input *in)
{
    char buf[64];
    FILE *f;
    int n;
    (void)in;
    f = fopen(ODH_FOREGROUND, "r");
    if (!f) return 1;
    n = (int)fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n < 0) n = 0;
    buf[n] = 0;
    buf[strcspn(buf, " \r\n")] = 0;
    return buf[0] == 0 || !strcmp(buf, in->id);
}

static int odh_accept(odh_input *in, odh_key *k)
{
    /* knob: only the foreground app; HOME/factory buttons and the wheel always */
    if (k->cls == HK_KNOB && !odh_input_foreground(in)) return 0;
    in->events++;
    return 1;
}

/* The next button line of run.log (hk_poll folds all new lines into one). */
static int odh_log_next(hk_watch *w, int *code)
{
    while (w->logfd >= 0) {
        char *nl = memchr(w->buf, '\n', (size_t)w->len);
        const char *k;
        int c;
        if (!nl) {
            ssize_t n;
            if (w->len >= (int)sizeof(w->buf) - 1) w->len = 0;                      /* overlong line */
            n = read(w->logfd, w->buf + w->len, sizeof(w->buf) - 1 - (size_t)w->len);
            if (n <= 0) break;
            w->len += (int)n;
            continue;
        }
        *nl = 0;
        c = hk_log_line(w->buf);
        k = strstr(w->buf, "[keys] key ");
        if (!k && (k = strstr(w->buf, "unmapped key code ")) != NULL) k += 7;      /* CarPlay in front */
        *code = c == HK_HOME ? hk_home_code : (k ? atoi(k + 11) : -1);
        w->len -= (int)(nl + 1 - w->buf);
        memmove(w->buf, nl + 1, (size_t)w->len);
        if (c != HK_NONE) return c;
    }
    return HK_NONE;
}

/* Which of several keys read at once the app gets: the class first, then a push or long push
 * before a nudge. */
static int odh_rank(int cls, int code)
{
    return cls * 2 + (code == ODH_KEY_PUSH || code == ODH_KEY_LONG);
}

typedef struct { int cls, code; } odh_best;

static void odh_offer(odh_best *b, int code)
{
    int c = hk_class(code);
    if (c != HK_NONE && (b->cls == HK_NONE || odh_rank(c, code) > odh_rank(b->cls, b->code))) {
        b->cls = c;
        b->code = code;
    }
}

void odh_input_disarm(odh_input *in)
{
    in->push.down = 0;
    in->log_push = 0;
    in->nqueued = 0;
}

static void queue(odh_input *in, int code, int turns)
{
    int last = in->nqueued - 1;
    if (turns && last >= 0 && in->turns[last] && in->queued[last] == code) {
        in->turns[last] += turns;          /* a fast spin: every detent, one entry */
        return;
    }
    if (in->nqueued < ODH_INPUT_QUEUE) {
        in->queued[in->nqueued] = code;
        in->turns[in->nqueued++] = turns;
    }
}

static void gesture(odh_input *in, int code, int value, double t)
{
    if (!odh_input_foreground(in)) { odh_input_disarm(in); return; }
    if (!odh_push_key(&in->push, code, value, t)) return;
    queue(in, code, 0);
}

/* What the helper sent since the last call. */
static void odh_poll_knob(odh_input *in, int use, double now)
{
    odh_knob_msg m;
    ssize_t n;
    if (!&odh_knob_fd || odh_knob_fd < 0) { in->knob = ODH_KNOB_NONE; return; }
    while ((n = read(odh_knob_fd, &m, sizeof(m))) == (ssize_t)sizeof(m)) {
        if (m.kind == ODH_KNOB_STATE) {
            if (use && m.code != in->knob) odh_input_disarm(in);
            in->knob = m.code;
        } else if (m.kind == ODH_KNOB_KEY && use && in->knob == ODH_KNOB_OURS)
            gesture(in, m.code, m.value, (unsigned)m.ms / 1e3);
        else if (m.kind == ODH_KNOB_TURN && use && in->knob == ODH_KNOB_OURS)
            queue(in, m.code, m.value);
        else if (m.kind == ODH_KNOB_DIAL) {
            in->dial_held = m.code;
            in->dial_report = now;
        }
    }
    if (n == 0) {                        /* the helper is gone */
        if (use) odh_input_disarm(in);
        close(odh_knob_fd);
        odh_knob_fd = -1;
        in->knob = ODH_KNOB_NONE;
        in->dial_report = -1e9;            /* let go for it below */
    }
}

/* Tell the helper we are alive, and take the dial back from one that stopped reporting. */
static void odh_heartbeat(odh_input *in)
{
    (void)in;
    if (&odh_knob_hb_fd && odh_knob_hb_fd >= 0 && write(odh_knob_hb_fd, "", 1) < 0) { }
}

static void odh_dial_watch(odh_input *in, double now)
{
    if (!in->dial_held || now - in->dial_report < ODH_DIAL_HELPER_STALE_S) return;
    in->dial_held = 0;
    if (&odh_knob_dial_fd && odh_knob_dial_fd >= 0 && ioctl(odh_knob_dial_fd, ODH_EVIOCGRAB, 0) == 0 && in->log)
        fprintf(in->log, "[odh] input %s: knob helper silent, dial given back\n", in->id);
}

/* hk_poll for the evdev nodes only, keeping what the socket path gives: a dial turn
 * comes back as its REL code with the signed detent sum (hk_poll reports every turn
 * as code -1, so apps could not tell the direction). Same class priority.
 * `knob`: the knob's keys count here too (no helper and no socket has them). */
static int odh_poll_evdev(odh_input *in, int knob, int *code, int *value)
{
    hk_watch *w = &in->ev;
    int i, rel_code = -1, rel_sum = 0;
    odh_best best = { HK_NONE, -1 };
    for (i = 0; i < w->nfd; i++) {
        struct hk_input_event ev[16];
        ssize_t n;
        while ((n = read(w->fd[i], ev, sizeof(ev))) > 0) {
            int j;
            for (j = 0; j < (int)(n / (ssize_t)sizeof(ev[0])); j++) {
                if (ev[j].type == 2 && ev[j].value != 0) {                           /* EV_REL turn */
                    rel_code = ev[j].code;
                    rel_sum += ev[j].value;
                }
                if (ev[j].type != 1) continue;
                if (hk_class(ev[j].code) != HK_KNOB) {
                    if (ev[j].value == 1) odh_offer(&best, ev[j].code);              /* EV_KEY press */
                } else if (knob)
                    gesture(in, ev[j].code, ev[j].value,
                            ev[j].tv.tv_sec + ev[j].tv.tv_usec / 1e6);
            }
        }
    }
    if (best.cls == HK_NONE && rel_sum != 0) {
        *code = rel_code; *value = rel_sum;
        return HK_KNOB;
    }
    *code = best.code; *value = 1;
    return best.cls;
}

/* run.log has presses only. Without the helper nothing tells us when the knob came up, so a
 * push has to wait until a long push can no longer follow. */
static int odh_poll_runlog(odh_input *in, int knob, double now, int *code)
{
    int cls;
    while ((cls = odh_log_next(&in->rl, code)) != HK_NONE) {
        if (cls != HK_KNOB) return cls;
        if (!knob) continue;
        if (*code == ODH_KEY_PUSH) { if (!in->require_release) in->log_push = now; continue; }
        if (*code == ODH_KEY_LONG) in->log_push = 0;
        return cls;
    }
    if (!knob || !in->log_push || now - in->log_push < ODH_PUSH_MAX_S) return HK_NONE;
    in->log_push = 0;
    *code = ODH_KEY_PUSH;
    return HK_KNOB;
}

int odh_input_poll(odh_input *in, odh_key *k)
{
    double now = odh_now();
    int code = -1, value = 1, cls, knob, stalled;
    stalled = in->last_poll && now - in->last_poll > ODH_INPUT_STALL_S;
    in->last_poll = now;
    odh_heartbeat(in);
    if (stalled || !odh_input_foreground(in)) odh_input_disarm(in);
    memset(k, 0, sizeof(*k));
    if (in->fd >= 0 && now >= in->next_sub) {
        int up = odh_subscribe(in, "SUB 1");
        if (up != in->socket_up && in->log)
            fprintf(in->log, "[odh] input %s: key-event socket %s\n", in->id, up ? "up (only source)" : "down (evdev + run.log)");
        if (up != in->socket_up) odh_input_disarm(in);
        in->socket_up = up;
        in->next_sub = now + ODH_INPUT_RESUB_S;
    }
    while (in->fd >= 0) {
        char buf[160], src[8];
        unsigned long seq;
        long ms = 0;
        ssize_t r = recv(in->fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
        if (r <= 0) break;
        buf[r] = 0;
        if (odh_input_parse(buf, &seq, src, sizeof(src), &k->code, &k->value, &k->cls)) continue;
        if (in->last_seq && seq > in->last_seq + 1) in->gaps += seq - in->last_seq - 1;
        if (in->last_seq && seq != in->last_seq + 1) odh_input_disarm(in);
        in->last_seq = seq;
        in->last_socket_event = now;
        if (stalled && k->cls == HK_KNOB) continue;
        if (!strcmp(src, "dial")) { }                          /* presses and dial detents only */
        else if (k->cls == HK_KNOB) {
            if (!odh_input_foreground(in)) { odh_input_disarm(in); continue; }
            sscanf(buf, "%*s %*s %ld", &ms);
            if (!odh_push_key(&in->push, k->code, k->value, ms / 1e3)) continue;
            k->value = 1;
        } else if (k->value != 1) continue;
        snprintf(k->source, sizeof(k->source), "socket");
        if (odh_accept(in, k)) return 1;
    }
    odh_poll_knob(in, !in->socket_up, now);
    odh_dial_watch(in, now);
    knob = in->knob == ODH_KNOB_NONE || in->knob == ODH_KNOB_REFUSED;
    cls = odh_poll_evdev(in, knob && !in->socket_up, &code, &value);   /* always drained */
    if (stalled || in->knob == ODH_KNOB_YIELD) {      /* drained above, and not for us */
        odh_input_disarm(in);
        if (cls == HK_KNOB) cls = HK_NONE;
    }
    if (cls != HK_NONE && !in->socket_up) {
        if (cls != HK_KNOB) odh_input_disarm(in);
        k->cls = cls; k->code = code; k->value = value;
        snprintf(k->source, sizeof(k->source), "evdev");
        if (odh_accept(in, k)) return 1;
    }
    if (in->nqueued && !in->socket_up) {
        k->cls = HK_KNOB; k->code = in->queued[0]; k->value = in->turns[0] ? in->turns[0] : 1;
        in->nqueued--;
        memmove(in->queued, in->queued + 1, in->nqueued * sizeof(in->queued[0]));
        memmove(in->turns, in->turns + 1, in->nqueued * sizeof(in->turns[0]));
        snprintf(k->source, sizeof(k->source), "%s", knob ? "evdev" : "knob");
        if (odh_accept(in, k)) return 1;
    }
    /* always drained, so old lines never pile up */
    while ((cls = odh_poll_runlog(in, knob, now, &code)) != HK_NONE) {
        if (in->socket_up || now - in->last_socket_event <= ODH_INPUT_SOCKET_FRESH_S) continue;
        k->cls = cls; k->code = code; k->value = 1;
        snprintf(k->source, sizeof(k->source), "runlog");
        if (odh_accept(in, k)) return 1;
    }
    return 0;
}

void odh_input_close(odh_input *in)
{
    if (in->fd >= 0) {
        odh_subscribe(in, "UNSUB");
        close(in->fd);
        in->fd = -1;
        unlink(in->path);
    }
    hk_close(&in->ev);
    hk_close(&in->rl);
}
