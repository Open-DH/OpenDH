/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * odh_keysock.h - key-event publisher, contracts/key-events.md v1.0 (App Kit M4).
 *
 * Header-only so the CarPlay frontend can take it with one include (its build copies
 * this file and odh_hardkeys.h into the tree, as it does odh_input_lease.h). The
 * frontend's keys thread is the only caller:
 *
 *   static odh_keysock g_ks;                    // once
 *   odh_keysock_open(&g_ks, ODH_KEYSOCK_PATH);  // failure is harmless: publishing no-ops
 *   ... poll() also g_ks.fd; when readable: odh_keysock_service(&g_ks);
 *   ... per decoded event: odh_keysock_publish(&g_ks, "keys", ev.code, ev.value);
 *
 * Rules (key-events.md): subscribers register with "SUB 1 <path>" (re-sent every few
 * seconds, idempotent) and leave with "UNSUB <path>"; each event goes to every
 * subscriber with MSG_DONTWAIT; a subscriber is dropped after 3 failed sends or at once
 * when its socket is gone. Nothing here blocks or allocates. At most ODH_KEYSOCK_MAX
 * subscribers; a full table refuses new ones (logged once by the caller if wanted).
 */
#ifndef ODH_KEYSOCK_H
#define ODH_KEYSOCK_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "odh_hardkeys.h"

#ifndef ODH_KEYSOCK_PATH
#define ODH_KEYSOCK_PATH "/tmp/opendh/keys"
#endif
#define ODH_KEYSOCK_MAX 8
#define ODH_KEYSOCK_MAGIC "ODHK1"

typedef struct {
    int fd;
    unsigned long seq;
    int n;
    struct sockaddr_un sub[ODH_KEYSOCK_MAX];
    int fails[ODH_KEYSOCK_MAX];
    unsigned long sent, dropped_subs;
} odh_keysock;

/* "knob", "wheel", "nav", "home" (hk_class) for a hard key; dial rotation is "knob". */
static inline const char *odh_keyev_class(const char *source, int code)
{
    int c;
    if (source && !strcmp(source, "dial")) return "knob";
    c = hk_class(code);
    return c == HK_HOME ? "home" : c == HK_KNOB ? "knob" : c == HK_WHEEL ? "wheel" : "nav";
}

static inline int odh_keysock_open(odh_keysock *k, const char *path)
{
    struct sockaddr_un a;
    memset(k, 0, sizeof(*k));
    k->fd = -1;
    if (!path || strlen(path) >= sizeof(a.sun_path)) return -1;
    mkdir("/tmp/opendh", 0777);
    chmod("/tmp/opendh", 0777);
    unlink(path);
    k->fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (k->fd < 0) return -1;
    fcntl(k->fd, F_SETFD, FD_CLOEXEC);
    fcntl(k->fd, F_SETFL, fcntl(k->fd, F_GETFL) | O_NONBLOCK);
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, path);
    if (bind(k->fd, (struct sockaddr *)&a, sizeof(a)) != 0) { close(k->fd); k->fd = -1; return -1; }
    chmod(path, 0666);
    return 0;
}

static inline void odh_keysock_drop(odh_keysock *k, int i)
{
    k->sub[i] = k->sub[k->n - 1];
    k->fails[i] = k->fails[k->n - 1];
    k->n--;
    k->dropped_subs++;
}

/* Drain registration datagrams. Call when the fd polls readable and before publishing. */
static inline void odh_keysock_service(odh_keysock *k)
{
    char buf[160];
    int guard = 64;
    if (k->fd < 0) return;
    while (guard-- > 0) {
        ssize_t r = recv(k->fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
        const char *p = NULL;
        int unsub = 0, i;
        if (r <= 0) break;
        buf[r] = 0;
        buf[strcspn(buf, "\r\n")] = 0;
        if (!strncmp(buf, "SUB 1 ", 6)) p = buf + 6;
        else if (!strncmp(buf, "UNSUB ", 6)) { p = buf + 6; unsub = 1; }
        if (!p || *p != '/' || strlen(p) >= sizeof(k->sub[0].sun_path)) continue;
        for (i = 0; i < k->n; i++)
            if (!strcmp(k->sub[i].sun_path, p)) break;
        if (unsub) { if (i < k->n) odh_keysock_drop(k, i); continue; }
        if (i < k->n) { k->fails[i] = 0; continue; }       /* refresh */
        if (k->n >= ODH_KEYSOCK_MAX) continue;
        memset(&k->sub[k->n], 0, sizeof(k->sub[0]));
        k->sub[k->n].sun_family = AF_UNIX;
        strcpy(k->sub[k->n].sun_path, p);
        k->fails[k->n] = 0;
        k->n++;
    }
}

/* One event to every subscriber. value: 1 press, 0 release, 2 repeat; dial: detents. */
static inline void odh_keysock_publish(odh_keysock *k, const char *source, int code, int value)
{
    char line[128];
    struct timespec ts;
    int len, i;
    if (k->fd < 0) return;
    odh_keysock_service(k);
    if (k->n == 0) { k->seq++; return; }      /* keep seq gaps meaningful only per subscriber */
    clock_gettime(CLOCK_MONOTONIC, &ts);
    len = snprintf(line, sizeof(line), ODH_KEYSOCK_MAGIC " %lu %ld %s %d %d %s\n", ++k->seq,
                   (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L, source, code, value,
                   odh_keyev_class(source, code));
    if (len <= 0 || len >= (int)sizeof(line)) return;
    for (i = 0; i < k->n; i++) {
        if (sendto(k->fd, line, (size_t)len, MSG_DONTWAIT | MSG_NOSIGNAL, (struct sockaddr *)&k->sub[i],
                   sizeof(k->sub[i])) == len) {
            k->fails[i] = 0;
            k->sent++;
            continue;
        }
        if (errno == ECONNREFUSED || errno == ENOENT || ++k->fails[i] >= 3) {
            odh_keysock_drop(k, i);
            i--;
        }
    }
}

static inline void odh_keysock_close(odh_keysock *k, const char *path)
{
    if (k->fd >= 0) close(k->fd);
    k->fd = -1;
    if (path) unlink(path);
}

#endif
