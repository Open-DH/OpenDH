/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#include "ocbm.h"

#define HDR 16
#define VERSION 1
#define CH_CTRL 0x0000
#define CH_MGMT 0x0040
#define CT_HELLO 0x01
#define CT_HELLO_ACK 0x02
#define MGMT_GET_INFO 0x01
#define MGMT_SET_POLICY 0x07
#define MGMT_INFO 0x81
#define MGMT_ACK 0x82
#define MAX_PAYLOAD 65536

static const unsigned char MAGIC[4] = { 0x4D, 0x42, 0x43, 0x4F };   /* u32 0x4F43424D, LE */

static void put32(unsigned char *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static uint32_t get32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static unsigned char hcheck(const unsigned char *h)
{
    unsigned char x = 0;
    int i;
    for (i = 0; i < 11; i++) x ^= h[i];
    return x;
}

static long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec * 1000L + tv.tv_usec / 1000;
}

void ocbm_attach(ocbm_link *l, int fd)
{
    memset(l, 0, sizeof(*l));
    l->fd = fd;
    l->timeout_ms = 1000;
}

int ocbm_open_unix(ocbm_link *l, const char *path)
{
    struct sockaddr_un a;
    int fd;
    ocbm_attach(l, -1);
    if (strlen(path) >= sizeof(a.sun_path)) return OCBM_EIO;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return OCBM_EIO;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, path);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0) { close(fd); return OCBM_EIO; }
    l->fd = fd;
    return OCBM_OK;
}

void ocbm_close(ocbm_link *l)
{
    if (l->fd >= 0) close(l->fd);
    l->fd = -1;
    l->caps = 0;
}

static int send_frame(ocbm_link *l, uint16_t ch, const unsigned char *pl, size_t n)
{
    unsigned char f[HDR + 128];
    if (l->fd < 0 || n > sizeof(f) - HDR) return OCBM_EIO;
    memcpy(f, MAGIC, 4);
    put32(f + 4, (uint32_t)n);
    f[8] = ch;
    f[9] = ch >> 8;
    f[10] = 3;                                   /* SOM | EOM */
    f[11] = hcheck(f);
    put32(f + 12, l->seq++);
    memcpy(f + HDR, pl, n);
    return send(l->fd, f, HDR + n, MSG_NOSIGNAL) == (ssize_t)(HDR + n) ? OCBM_OK : OCBM_EIO;
}

static int read_all(ocbm_link *l, unsigned char *p, size_t n, long deadline)
{
    while (n) {
        struct pollfd pf = { l->fd, POLLIN, 0 };
        long left = deadline - now_ms();
        ssize_t r;
        if (left <= 0 || poll(&pf, 1, (int)left) <= 0) return OCBM_EIO;
        r = read(l->fd, p, n);
        if (r <= 0) return OCBM_EIO;
        p += r;
        n -= (size_t)r;
    }
    return OCBM_OK;
}

/* Next unfragmented frame on `ch` whose first payload byte is `want`; other frames are skipped. */
static int recv_reply(ocbm_link *l, uint16_t ch, unsigned char want, unsigned char *out, size_t cap, size_t *n)
{
    static unsigned char pl[MAX_PAYLOAD];
    long deadline = now_ms() + l->timeout_ms;
    unsigned char h[HDR];
    size_t have = 0;
    for (;;) {
        uint32_t len;
        if (read_all(l, h + have, HDR - have, deadline) != OCBM_OK) return OCBM_EIO;
        have = HDR;
        if (memcmp(h, MAGIC, 4) || h[11] != hcheck(h) || get32(h + 4) > MAX_PAYLOAD) {
            memmove(h, h + 1, --have);          /* resync on the next byte */
            continue;
        }
        len = get32(h + 4);
        if (read_all(l, pl, len, deadline) != OCBM_OK) return OCBM_EIO;
        have = 0;
        if ((uint16_t)(h[8] | h[9] << 8) != ch || (h[10] & 3) != 3 || !len || pl[0] != want) continue;
        if (len > cap) return OCBM_ETOOBIG;
        memcpy(out, pl, len);
        *n = len;
        return OCBM_OK;
    }
}

int ocbm_hello(ocbm_link *l, uint32_t instance)
{
    unsigned char pl[6] = { CT_HELLO, VERSION }, r[64];
    size_t n;
    int rc;
    put32(pl + 2, instance ? instance : 1);
    if ((rc = send_frame(l, CH_CTRL, pl, sizeof(pl))) != OCBM_OK) return rc;
    if ((rc = recv_reply(l, CH_CTRL, CT_HELLO_ACK, r, sizeof(r), &n)) != OCBM_OK) return rc;
    if (n < 7) return OCBM_EIO;
    if (r[1] != VERSION) return OCBM_EVERSION;
    l->caps = get32(r + 2);
    return OCBM_OK;
}

int ocbm_get_info(ocbm_link *l, char *json, size_t cap)
{
    static unsigned char r[OCBM_INFO_MAX];
    unsigned char verb = MGMT_GET_INFO;
    size_t n;
    int rc;
    if ((rc = send_frame(l, CH_MGMT, &verb, 1)) != OCBM_OK) return rc;
    if ((rc = recv_reply(l, CH_MGMT, MGMT_INFO, r, sizeof(r), &n)) != OCBM_OK) return rc;
    if (n - 1 >= cap) return OCBM_ETOOBIG;
    memcpy(json, r + 1, n - 1);
    json[n - 1] = 0;
    return OCBM_OK;
}

int ocbm_set_autoconnect(ocbm_link *l, int on)
{
    char body[64];
    unsigned char r[16];
    size_t n;
    int len, rc;
    if (!(l->caps & OCBM_CAP_PHONE_POLICY)) return OCBM_EUNSUPPORTED;
    /* No "order" key: leave the adapter's phone priority as it is. */
    len = snprintf(body + 1, sizeof(body) - 1, "{\"autoConnect\":%s}", on ? "true" : "false");
    body[0] = MGMT_SET_POLICY;
    if ((rc = send_frame(l, CH_MGMT, (unsigned char *)body, (size_t)len + 1)) != OCBM_OK) return rc;
    if ((rc = recv_reply(l, CH_MGMT, MGMT_ACK, r, sizeof(r), &n)) != OCBM_OK) return rc;
    return n >= 3 && r[1] == MGMT_SET_POLICY && r[2] == 0 ? OCBM_OK : OCBM_ENAK;
}

const char *ocbm_error(int rc)
{
    switch (rc) {
    case OCBM_OK: return "ok";
    case OCBM_EVERSION: return "unsupported version";
    case OCBM_ENAK: return "adapter refused";
    case OCBM_EUNSUPPORTED: return "not supported by adapter";
    case OCBM_ETOOBIG: return "reply too large";
    default: return "disconnected";
    }
}
