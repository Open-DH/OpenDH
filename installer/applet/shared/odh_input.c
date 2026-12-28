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
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "odh_input.h"
#include "odh_keysock.h"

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

/* hk_poll for the evdev nodes only, keeping what the socket path gives: a dial turn
 * comes back as its REL code with the signed detent sum (hk_poll reports every turn
 * as code -1, so apps could not tell the direction). Same class priority. */
static int odh_poll_evdev(hk_watch *w, int *code, int *value)
{
    int i, best = HK_NONE, best_code = -1, rel_code = -1, rel_sum = 0;
    for (i = 0; i < w->nfd; i++) {
        struct hk_input_event ev[16];
        ssize_t n;
        while ((n = read(w->fd[i], ev, sizeof(ev))) > 0) {
            int j;
            for (j = 0; j < (int)(n / (ssize_t)sizeof(ev[0])); j++) {
                int c = HK_NONE;
                if (ev[j].type == 1 && ev[j].value == 1) c = hk_class(ev[j].code);   /* EV_KEY press */
                if (ev[j].type == 2 && ev[j].value != 0) {                           /* EV_REL turn */
                    rel_code = ev[j].code;
                    rel_sum += ev[j].value;
                    continue;
                }
                if (c > best) { best = c; best_code = ev[j].code; }
            }
        }
    }
    if (best == HK_NONE && rel_sum != 0) {
        *code = rel_code; *value = rel_sum;
        return HK_KNOB;
    }
    *code = best_code; *value = 1;
    return best;
}

int odh_input_poll(odh_input *in, odh_key *k)
{
    double now = odh_now();
    int code = -1, value = 1, cls;
    memset(k, 0, sizeof(*k));
    if (in->fd >= 0 && now >= in->next_sub) {
        int up = odh_subscribe(in, "SUB 1");
        if (up != in->socket_up && in->log)
            fprintf(in->log, "[odh] input %s: key-event socket %s\n", in->id, up ? "up (only source)" : "down (evdev + run.log)");
        in->socket_up = up;
        in->next_sub = now + ODH_INPUT_RESUB_S;
    }
    while (in->fd >= 0) {
        char buf[160], src[8];
        unsigned long seq;
        ssize_t r = recv(in->fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
        if (r <= 0) break;
        buf[r] = 0;
        if (odh_input_parse(buf, &seq, src, sizeof(src), &k->code, &k->value, &k->cls)) continue;
        if (in->last_seq && seq > in->last_seq + 1) in->gaps += seq - in->last_seq - 1;
        in->last_seq = seq;
        in->last_socket_event = now;
        if (k->value != 1 && strcmp(src, "dial")) continue;   /* presses (and dial detents) only */
        snprintf(k->source, sizeof(k->source), "socket");
        if (odh_accept(in, k)) return 1;
    }
    cls = odh_poll_evdev(&in->ev, &code, &value);   /* always drained */
    if (cls != HK_NONE && !in->socket_up) {
        k->cls = cls; k->code = code; k->value = value;
        snprintf(k->source, sizeof(k->source), "evdev");
        if (odh_accept(in, k)) return 1;
    }
    code = -1;
    cls = hk_poll(&in->rl, &code);        /* always drained, so old lines never pile up */
    if (cls != HK_NONE && !in->socket_up && now - in->last_socket_event > ODH_INPUT_SOCKET_FRESH_S) {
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
