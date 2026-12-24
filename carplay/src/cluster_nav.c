/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* CarPlay -> cluster/HUD navigation adapter, v5.2. See cluster_nav.h and
 * cluster/PROTOCOL.md. Core = port of cluster/model/adapter_model.py.
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#define _BSD_SOURCE
#include "cluster_nav.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <net/if.h>
#include <linux/can.h>
#include <linux/can/raw.h>

#ifndef CN_DBUS_SEND
#define CN_DBUS_SEND "dbus-send"
#endif
#ifndef CN_DBUS_MONITOR
#define CN_DBUS_MONITOR "dbus-monitor"
#endif
#ifndef CN_SEND_TIMEOUT_MS
#define CN_SEND_TIMEOUT_MS 3000
#endif
#ifndef CN_FACTORY_STALE_MS
#define CN_FACTORY_STALE_MS 5000   /* AppNavi calls SetETAInfo about 1 Hz even when idle */
#endif
#define CN_CAN_PER_S 10   /* v2: 0x123 beside 0x115, plus answers to the factory's idle frames */
#define CN_TP_PER_S 2

#define NEAR_M 483
#define BAR_SCALE_M 483
#define UNIT_MI 2
#define UNIT_FT 3
#define UNIT_M 0    /* metric codes: read from the factory navigation, not seen on a cluster */
#define UNIT_KM 1

static int cn_metric;   /* 0 miles and feet, 1 km and metres; set before the threads start */

void cluster_nav_set_metric(int metric) { cn_metric = metric ? 1 : 0; }
int cluster_nav_metric(void) { return cn_metric; }

static const uint8_t IDLE_115[8] = {0x08, 0, 0, 0, 0, 0x0A, 0, 0xF0};
static const uint8_t CLR_123[8] = {0, 0, 0, 0xC0, 0xFF, 0xFF, 0x0F, 0x64};
static const uint8_t CLR_506[8] = {0xFF, 0xFF, 0xFF, 0x02, 0xFF, 0xFF, 0x0F, 0};
static const uint8_t TP_CROSS_CLEAR[6] = {0x04, 0x9B, 0x03, 0xF0, 0, 0};
static const uint8_t TP_DEST_EMPTY[7] = {0x04, 0x9B, 0x04, 0xF4, 0, 0, 0};
static const uint8_t NOBAR_123[8] = {0, 0, 0, 0xC0, 0xFF, 0xFF, 0x0F, 0xFF};

/* ================================================================= core: JSON */

typedef struct { const char *p, *e; } cur_t;

static void ws(cur_t *c)
{
    while (c->p < c->e && (*c->p == ' ' || *c->p == '\t' || *c->p == '\n' || *c->p == '\r')) c->p++;
}

static int hexv(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static void put16(uint16_t *out, int cap, int *k, uint32_t u)
{
    if (out && *k < cap) out[*k] = (uint16_t)u;
    (*k)++;
}

/* String at c->p into UTF-16 code units (escapes kept as code units, UTF-8 decoded). */
static int pstr(cur_t *c, uint16_t *out, int cap, int *n)
{
    int k = 0;
    if (c->p >= c->e || *c->p != '"') return -1;
    c->p++;
    while (c->p < c->e) {
        unsigned char ch = (unsigned char)*c->p++;
        uint32_t cp;
        if (ch == '"') {
            if (n) *n = k < cap ? k : cap;
            return 0;
        }
        if (ch == '\\') {
            char x;
            if (c->p >= c->e) return -1;
            x = *c->p++;
            switch (x) {
            case '"': cp = '"'; break;
            case '\\': cp = '\\'; break;
            case '/': cp = '/'; break;
            case 'b': cp = 8; break;
            case 'f': cp = 12; break;
            case 'n': cp = 10; break;
            case 'r': cp = 13; break;
            case 't': cp = 9; break;
            case 'u': {
                int i;
                if (c->e - c->p < 4) return -1;
                cp = 0;
                for (i = 0; i < 4; i++) {
                    int h = hexv(c->p[i]);
                    if (h < 0) return -1;
                    cp = cp * 16 + (uint32_t)h;
                }
                c->p += 4;
                put16(out, cap, &k, cp);
                continue;
            }
            default: return -1;
            }
        } else if (ch < 0x80) {
            cp = ch;
        } else {
            int extra, j;
            if ((ch & 0xE0) == 0xC0) { cp = ch & 0x1F; extra = 1; }
            else if ((ch & 0xF0) == 0xE0) { cp = ch & 0x0F; extra = 2; }
            else if ((ch & 0xF8) == 0xF0) { cp = ch & 0x07; extra = 3; }
            else { cp = 0xFFFD; extra = 0; }
            for (j = 0; j < extra; j++) {
                if (c->p >= c->e || ((unsigned char)*c->p & 0xC0) != 0x80) { cp = 0xFFFD; break; }
                cp = (cp << 6) | ((unsigned char)*c->p++ & 0x3F);
            }
        }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            put16(out, cap, &k, 0xD800 | (cp >> 10));
            put16(out, cap, &k, 0xDC00 | (cp & 0x3FF));
        } else {
            put16(out, cap, &k, cp);
        }
    }
    return -1;
}

static int pnum(cur_t *c, long *v)
{
    char buf[40];
    size_t n = 0;
    char *end;
    double d;
    while (c->p < c->e && n < sizeof(buf) - 1 && strchr("+-0123456789.eE", *c->p)) buf[n++] = *c->p++;
    if (!n) return -1;
    buf[n] = 0;
    d = strtod(buf, &end);
    if (*end) return -1;
    *v = (long)floor(d + 0.5);
    return 0;
}

static int skip_value(cur_t *c)
{
    ws(c);
    if (c->p >= c->e) return -1;
    if (*c->p == '"') return pstr(c, NULL, 0, NULL);
    if (*c->p == '{' || *c->p == '[') {
        int depth = 0;
        while (c->p < c->e) {
            char ch = *c->p;
            if (ch == '"') { if (pstr(c, NULL, 0, NULL)) return -1; continue; }
            c->p++;
            if (ch == '{' || ch == '[') depth++;
            else if (ch == '}' || ch == ']') { if (--depth == 0) return 0; }
        }
        return -1;
    }
    if (c->e - c->p >= 4 && (!strncmp(c->p, "true", 4) || !strncmp(c->p, "null", 4))) { c->p += 4; return 0; }
    if (c->e - c->p >= 5 && !strncmp(c->p, "false", 5)) { c->p += 5; return 0; }
    { long dummy; return pnum(c, &dummy); }
}

static int key_is(const uint16_t *k, int n, const char *s)
{
    int i;
    if ((int)strlen(s) != n) return 0;
    for (i = 0; i < n; i++) if (k[i] != (unsigned char)s[i]) return 0;
    return 1;
}

int cn_parse(const char *json, size_t len, cn_msg_t *m)
{
    cur_t c;
    memset(m, 0, sizeof(*m));
    while (len && (json[len - 1] == 0 || json[len - 1] == ' ' || json[len - 1] == '\n' || json[len - 1] == '\r')) len--;
    c.p = json;
    c.e = json + len;
    ws(&c);
    if (c.p >= c.e || *c.p++ != '{') return -1;
    ws(&c);
    if (c.p < c.e && *c.p == '}') { c.p++; ws(&c); return c.p == c.e ? 0 : -1; }
    for (;;) {
        uint16_t key[40];
        int kn = 0;
        long *num = NULL;
        int *has = NULL;
        ws(&c);
        if (pstr(&c, key, 40, &kn)) return -1;
        ws(&c);
        if (c.p >= c.e || *c.p++ != ':') return -1;
        ws(&c);
        if (key_is(key, kn, "NaviStatus")) { num = &m->status; has = &m->has_status; }
        else if (key_is(key, kn, "NaviRemainDistance")) { num = &m->remain; has = &m->has_remain; }
        else if (key_is(key, kn, "NaviManeuverType")) { num = &m->type; has = &m->has_type; }
        else if (key_is(key, kn, "NaviDistanceToDestination")) { num = &m->dist; has = &m->has_dist; }
        else if (key_is(key, kn, "NaviTimeToDestination")) { num = &m->time; has = &m->has_time; }
        if (num && *has) num = NULL;   /* a repeated key keeps its first value (adapter_model.parse) */
        if (num && c.p < c.e && (*c.p == '-' || (*c.p >= '0' && *c.p <= '9'))) {
            if (pnum(&c, num)) return -1;
            *has = 1;
        } else if (key_is(key, kn, "NaviRoadName") && !m->has_road && c.p < c.e && *c.p == '"') {
            if (pstr(&c, m->road, CN_TEXT_MAX, &m->road_len)) return -1;
            m->has_road = 1;
        } else if (key_is(key, kn, "NaviDestinationName") && !m->has_dest && c.p < c.e && *c.p == '"') {
            if (pstr(&c, m->dest, CN_TEXT_MAX, &m->dest_len)) return -1;
            m->has_dest = 1;
        } else if (skip_value(&c)) {
            return -1;
        }
        ws(&c);
        if (c.p >= c.e) return -1;
        if (*c.p == ',') { c.p++; continue; }
        if (*c.p == '}') { c.p++; ws(&c); return c.p == c.e ? 0 : -1; }
        return -1;
    }
}

/* ============================================================== core: encoders */

void cn_format_distance(long m, int *unit, long *whole, int *tenths)
{
    if (m < 0) m = 0;
    if (cn_metric) {   /* the factory navigation's metric rounding (adapter_model.format_distance) */
        *tenths = 0;
        if (m == 0) { *unit = UNIT_M; *whole = 0; return; }
        if (m <= 7) { *unit = UNIT_M; *whole = 5; return; }
        if (m <= 9) { *unit = UNIT_M; *whole = 10; return; }
        if (m <= 299) { *unit = UNIT_M; *whole = m / 10 * 10; return; }
        if (m <= 949) { *unit = UNIT_M; *whole = (m + 50) / 100 * 100; return; }
        if (m <= 99949) {
            long t = (m + 50) / 100;
            *unit = UNIT_KM; *whole = t / 10; *tenths = (int)(t % 10);
            return;
        }
        *unit = UNIT_KM; *whole = (m + 500) / 1000;
        return;
    }
    if (m == 0) { *unit = UNIT_FT; *whole = 0; *tenths = 0; return; }
    if (m <= 3) { *unit = UNIT_FT; *whole = 10; *tenths = 0; return; }
    if (m <= 15) { *unit = UNIT_FT; *whole = (long)(m * 3.28084 / 10) * 10; *tenths = 0; return; }
    if (m <= 288) { *unit = UNIT_FT; *whole = (long)(m * 3.28084 / 50) * 50; *tenths = 0; return; }
    if (m <= 160949) {
        long t = (long)((m * 0.000621 + 0.05) * 10);
        *unit = UNIT_MI; *whole = t / 10; *tenths = (int)(t % 10);
        return;
    }
    *unit = UNIT_MI; *whole = (long)(m * 0.000621 + 0.5); *tenths = 0;
}

int cn_bar(long m)
{
    int b = (int)ceil(10.0 * (double)m / BAR_SCALE_M);
    return b < 0 ? 0 : (b > 10 ? 10 : b);
}

/* CarPlay NaviManeuverType -> far Gen4 code, near byte 0, angle. Every pair drew its picture on
 * cluster and HUD in a parked code sweep (LIVE, cluster/PROTOCOL.md). */
static const struct { long type; uint8_t far, near, angle; } MANEUVERS[] = {
    {1, 0x46, 0x0D, 0x24},     /* left (also LIVE) */
    {2, 0x43, 0x0D, 0x0C},     /* right (also LIVE) */
    {3, 0x41, 0x0D, 0x00},     /* straight / continue / merge */
    {4, 0x48, 0x1F, 0x0C},     /* v5: U-turn (far U-turn left, near U-turn; both in the sweep) */
    {12, 0x70, 0x03, 0x0C},    /* arrive: flag ahead / chequered flag */
    {13, 0x91, 0x0D, 0x2A},    /* keep left: fork left / slight-left arrow */
    {14, 0x90, 0x19, 0x0C},    /* keep right: fork right */
    {22, 0x52, 0x0D, 0x2A},    /* highway off-ramp left: exit left / slight-left arrow */
    {23, 0x51, 0x2C, 0x0C},    /* highway off-ramp right: exit right */
    {24, 0x72, 0x03, 0x0C},    /* arrive, destination on the left */
    {25, 0x71, 0x03, 0x0C},    /* arrive, destination on the right */
};
#define N_MANEUVERS ((int)(sizeof(MANEUVERS) / sizeof(*MANEUVERS)))

static int maneuver_index(long maneuver)
{
    int i;
    for (i = 0; i < N_MANEUVERS; i++)
        if (MANEUVERS[i].type == maneuver) return i;
    return -1;
}

int cn_encode_115(long maneuver, long m, uint8_t out[8])
{
    int unit, tenths, i = maneuver_index(maneuver);
    long whole;
    if (i < 0) return 0;
    cn_format_distance(m, &unit, &whole, &tenths);
    out[1] = out[2] = 0;
    out[3] = MANEUVERS[i].angle;
    out[4] = (uint8_t)(whole >> 8);
    out[5] = (uint8_t)(whole & 0xFF);
    out[6] = (uint8_t)(unit << 4);
    if (m > NEAR_M) { out[0] = MANEUVERS[i].far; out[7] = (uint8_t)(0xA0 | tenths); }
    else { out[0] = MANEUVERS[i].near; out[7] = (uint8_t)((cn_bar(m) << 4) | tenths); }
    return 1;
}

int cn_pct(long m)
{
    long p = (long)floor(100.0 * (double)m / NEAR_M + 0.5);
    return p < 0 ? 0 : (p > 100 ? 100 : (int)p);
}

int cn_encode_123(long maneuver, long m, uint8_t out[8])
{
    if (maneuver_index(maneuver) < 0) return 0;
    memcpy(out, CLR_123, 7);
    out[7] = m > NEAR_M ? 0xFF : (uint8_t)cn_pct(m);
    return 1;
}

int cn_factory_idle(unsigned id, const uint8_t d[8])
{
    if (id == 0x115) return d[0] == 0x08 || d[0] == 0x09 || d[0] == 0x0A;
    if (id == 0x506) return d[0] == 0xFF && d[1] == 0xFF && d[2] == 0xFF;
    if (id == 0x123) return !memcmp(d, CLR_123, 8);
    return 0;
}

void cn_encode_506(long dest_m, long eta_epoch, uint8_t out[8])
{
    int unit, tenths;
    long whole;
    struct tm lt;
    time_t t = (time_t)eta_epoch;
    cn_format_distance(dest_m, &unit, &whole, &tenths);
    if (!cn_metric && unit != UNIT_MI) {
        unit = UNIT_MI;
        whole = 0;
        tenths = (int)((long)((dest_m * 0.000621 + 0.05) * 10) % 10);
    }
    localtime_r(&t, &lt);
    out[0] = (uint8_t)((unit << 4) | tenths);
    out[1] = (uint8_t)lt.tm_hour;
    out[2] = (uint8_t)lt.tm_min;
    out[3] = 0x02;   /* bearing: no CarPlay source; the value last seen from the factory */
    out[4] = (uint8_t)(whole >> 8);
    out[5] = (uint8_t)(whole & 0xFF);
    out[6] = 0x05;
    out[7] = 0x00;
}

static int tp_text(uint8_t sel, int pad, const uint16_t *t, int n, uint8_t *out)
{
    int i, len = 3;
    if (n > 32) n = 32;                 /* 64 bytes of UTF-16LE, as the factory slots */
    out[0] = 0x04;
    out[1] = 0x9B;
    out[len++] = sel;
    if (pad) out[len++] = 0x00;
    for (i = 0; i < n; i++) {
        out[len++] = (uint8_t)(t[i] & 0xFF);
        out[len++] = (uint8_t)(t[i] >> 8);
    }
    out[2] = (uint8_t)(len - 3);
    return len;
}

int cn_tp_cross(const uint16_t *t, int n, uint8_t *out) { return tp_text(0xF0, 0, t, n, out); }
int cn_tp_dest(const uint16_t *t, int n, uint8_t *out) { return tp_text(0xF4, 1, t, n, out); }

/* =============================================================== core: adapter */

static void route_reset(cn_adapter_t *a)
{
    a->has_cur = 0;
    a->queue_n = 0;
    a->awaiting = 1;
    a->burst_t = -1e9;
    a->dist_since = 1;
    a->has_last_d = 0;
    a->counted = a->fresh_d = a->has_unknown = a->has_await = 0;
    a->has_guidance = a->moves = a->stale_cleared = 0;
}

void cn_adapter_init(cn_adapter_t *a)
{
    memset(a, 0, sizeof(*a));
    a->maneuver = -1;
    a->heading = -1;
    route_reset(a);
}

static void reset_state(cn_adapter_t *a)
{
    a->has_status = a->has_remain = a->has_dist = a->has_time = 0;
    a->maneuver = -1;
    a->road_len = a->dest_len = 0;
    route_reset(a);
}

static cn_adapter_t *g_core;       /* the adapter push() records sent CAN frames into */

static void push(cn_outs_t *o, int kind, unsigned id, int key, const uint8_t *d, int len)
{
    cn_out_t *f;
    if (o->n >= CN_OUT_MAX) return;
    f = &o->f[o->n++];
    if (kind == CN_CAN && len == 8 && g_core) {
        int r = g_core->recent_n++ % CN_RECENT;
        g_core->recent_id[r] = id;
        memcpy(g_core->recent[r], d, 8);
    }
    f->kind = kind;
    f->id = id;
    f->key = key;
    f->restore = 0;
    f->len = len;
    memcpy(f->data, d, (size_t)len);
}

static void emit(cn_adapter_t *a, cn_outs_t *o, int key, int kind, unsigned id, const uint8_t *d, int len)
{
    g_core = a;
    if (a->sent_valid[key] && a->sent_len[key] == len && !memcmp(a->sent[key], d, (size_t)len)) return;
    a->sent_valid[key] = 1;
    a->sent_len[key] = len;
    memcpy(a->sent[key], d, (size_t)len);
    push(o, kind, id, key, d, len);
}

void cn_clear(cn_adapter_t *a, cn_outs_t *o)
{
    g_core = a;
    a->has_clear = 0;
    if (a->showing) {
        push(o, CN_CAN, 0x123, CN_KEY_CLEAR, CLR_123, 8);
        push(o, CN_CAN, 0x115, CN_KEY_CLEAR, IDLE_115, 8);
        push(o, CN_CAN, 0x506, CN_KEY_CLEAR, CLR_506, 8);
        push(o, CN_TP, 0, CN_KEY_CLEAR, TP_CROSS_CLEAR, sizeof(TP_CROSS_CLEAR));
        push(o, CN_TP, 0, CN_KEY_CLEAR, TP_DEST_EMPTY, sizeof(TP_DEST_EMPTY));
    }
    a->showing = 0;
    memset(a->sent_valid, 0, sizeof(a->sent_valid));
}

void cn_forget(cn_adapter_t *a, int key)
{
    if (key >= 0 && key < CN_KEY_N) a->sent_valid[key] = 0;
}

void cn_set_factory_active(cn_adapter_t *a, int active, cn_outs_t *o)
{
    o->n = 0;
    a->factory_active = active;
    if (active) cn_clear(a, o);
}

static int resume(cn_adapter_t *a, double now);
static void draw(cn_adapter_t *a, double now, cn_outs_t *o);

void cn_tick(cn_adapter_t *a, double now, cn_outs_t *o)
{
    o->n = 0;
    if (a->has_clear && now >= a->clear_at) {
        reset_state(a);                          /* the route really ended */
        cn_clear(a, o);
        return;
    }
    if (a->showing && a->has_guidance && !a->stale_cleared) {
        double silent = now - a->guidance_t;
        if (silent >= CN_STALE_MAX_S || (silent >= CN_STALE_SILENT_S && a->moves >= CN_STALE_MOVES)) {
            a->stale_cleared = 1;                /* v5.2: the phone stopped guiding: no frozen arrow */
            cn_clear(a, o);
            return;
        }
    }
    if (resume(a, now)) { draw(a, now, o); return; }
    if (a->has_unknown && now - a->unknown_since >= CN_HOLD_MAX_S && a->showing && !a->factory_active
        && now >= a->hold_until && a->sent_valid[CN_KEY_115] && memcmp(a->sent[CN_KEY_115], IDLE_115, 8)) {
        emit(a, o, CN_KEY_123, CN_CAN, 0x123, NOBAR_123, 8);   /* the new turn's distance never came */
        emit(a, o, CN_KEY_115, CN_CAN, 0x115, IDLE_115, 8);
    }
}

static int key_of(unsigned id)
{
    return id == 0x115 ? CN_KEY_115 : id == 0x123 ? CN_KEY_123 : id == 0x506 ? CN_KEY_506 : -1;
}

void cn_factory_heading(cn_adapter_t *a, int h, double now)
{
    (void)now;
    if (h != a->heading) {
        a->heading = h;
        if (a->has_guidance) a->moves++;
    }
}

void cn_bus_frame(cn_adapter_t *a, unsigned id, const uint8_t d[8], double now, cn_outs_t *o)
{
    int key = key_of(id), i, n;
    o->n = 0;
    if (key < 0) return;
    if (id == 0x115 && cn_factory_idle(id, d)) cn_factory_heading(a, d[3], now);   /* 0x506 encodes it differently */
    if (!cn_factory_idle(id, d)) {               /* factory guidance owns the display now */
        n = a->recent_n < CN_RECENT ? a->recent_n : CN_RECENT;
        for (i = 0; i < n; i++)
            if (a->recent_id[i] == id && !memcmp(a->recent[i], d, 8)) return;   /* an echo of ours */
        if (a->sent_valid[key] && !memcmp(a->sent[key], d, 8)) return;   /* v5: ours, sent by AppNavi via the shim */
        a->hold_until = now + CN_FACTORY_HOLD_S;
        memset(a->sent_valid, 0, sizeof(a->sent_valid));
        a->showing = 0;
        return;
    }
    if (!a->showing || a->factory_active || now < a->hold_until || !a->sent_valid[key]
        || !memcmp(a->sent[key], d, 8)) return;
    g_core = a;
    push(o, CN_CAN, id, key, a->sent[key], 8);  /* put ours back over the idle frame */
    if (o->n) o->f[o->n - 1].restore = 1;
}

void cn_tp_call(cn_adapter_t *a, const uint8_t *d, int len, double now, cn_outs_t *o)
{
    int key = -1;
    o->n = 0;
    if (len == (int)sizeof(TP_DEST_EMPTY) && !memcmp(d, TP_DEST_EMPTY, sizeof(TP_DEST_EMPTY))) key = CN_KEY_DEST;
    if (len == (int)sizeof(TP_CROSS_CLEAR) && !memcmp(d, TP_CROSS_CLEAR, sizeof(TP_CROSS_CLEAR))) key = CN_KEY_CROSS;
    if (key < 0 || !a->showing || a->factory_active || now < a->hold_until || !a->sent_valid[key]) return;
    g_core = a;
    push(o, CN_TP, 0, key, a->sent[key], a->sent_len[key]);   /* AppNavi blanked our text: put it back */
    if (o->n) o->f[o->n - 1].restore = 1;
}

void cn_disconnect(cn_adapter_t *a, cn_outs_t *o)
{
    o->n = 0;
    reset_state(a);
    cn_clear(a, o);
}

/* ---- v5 maneuver tracking (adapter_model.Adapter._set_cur / _maneuver / _distance) ---- */

static int man_eq(const cn_man_t *x, const cn_man_t *y)
{
    if (x->type != y->type || x->has_road != y->has_road) return 0;
    return !x->has_road || (x->road_len == y->road_len
                            && !memcmp(x->road, y->road, (size_t)x->road_len * sizeof(uint16_t)));
}

static void set_cur(cn_adapter_t *a, const cn_man_t *m, double now, int keep_distance, int at_turn)
{
    if (!keep_distance) {
        a->has_remain = 0;                       /* the old turn's distance is not this one's */
        if (a->has_cur && m->type != a->cur.type && !at_turn && !a->has_unknown) {
            a->has_unknown = 1;                  /* another picture: the old one only CN_HOLD_MAX_S */
            a->unknown_since = now;
        }
    }
    a->cur = *m;
    a->has_cur = 1;
    a->maneuver = m->type;
    a->queue_n = 0;
    a->awaiting = a->fresh_d = 0;
    a->burst_t = now;
    a->dist_since = 0;
    a->counted = keep_distance;
}

static void on_maneuver(cn_adapter_t *a, const cn_man_t *m, double now)
{
    int done, i;
    if (m->type == 11) {                         /* start route: the turn that follows is current */
        a->burst_t = now;
        a->dist_since = 0;
        a->awaiting = 1;
        a->queue_n = 0;
        a->has_await = 1;
        a->awaiting_since = now;
        return;
    }
    done = a->has_last_d && a->last_d == 0 && a->counted;
    if (a->awaiting || !a->has_cur) {
        set_cur(a, m, now, a->fresh_d || (a->has_cur && man_eq(m, &a->cur) && !(a->has_last_d && a->last_d == 0)), 0);
    } else if (done) {
        set_cur(a, m, now, 0, 0);
    } else if (man_eq(m, &a->cur)) {
        a->burst_t = now;                        /* a repeat: the next ones may follow */
        a->dist_since = 0;
    } else if (now - a->burst_t <= CN_BURST_S && !a->dist_since) {
        for (i = 0; i < a->queue_n; i++) if (man_eq(m, &a->queue[i])) return;
        if (a->queue_n < CN_QUEUE_MAX) a->queue[a->queue_n++] = *m;   /* the one after the current */
    } else {                                     /* the phone moved on before the 0 */
        set_cur(a, m, now, 0, a->has_last_d && a->last_d <= CN_DONE_M);
    }
}

static void on_distance(cn_adapter_t *a, long d)
{
    if (a->queue_n && a->has_last_d && a->last_d <= CN_DONE_M && d > a->last_d && a->counted) {
        a->cur = a->queue[0];                    /* the current turn is done: the queued one is next */
        memmove(a->queue, a->queue + 1, (size_t)(a->queue_n - 1) * sizeof(cn_man_t));
        a->queue_n--;
        a->maneuver = a->cur.type;
    }
    a->remain = d;
    a->has_remain = 1;
    a->last_d = d;
    a->has_last_d = 1;
    a->dist_since = 1;
    a->has_unknown = 0;
    if (a->awaiting) a->fresh_d = 1;
    else a->counted = 1;
}

/* v5.1 (test drive, LIVE: nothing drew): a reroute burst with no new maneuver keeps the current
 * one after CN_AWAIT_S (adapter_model.Adapter._resume). */
static int resume(cn_adapter_t *a, double now)
{
    if (a->awaiting && a->has_cur && a->has_await && now - a->awaiting_since >= CN_AWAIT_S) {
        a->awaiting = 0;
        a->has_await = 0;
        if (a->fresh_d) { a->counted = 1; a->fresh_d = 0; }
        return 1;
    }
    return 0;
}

void cn_update(cn_adapter_t *a, const cn_msg_t *m, double now, double wall, cn_outs_t *o)
{
    o->n = 0;
    a->wall_off = wall - now;                    /* v5.2: arrival time on the wall clock */
    if (m->has_status && m->status == 0) {
        if (!a->showing) { reset_state(a); return; }
        a->status = 0;                           /* keep the route: a reroute comes back within a second */
        a->has_status = 1;
        a->awaiting = 1;
        a->queue_n = 0;
        a->fresh_d = 0;
        a->has_await = 1;
        a->awaiting_since = now;
        if (!a->has_clear) { a->has_clear = 1; a->clear_at = now + CN_CLEAR_DELAY_S; }   /* cn_tick clears */
        return;
    }
    if (m->has_status && (m->status == 1 || m->status == 2)) a->has_clear = 0;
    resume(a, now);
    if (m->has_status) { a->status = m->status; a->has_status = 1; }
    if (m->has_dist) { a->dist = m->dist; a->has_dist = 1; }
    if (m->has_time) { a->time = m->time; a->has_time = 1; }
    if (m->has_dest) { memcpy(a->dest, m->dest, sizeof(a->dest)); a->dest_len = m->dest_len; }
    if (m->has_type) {                           /* before a distance in the same message: it is its own */
        cn_man_t man;
        man.type = m->type;
        man.has_road = m->has_road;
        man.road_len = m->has_road ? m->road_len : 0;
        memset(man.road, 0, sizeof(man.road));
        if (m->has_road) memcpy(man.road, m->road, (size_t)m->road_len * sizeof(uint16_t));
        on_maneuver(a, &man, now);
    }
    if (m->has_remain) on_distance(a, m->remain);
    if (m->has_remain || m->has_type) {          /* v5.2: fresh guidance */
        a->has_guidance = 1;
        a->guidance_t = now;
        a->moves = 0;
        a->stale_cleared = 0;
    }
    if (a->has_cur && a->cur.has_road && a->cur.road_len > 0) {   /* the current maneuver's road */
        memcpy(a->road, a->cur.road, sizeof(a->road));
        a->road_len = a->cur.road_len;
    }
    draw(a, now, o);
}

static void draw(cn_adapter_t *a, double now, cn_outs_t *o)
{
    uint8_t f[CN_FRAME_MAX];
    int drew = 0;
    if (!(a->has_status && a->status == 1) || a->factory_active || now < a->hold_until || a->stale_cleared) return;
    if (a->has_remain && !a->awaiting && cn_encode_123(a->maneuver, a->remain, f)) {
        emit(a, o, CN_KEY_123, CN_CAN, 0x123, f, 8);
        cn_encode_115(a->maneuver, a->remain, f);
        emit(a, o, CN_KEY_115, CN_CAN, 0x115, f, 8);
        drew = 1;
    } else if (a->maneuver >= 0 && maneuver_index(a->maneuver) < 0 && a->showing && a->sent_valid[CN_KEY_115]
               && memcmp(a->sent[CN_KEY_115], IDLE_115, 8)) {
        emit(a, o, CN_KEY_123, CN_CAN, 0x123, NOBAR_123, 8);
        emit(a, o, CN_KEY_115, CN_CAN, 0x115, IDLE_115, 8);   /* unmapped maneuver: no wrong arrow */
    }
    if (a->has_dist && a->has_time) {
        cn_encode_506(a->dist, (long)floor(now + a->wall_off + (double)a->time), f);
        emit(a, o, CN_KEY_506, CN_CAN, 0x506, f, 8);
    }
    if (a->road_len > 0 && (drew || !a->sent_valid[CN_KEY_115] || !memcmp(a->sent[CN_KEY_115], IDLE_115, 8)))
        emit(a, o, CN_KEY_CROSS, CN_TP, 0, f, cn_tp_cross(a->road, a->road_len, f));   /* road with its arrow */
    if (a->dest_len > 0) emit(a, o, CN_KEY_DEST, CN_TP, 0, f, cn_tp_dest(a->dest, a->dest_len, f));
    if (o->n > 0) a->showing = 1;
}

/* Output guard: only the frame layouts decoded LIVE (cluster/PROTOCOL.md, Safety rails). */
int cn_guard(const cn_out_t *f)
{
    const uint8_t *d = f->data;
    if (f->kind == CN_CAN) {
        if (f->len != 8) return 0;
        if (f->id == 0x115) {
            if (!memcmp(d, IDLE_115, 8)) return 1;
            int i, ok = 0;
            for (i = 0; i < N_MANEUVERS; i++)      /* a byte 0 / byte 3 pair from the table, nothing else */
                if (d[3] == MANEUVERS[i].angle && (d[0] == MANEUVERS[i].far || d[0] == MANEUVERS[i].near)) ok = 1;
            if (!ok || d[1] || d[2]) return 0;
            if (cn_metric ? (d[6] != 0x00 && d[6] != 0x10) : (d[6] != 0x20 && d[6] != 0x30)) return 0;
            return 1;
        }
        if (f->id == 0x506) {
            int unit_ok = cn_metric ? ((d[0] >> 4) == UNIT_M || (d[0] >> 4) == UNIT_KM) : (d[0] >> 4) == UNIT_MI;
            return !memcmp(d, CLR_506, 8) || (unit_ok && d[6] == 0x05 && d[7] == 0);
        }
        if (f->id == 0x123) return !memcmp(d, CLR_123, 7) && (d[7] <= 100 || d[7] == 0xFF);
        return 0;
    }
    if (f->kind == CN_TP) {
        if (f->len < 4 || f->len > 3 + 2 + 64) return 0;
        if (d[0] != 0x04 || d[1] != 0x9B || d[2] != f->len - 3) return 0;
        return d[3] == 0xF0 || d[3] == 0xF4;
    }
    return 0;
}

/* ====================================================== I/O: queue, thread, outputs */

#define QN 16
#define QSZ 1024
enum { EV_MSG = 1, EV_END = 2, EV_BUS = 3 };

static pthread_mutex_t g_qlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_qcond = PTHREAD_COND_INITIALIZER;
static struct { int kind; int len; char buf[QSZ]; } g_q[QN];
static int g_qhead, g_qcount;
static volatile int g_running, g_stopping;
static pthread_t g_thread;
#ifndef CN_TEST
static int g_can_fd = -1;
#endif
static cn_adapter_t g_ad;
static unsigned long g_sent, g_dropped;
static int g_marker;
static pid_t g_mon_pid = -1;
static int g_mon_fd = -1;
static long g_mon_restart_ms;
static long g_eta_seen_ms;         /* last AppNavi SetETAInfo, 0 = never */
static long g_eta_metres;
static int g_eta_count;            /* uint32 lines read in the current SetETAInfo body */
static int g_in_eta;
static int g_in_tp;                /* v3: inside an LgeDBus_CANTPSendMsg call's byte array */
static int g_tp_len;
static uint8_t g_tp[CN_FRAME_MAX];
static char g_line[512];
static int g_line_len;
static long g_win_start_ms;
static int g_win_can, g_win_tp;

#ifdef CN_TEST
/* Tests replace the two output paths and may feed the arbitration directly. */
int (*cn_test_can_hook)(unsigned id, const uint8_t *d);
int (*cn_test_tp_hook)(const uint8_t *d, int len);
#endif

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* v5: wall seconds with milliseconds; v5.2: only for the arrival time */
static double wall_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec + (double)(ts.tv_nsec / 1000000) / 1000.0;
}

/* v5.2: the core's clock: steady, so a clock change cannot delay a clear or a timeout */
static double mono_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)(ts.tv_nsec / 1000000) / 1000.0;
}

/* run.log line with wall-clock time: "[cnav] 1800000000.123 ..." */
static void cn_log(const char *fmt, ...)
{
    struct timespec ts;
    va_list ap;
    clock_gettime(CLOCK_REALTIME, &ts);
    flockfile(stdout);             /* one line, not interleaved with the frontend's threads */
    fprintf(stdout, "[cnav] %ld.%03ld ", (long)ts.tv_sec, ts.tv_nsec / 1000000);
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    funlockfile(stdout);
}

int cluster_nav_optin_present(void) { return access(CLUSTER_NAV_OPTIN, F_OK) == 0; }

int cluster_nav_units_file_metric(void)
{
    char buf[16] = {0};
    FILE *f = fopen(CLUSTER_NAV_UNITS, "r");
    if (!f) return 0;
    if (!fgets(buf, sizeof buf, f)) buf[0] = 0;
    fclose(f);
    return !strncmp(buf, "km", 2);
}
unsigned long cluster_nav_frames_sent(void) { return g_sent; }
unsigned long cluster_nav_dropped(void) { return g_dropped; }

static void ensure_bus(void)
{
    FILE *p;
    char buf[512];
    if (getenv("DBUS_SESSION_BUS_ADDRESS")) return;
    p = popen("sh -c 'for f in /proc/[0-9]*/environ; do "
              "tr \"\\0\" \"\\n\" < $f 2>/dev/null | "
              "grep -m1 ^DBUS_SESSION_BUS_ADDRESS= && break; done'", "r");
    if (!p) return;
    if (fgets(buf, sizeof(buf), p)) {
        size_t n = strlen(buf);
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
        if (n > 25) setenv("DBUS_SESSION_BUS_ADDRESS", buf + strlen("DBUS_SESSION_BUS_ADDRESS="), 1);
    }
    pclose(p);
}

static int can_open(void)
{
#ifdef CN_TEST
    return 0;
#else
    struct ifreq req;
    struct sockaddr_can addr;
    int fd = socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (fd < 0) return -1;
    memset(&req, 0, sizeof(req));
    strcpy(req.ifr_name, "can0");
    {
        /* v2: receive the guidance IDs other senders (AppNavi) put on can0. Our own frames are
         * not delivered back to this socket (CAN_RAW_RECV_OWN_MSGS stays 0, the default). */
        struct can_filter flt[3] = {{0x115, CAN_SFF_MASK | CAN_EFF_FLAG | CAN_RTR_FLAG},
                                    {0x123, CAN_SFF_MASK | CAN_EFF_FLAG | CAN_RTR_FLAG},
                                    {0x506, CAN_SFF_MASK | CAN_EFF_FLAG | CAN_RTR_FLAG}};
        if (ioctl(fd, SIOCGIFINDEX, &req) < 0
            || setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FILTER, flt, sizeof(flt)) < 0) {
            close(fd);
            return -1;
        }
    }
    memset(&addr, 0, sizeof(addr));
    addr.can_family = AF_CAN;
    addr.can_ifindex = req.ifr_ifindex;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(fd); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    g_can_fd = fd;
    return 0;
#endif
}

static int can_write(unsigned id, const uint8_t *d)
{
#ifdef CN_TEST
    return cn_test_can_hook ? cn_test_can_hook(id, d) : -1;
#else
    struct can_frame f;
    if (g_can_fd < 0) return -1;
    memset(&f, 0, sizeof(f));
    f.can_id = id;
    f.can_dlc = 8;
    memcpy(f.data, d, 8);
    return write(g_can_fd, &f, sizeof(f)) == (ssize_t)sizeof(f) ? 0 : -1;
#endif
}

/* One LgeDBus_CANTPSendMsg with a kill timer (pattern of mic_mix.c). */
static int tp_send(const uint8_t *d, int len)
{
#ifdef CN_TEST
    if (cn_test_tp_hook) return cn_test_tp_hook(d, len);
#endif
    {
        char arg[16 + 4 * CN_FRAME_MAX];
        int i, n, st = 0;
        pid_t pid;
        long deadline;
        n = snprintf(arg, sizeof(arg), "array:byte:");
        for (i = 0; i < len; i++) n += snprintf(arg + n, sizeof(arg) - (size_t)n, i ? ",%u" : "%u", d[i]);
        pid = fork();
        if (pid == 0) {
            int fd = open("/dev/null", O_WRONLY);
            if (fd >= 0) { dup2(fd, STDOUT_FILENO); dup2(fd, STDERR_FILENO); }
            execlp(CN_DBUS_SEND, "dbus-send", "--session", "--type=method_call",
                   "--dest=com.lge.car.micom", "/Dtc", "com.lge.car.micom.dtc.LgeDBus_CANTPSendMsg",
                   arg, (char *)NULL);
            _exit(127);
        }
        if (pid < 0) return -1;
        deadline = now_ms() + CN_SEND_TIMEOUT_MS;
        for (;;) {
            pid_t r = waitpid(pid, &st, WNOHANG);
            if (r == pid) break;
            if (r < 0 && errno != EINTR) return -1;
            if (now_ms() >= deadline) {
                kill(pid, SIGKILL);
                while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
                cn_log("dbus-send timed out; killed\n");
                return -1;
            }
            { struct timespec t = {0, 10000000L}; nanosleep(&t, NULL); }
        }
        return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
    }
}

static void marker_sync(void)
{
    if (g_ad.showing && !g_marker) {
        int fd = open(CLUSTER_NAV_MARKER, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
        g_marker = 1;
    } else if (!g_ad.showing && g_marker) {
        unlink(CLUSTER_NAV_MARKER);
        g_marker = 0;
    }
}

/* v5: publish our current frames and texts for the AppNavi shim, which puts them in place of
 * AppNavi's own blanks. Present only while we draw and the factory nav does not guide; replaced
 * atomically; the shim also checks that this pid is alive. */
static char g_state[1024];
static long g_beat_ms;             /* v5.2: when the state file was last written */
/* v5.2: the shim trusts the state only while its heartbeat (`beat`, CLOCK_MONOTONIC ms, which every
 * process on the HU shares) is under CN_SHIM_BEAT_MAX_MS old: a hung frontend stops it within seconds. */
static void state_sync(void)
{
    static const unsigned ids[3] = {0x115, 0x123, 0x506};
    static const int keys[3] = {CN_KEY_115, CN_KEY_123, CN_KEY_506};
    char buf[1024];
    size_t n = 0;
    int i, j;
    buf[0] = 0;
    if (g_ad.showing && !g_ad.factory_active && mono_s() >= g_ad.hold_until) {
        n += (size_t)snprintf(buf + n, sizeof(buf) - n, "pid %ld\n", (long)getpid());
        for (i = 0; i < 3; i++)
            if (g_ad.sent_valid[keys[i]] && g_ad.sent_len[keys[i]] == 8) {
                n += (size_t)snprintf(buf + n, sizeof(buf) - n, "can %03X ", ids[i]);
                for (j = 0; j < 8; j++) n += (size_t)snprintf(buf + n, sizeof(buf) - n, "%02X", g_ad.sent[keys[i]][j]);
                n += (size_t)snprintf(buf + n, sizeof(buf) - n, "\n");
            }
        for (i = CN_KEY_CROSS; i <= CN_KEY_DEST; i++)
            if (g_ad.sent_valid[i] && g_ad.sent_len[i] > 4) {
                n += (size_t)snprintf(buf + n, sizeof(buf) - n, "tp ");
                for (j = 0; j < g_ad.sent_len[i]; j++) n += (size_t)snprintf(buf + n, sizeof(buf) - n, "%02X", g_ad.sent[i][j]);
                n += (size_t)snprintf(buf + n, sizeof(buf) - n, "\n");
            }
    }
    if (!strcmp(buf, g_state) && (!buf[0] || now_ms() - g_beat_ms < 1000)) return;
    if (!buf[0]) {
        unlink(CLUSTER_NAV_STATE);
    } else {
        char tmp[300], all[1100];
        int fd;
        g_beat_ms = now_ms();
        snprintf(all, sizeof(all), "beat %ld\n%s", g_beat_ms, buf);   /* first line: the heartbeat */
        n = strlen(all);
        snprintf(tmp, sizeof(tmp), "%s.tmp", CLUSTER_NAV_STATE);
        fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) return;
        if (write(fd, all, n) != (ssize_t)n || close(fd) || rename(tmp, CLUSTER_NAV_STATE)) { unlink(tmp); return; }
    }
    memcpy(g_state, buf, sizeof(g_state));
}

static void send_outs(const cn_outs_t *o)
{
    int i;
    long t = now_ms();
    if (t - g_win_start_ms >= 1000) { g_win_start_ms = t; g_win_can = g_win_tp = 0; }
    for (i = 0; i < o->n; i++) {
        const cn_out_t *f = &o->f[i];
        int clear = f->key == CN_KEY_CLEAR, rc;
        if (!cn_guard(f)) {
            cn_log("guard refused kind=%d id=%03X len=%d\n", f->kind, f->id, f->len);
            g_dropped++;
            cn_forget(&g_ad, f->key);
            continue;
        }
        if (!clear && ((f->kind == CN_CAN && g_win_can >= CN_CAN_PER_S) || (f->kind == CN_TP && g_win_tp >= CN_TP_PER_S))) {
            g_dropped++;
            /* A new frame is retried at the next update. A restore keeps what we sent: AppNavi
             * blanks it again within a second and that answer retries it (v3 forgot it here,
             * so the destination was restored only until the first drop, LIVE). */
            if (!f->restore) cn_forget(&g_ad, f->key);
            if (f->kind == CN_TP) cn_log("tp %02X len=%d dropped (rate)%s\n", f->data[3], f->len, f->restore ? ", kept" : "");
            continue;
        }
        rc = f->kind == CN_CAN ? can_write(f->id, f->data) : tp_send(f->data, f->len);
        if (f->kind == CN_CAN) g_win_can++; else g_win_tp++;
        if (rc) { g_dropped++; if (!f->restore) cn_forget(&g_ad, f->key); }
        else g_sent++;
        if (f->kind == CN_CAN)
            cn_log("can %03X %02X%02X%02X%02X%02X%02X%02X%02X rc=%d\n", f->id, f->data[0],
                    f->data[1], f->data[2], f->data[3], f->data[4], f->data[5], f->data[6], f->data[7], rc);
        else
            cn_log("tp %02X len=%d rc=%d\n", f->data[3], f->len, rc);
    }
    marker_sync();
    state_sync();
}

/* ---- arbitration: AppNavi's own SetETAInfo(minutes, 2, metres, 3) at about 1 Hz ---- */

static void mon_start(void)
{
    int p[2];
    pid_t pid;
    if (pipe(p)) return;
    pid = fork();
    if (pid == 0) {
        int fd = open("/dev/null", O_WRONLY);
        dup2(p[1], STDOUT_FILENO);
        if (fd >= 0) dup2(fd, STDERR_FILENO);
        close(p[0]);
        execlp(CN_DBUS_MONITOR, "dbus-monitor", "--session",
               "type='method_call',member='SetETAInfo'",
               "type='method_call',member='LgeDBus_CANTPSendMsg'", (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    if (pid < 0) { close(p[0]); return; }
    fcntl(p[0], F_SETFL, fcntl(p[0], F_GETFL) | O_NONBLOCK);
    g_mon_pid = pid;
    g_mon_fd = p[0];
    g_mon_restart_ms = now_ms();
}

static void mon_stop(void)
{
    if (g_mon_pid > 0) {
        kill(g_mon_pid, SIGTERM);
        while (waitpid(g_mon_pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (g_mon_fd >= 0) close(g_mon_fd);
    g_mon_pid = -1;
    g_mon_fd = -1;
}

static void tp_call(const uint8_t *d, int len);

/* One LgeDBus_CANTPSendMsg byte-array line: "04 9b 04 f4 00 00 00" (HU dbus-monitor
 * capture) or "byte 4" (older format). */
static void tp_line(const char *s)
{
    const char *b = strstr(s, "byte ");
    while (*s == ' ' || *s == '\t') s++;
    if (*s == ']') {
        if (g_tp_len > 0) tp_call(g_tp, g_tp_len);
        g_in_tp = 0;
        return;
    }
    if (strstr(s, "array")) return;
    if (b) {
        if (g_tp_len < CN_FRAME_MAX) g_tp[g_tp_len++] = (uint8_t)strtol(b + 5, NULL, 10);
        return;
    }
    while (*s) {
        int hi = hexv(s[0]), lo = s[0] ? hexv(s[1]) : -1;
        if (hi < 0 || lo < 0) { g_in_tp = 0; return; }   /* not a byte list: ignore this call */
        if (g_tp_len < CN_FRAME_MAX) g_tp[g_tp_len++] = (uint8_t)(hi * 16 + lo);
        s += 2;
        while (*s == ' ' || *s == '\t') s++;
    }
}

static void mon_line(const char *s)
{
    if (strstr(s, "member=LgeDBus_CANTPSendMsg")) { g_in_tp = 1; g_tp_len = 0; g_in_eta = 0; return; }
    if (strstr(s, "member=SetETAInfo")) { g_in_eta = 1; g_eta_count = 0; g_in_tp = 0; return; }
    if (!strncmp(s, "method call", 11) || !strncmp(s, "signal", 6)) { g_in_eta = g_in_tp = 0; return; }
    if (g_in_tp) { tp_line(s); return; }
    if (g_in_eta) {
        const char *u = strstr(s, "uint32 ");
        if (u && ++g_eta_count == 3) {
            g_eta_metres = strtol(u + 7, NULL, 10);
            g_eta_seen_ms = now_ms();
            if (g_eta_seen_ms == 0) g_eta_seen_ms = 1;
            g_in_eta = 0;
        }
    }
}

static void mon_poll(void)
{
    char buf[1024];
    ssize_t n;
    int i;
    if (g_mon_fd < 0) {
        if (now_ms() - g_mon_restart_ms >= 5000) mon_start();
        return;
    }
    while ((n = read(g_mon_fd, buf, sizeof(buf))) > 0) {
        for (i = 0; i < n; i++) {
            if (buf[i] == '\n') {
                g_line[g_line_len] = 0;
                mon_line(g_line);
                g_line_len = 0;
            } else if (g_line_len < (int)sizeof(g_line) - 1) {
                g_line[g_line_len++] = buf[i];
            }
        }
    }
    if (n == 0) {                 /* monitor exited: restart, at most every 5 s */
        mon_stop();
        g_mon_restart_ms = now_ms();
    }
}

/* ---- v2: the factory's own 0x115/0x123/0x506 on can0 ---- */

static void bus_frame(unsigned id, const uint8_t *d)
{
    cn_outs_t o;
    int was = g_ad.showing;
    cn_bus_frame(&g_ad, id, d, mono_s(), &o);
    cn_log("bus %03X %02X%02X%02X%02X%02X%02X%02X%02X %s\n", id, d[0], d[1], d[2], d[3], d[4], d[5], d[6],
           d[7], o.n ? "factory idle: ours again" : (was && !g_ad.showing) ? "factory guidance: holding" : "-");
    send_outs(&o);
}

/* ---- v3: AppNavi's text calls on D-Bus (empty DestInfo about 1 Hz while idle) ---- */

static void tp_call(const uint8_t *d, int len)
{
    cn_outs_t o;
    cn_tp_call(&g_ad, d, len, mono_s(), &o);
    if (len >= 4 && (d[3] == 0xF0 || d[3] == 0xF4) && len <= 7)
        cn_log("dbus tp %02X len=%d %s\n", d[3], len, o.n ? "empty from AppNavi: ours again" : "-");
    send_outs(&o);
}

#ifndef CN_TEST
static void can_poll(void)
{
    struct can_frame f;
    int n = 0;
    if (g_can_fd < 0) return;
    while (n++ < 32 && read(g_can_fd, &f, sizeof(f)) == (ssize_t)sizeof(f)) {
        if ((f.can_id & (CAN_EFF_FLAG | CAN_RTR_FLAG | CAN_ERR_FLAG)) || f.can_dlc != 8) continue;
        bus_frame(f.can_id & CAN_SFF_MASK, f.data);
    }
}
#endif

/* Factory guidance is active, or we cannot tell: either way we must not draw. */
static int factory_blocks(void)
{
    if (!g_eta_seen_ms || now_ms() - g_eta_seen_ms > CN_FACTORY_STALE_MS) return 1;
    return g_eta_metres > 0;
}

/* v5.2: while the shim swaps AppNavi's idle frames for ours, their heading never reaches can0; the
 * shim writes it here ("<heading byte> <count>") so the stale-guidance rule still sees the car move. */
static void shim_heading(void)
{
    static unsigned long last_count;
    unsigned h, n;
    FILE *f = fopen(CLUSTER_NAV_HEADING, "r");
    if (!f) return;
    if (fscanf(f, "%x %u", &h, &n) == 2 && n != last_count && h < 256) {
        last_count = n;
        cn_factory_heading(&g_ad, (int)h, mono_s());
    }
    fclose(f);
}

static void *thread_main(void *arg)
{
    (void)arg;
    for (;;) {
        int kind = 0, len = 0, block;
        char buf[QSZ];
        cn_outs_t o;
        struct timespec ts;

        mon_poll();
#ifndef CN_TEST
        can_poll();
#endif
        shim_heading();
        cn_tick(&g_ad, mono_s(), &o);
        if (o.n) {
            cn_log("%s\n", g_ad.stale_cleared ? "guidance silent while moving: clearing until it resumes"
                                              : g_ad.showing ? "turn distance never came: no arrow" : "route ended: clearing");
            send_outs(&o);
        }
        state_sync();                  /* v5.2: heartbeat for the shim, about once a second */
        block = factory_blocks();
        if (block != g_ad.factory_active) {
            cn_log("factory guidance %s\n", block ? "active or unknown: yielding" : "idle");
            cn_set_factory_active(&g_ad, block, &o);
            send_outs(&o);
        }
        pthread_mutex_lock(&g_qlock);
        if (!g_qcount && !g_stopping) {
            clock_gettime(CLOCK_MONOTONIC, &ts);   /* v5.2: the cond uses CLOCK_MONOTONIC (start): a clock set back cannot stall this */
            ts.tv_nsec += 50000000L;   /* v2: 50 ms, so an answer to a factory frame is quick */
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            pthread_cond_timedwait(&g_qcond, &g_qlock, &ts);
        }
        if (g_qcount) {
            kind = g_q[g_qhead].kind;
            len = g_q[g_qhead].len;
            memcpy(buf, g_q[g_qhead].buf, (size_t)len);
            g_qhead = (g_qhead + 1) % QN;
            g_qcount--;
        }
        if (!g_qcount && g_stopping) {
            pthread_mutex_unlock(&g_qlock);
            if (kind == EV_MSG) {
                cn_msg_t m;
                if (!cn_parse(buf, (size_t)len, &m)) { cn_update(&g_ad, &m, mono_s(), wall_s(), &o); send_outs(&o); }
            }
            break;
        }
        pthread_mutex_unlock(&g_qlock);
        if (kind == EV_MSG) {
            cn_msg_t m;
            cn_log("json %.*s\n", len > 300 ? 300 : len, buf);
            if (cn_parse(buf, (size_t)len, &m)) { cn_log("malformed JSON ignored\n"); continue; }
            cn_update(&g_ad, &m, mono_s(), wall_s(), &o);
            send_outs(&o);
        } else if (kind == EV_END) {
            cn_disconnect(&g_ad, &o);
            send_outs(&o);
        } else if (kind == EV_BUS && len == 12) {
            unsigned id;
            memcpy(&id, buf, 4);
            bus_frame(id, (const uint8_t *)buf + 4);
        }
    }
    {
        cn_outs_t o;
        o.n = 0;
        cn_clear(&g_ad, &o);
        send_outs(&o);
    }
    return NULL;
}

static void enqueue(int kind, const char *data, int len)
{
    pthread_mutex_lock(&g_qlock);
    if (g_qcount == QN) {
        g_dropped++;
    } else {
        int slot = (g_qhead + g_qcount) % QN;
        g_q[slot].kind = kind;
        g_q[slot].len = len;
        if (len) memcpy(g_q[slot].buf, data, (size_t)len);
        g_qcount++;
        pthread_cond_signal(&g_qcond);
    }
    pthread_mutex_unlock(&g_qlock);
}

void cluster_nav_push(const uint8_t *payload, uint32_t len)
{
    uint32_t sub;
    if (!g_running || len < 5) return;
    memcpy(&sub, payload, 4);          /* LE32 subtype; the HU is little-endian */
    if (sub != 200) return;            /* navigation only; media (1) is a later design */
    len -= 4;
    if (len >= QSZ) { g_dropped++; return; }
    enqueue(EV_MSG, (const char *)payload + 4, (int)len);
}

void cluster_nav_session_end(void)
{
    if (g_running) enqueue(EV_END, NULL, 0);
}

#ifdef CN_TEST
/* Tests: a frame "another sender" put on can0. */
int cluster_nav_test_moves(void) { return g_ad.moves; }   /* v5.2 */
void cluster_nav_test_bus(unsigned id, const uint8_t d[8])
{
    char b[12];
    memcpy(b, &id, 4);
    memcpy(b + 4, d, 8);
    if (g_running) enqueue(EV_BUS, b, 12);
}
#endif

int cluster_nav_start(void)
{
    if (g_running) return 0;
    cn_adapter_init(&g_ad);
    g_eta_seen_ms = g_eta_metres = 0;
    g_in_eta = g_eta_count = g_line_len = g_in_tp = g_tp_len = 0;
    g_qhead = g_qcount = 0;
    g_win_start_ms = 0;
    g_win_can = g_win_tp = 0;
    g_marker = 0;
    g_state[0] = 0;
    g_beat_ms = 0;
    unlink(CLUSTER_NAV_STATE);         /* v5: never leave the shim a previous run's state */
    {
        pthread_condattr_t ca;         /* v5.2: the queue wait times out on the steady clock */
        pthread_condattr_init(&ca);
        pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
        pthread_cond_destroy(&g_qcond);
        pthread_cond_init(&g_qcond, &ca);
        pthread_condattr_destroy(&ca);
    }
    g_ad.factory_active = 1;           /* until AppNavi is heard from */
    if (can_open()) {
        cn_log("cannot open can0; adapter disabled\n");
        return -1;
    }
    ensure_bus();
    if (access(CLUSTER_NAV_MARKER, F_OK) == 0) {
        cn_outs_t o;
        cn_log("crash marker found: clearing the displays\n");
        g_ad.showing = 1;
        o.n = 0;
        cn_clear(&g_ad, &o);
        g_marker = 1;
        send_outs(&o);
    }
    mon_start();
    g_stopping = 0;
    g_running = 1;
    if (pthread_create(&g_thread, NULL, thread_main, NULL)) {
        g_running = 0;
        mon_stop();
        return -1;
    }
    cn_log("started\n");
    return 0;
}

void cluster_nav_stop(void)
{
    if (!g_running) return;
    pthread_mutex_lock(&g_qlock);
    g_stopping = 1;
    pthread_cond_signal(&g_qcond);
    pthread_mutex_unlock(&g_qlock);
    pthread_join(g_thread, NULL);
    g_running = 0;
    mon_stop();
#ifndef CN_TEST
    if (g_can_fd >= 0) close(g_can_fd);
    g_can_fd = -1;
#endif
    cn_log("stopped: %lu frames sent, %lu dropped\n", g_sent, g_dropped);
}
