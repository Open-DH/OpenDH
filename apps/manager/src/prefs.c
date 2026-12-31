/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* prefs.c - see prefs.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "prefs.h"

/* ---------------------------------------------------------------- sha-256 --- */

typedef struct { uint32_t h[8]; uint64_t len; unsigned char block[64]; size_t used; } sha;

static uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha_block(sha *s, const unsigned char *p)
{
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
    uint32_t w[64], v[8], t1, t2;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
               (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (; i < 64; i++)
        w[i] = w[i - 16] + w[i - 7] +
               (ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3)) +
               (ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10));
    memcpy(v, s->h, sizeof(v));
    for (i = 0; i < 64; i++) {
        t1 = v[7] + (ror(v[4], 6) ^ ror(v[4], 11) ^ ror(v[4], 25)) +
             ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
        t2 = (ror(v[0], 2) ^ ror(v[0], 13) ^ ror(v[0], 22)) +
             ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof(v[0]));
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (i = 0; i < 8; i++) s->h[i] += v[i];
}

static void sha_add(sha *s, const unsigned char *p, size_t n)
{
    s->len += n;
    while (n) {
        size_t take = 64 - s->used;
        if (take > n) take = n;
        memcpy(s->block + s->used, p, take);
        s->used += take;
        p += take;
        n -= take;
        if (s->used == 64) { sha_block(s, s->block); s->used = 0; }
    }
}

static void sha_end(sha *s, char out[65])
{
    uint64_t bits = s->len * 8;
    unsigned char pad = 0x80, zero = 0, tail[8];
    int i;
    sha_add(s, &pad, 1);
    while (s->used != 56) sha_add(s, &zero, 1);
    for (i = 0; i < 8; i++) tail[i] = (unsigned char)(bits >> (56 - 8 * i));
    sha_add(s, tail, 8);
    for (i = 0; i < 8; i++) snprintf(out + 8 * i, 9, "%08x", (unsigned)s->h[i]);
}

/* Regular files only, never through a link, never blocking on a pipe. */
static int open_regular(const char *path)
{
    struct stat st;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -1;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return -1; }
    return fd;
}

int pf_digest(const char *path, char out[65])
{
    static unsigned char buf[65536];
    sha s = { { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 }, 0, { 0 }, 0 };
    ssize_t got;
    int fd = open_regular(path);
    out[0] = 0;
    if (fd < 0) return -1;
    while ((got = read(fd, buf, sizeof(buf))) != 0) {
        if (got < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        sha_add(&s, buf, (size_t)got);
    }
    close(fd);
    sha_end(&s, out);
    return 0;
}

/* ----------------------------------------------------------------- parse --- */

typedef struct { const char *p, *end; } in;

static void space(in *s)
{
    while (s->p < s->end && (*s->p == ' ' || *s->p == '\t' || *s->p == '\n' || *s->p == '\r'))
        s->p++;
}

static int take(in *s, char c)
{
    space(s);
    if (s->p >= s->end || *s->p != c) return 0;
    s->p++;
    return 1;
}

/* A string of printable ASCII with no escapes: nothing valid here needs one. */
static int string(in *s, char *out, size_t n)
{
    size_t used = 0;
    if (!take(s, '"')) return 0;
    while (s->p < s->end && *s->p != '"') {
        unsigned char c = (unsigned char)*s->p++;
        if (c < 0x20 || c > 0x7e || c == '\\' || used + 1 >= n) return 0;
        out[used++] = (char)c;
    }
    out[used] = 0;
    return take(s, '"');
}

static int component_id(const char *id)
{
    const char *p;
    if (!((*id >= 'a' && *id <= 'z') || (*id >= 'A' && *id <= 'Z') ||
          (*id >= '0' && *id <= '9'))) return 0;
    for (p = id; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
              *p == '.' || *p == '_' || *p == '-')) return 0;
    return 1;
}

static int list(in *s, pf_hint *h)
{
    int i;
    if (!take(s, '[')) return 0;
    do {
        if (h->count >= MG_MAX_APPS || !string(s, h->id[h->count], sizeof(h->id[0])) ||
            !component_id(h->id[h->count])) return 0;
        for (i = 0; i < h->count; i++)
            if (!strcmp(h->id[i], h->id[h->count])) return 0;
        h->count++;
    } while (take(s, ','));
    return take(s, ']');
}

int pf_parse(const char *buf, size_t n, pf_hint *h)
{
    in s = { buf, buf + n };
    char key[24], text[80];
    int seen = 0, bit;
    memset(h, 0, sizeof(*h));
    if (n > PF_MAX_BYTES || !take(&s, '{')) return -1;
    do {
        if (!string(&s, key, sizeof(key)) || !take(&s, ':')) return -1;
        bit = !strcmp(key, "format") ? 1 : !strcmp(key, "bundle_sha256") ? 2 :
              !strcmp(key, "requested") ? 4 : 0;
        if (!bit || (seen & bit)) return -1;
        seen |= bit;
        if (bit == 4) {
            if (!list(&s, h)) return -1;
        } else {
            if (!string(&s, text, sizeof(text))) return -1;
            if (bit == 1) {
                if (strcmp(text, "opendh-selection/1")) return -1;
            } else {
                if (strlen(text) != 64 || strspn(text, "0123456789abcdef") != 64) return -1;
                memcpy(h->digest, text, 65);
            }
        }
    } while (take(&s, ','));
    if (seen != 7 || !take(&s, '}')) return -1;
    space(&s);
    return s.p == s.end ? 0 : -1;
}

int pf_sidecar(const char *package, char *out, size_t n)
{
    const char *slash = strrchr(package, '/');
    int len;
    if (!slash) return -1;
    len = snprintf(out, n, "%.*s/%s", (int)(slash - package), package, PF_NAME);
    return len > 0 && (size_t)len < n ? 0 : -1;
}

int pf_present(const char *package)
{
    char path[MG_PATH + 32];
    struct stat st;
    return pf_sidecar(package, path, sizeof(path)) == 0 && lstat(path, &st) == 0;
}

int pf_load(const char *package, pf_hint *h)
{
    char path[MG_PATH + 32], buf[PF_MAX_BYTES + 1];
    size_t used = 0;
    ssize_t got = 1;
    int fd;
    if (pf_sidecar(package, path, sizeof(path)) != 0) return -1;
    fd = open_regular(path);
    if (fd < 0) return -1;
    while (used < sizeof(buf) && got != 0) {
        got = read(fd, buf + used, sizeof(buf) - used);
        if (got < 0) {
            if (errno == EINTR) { got = 1; continue; }
            close(fd);
            return -1;
        }
        used += (size_t)got;
    }
    close(fd);
    return pf_parse(buf, used, h);
}

/* ---------------------------------------------------------------- select --- */

static int refuse(char *why, size_t n, const char *fmt, const char *a, const char *b)
{
    snprintf(why, n, fmt, a, b);
    return -1;
}

int pf_select(const mg_catalog *c, const char *package, const char *digest,
              const pf_hint *h, pf_choice *out, char *why, size_t n)
{
    const mg_package *pkg = NULL;
    const char *blocker = mg_change_blocker(c);
    mg_plan plan;
    int i, k;
    memset(out, 0, sizeof(*out));
    if (n) why[0] = 0;
    if (blocker) return refuse(why, n, "%s%s", blocker, "");
    for (i = 0; i < c->pkg_count; i++)
        if (!strcmp(c->pkgs[i].path, package)) {
            if (pkg) return refuse(why, n, "%s%s", "The update file is listed twice.", "");
            pkg = &c->pkgs[i];
        }
    if (!pkg || strcmp(pkg->status, "ok"))
        return refuse(why, n, "%s%s", "The update file was not accepted.", "");
    if (strcmp(pkg->sha256, digest) || strcmp(h->digest, digest))
        return refuse(why, n, "%s%s", "They were saved for a different update file.", "");
    for (k = 0; k < h->count; k++) {
        const mg_app *a;
        i = mg_find(c, h->id[k]);
        if (i < 0) return refuse(why, n, "%s is not on this drive.%s", h->id[k], "");
        a = &c->apps[i];
        if (mg_app_category(a) == MG_CAT_DEV || mg_app_category(a) == MG_CAT_HIDDEN)
            return refuse(why, n, "%s is unavailable.%s", a->name, "");
        if (!strcmp(a->status, "older"))
            return refuse(why, n, "%s here is newer than the one on the drive.%s", a->name, "");
        if (strcmp(a->package, package) || !a->available[0])
            return refuse(why, n, "%s is not offered by this update file.%s", a->name, "");
        if (mg_installed(a) && !mg_version_cmp(a->installed, a->available)) {
            out->current++;
            continue;
        }
        if (!a->compatible || !mg_can_get(a))
            return refuse(why, n, "%s cannot be installed on this car.%s", a->name, "");
        out->picked[i] = 1;
        out->chosen++;
    }
    if (!out->chosen)
        return refuse(why, n, "%s%s", "Everything you chose is already installed.", "");
    mg_resolve(c, out->picked, &plan);
    if (plan.blocker[0]) return refuse(why, n, "%s%s", plan.blocker, "");
    for (k = 0; k < plan.count; k++)
        if (plan.added_for[k] >= 0)
            return refuse(why, n, "%s needs %s, which you did not choose.",
                          c->apps[plan.added_for[k]].name, c->apps[plan.app[k]].name);
    return 0;
}
