/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * cpc200_session.c — CPC200-CCPA session / state layer.
 *
 * Heartbeat thread + init handshake + read loop + event dispatch.
 * No libusb here (goes through cpc_usb); no renderer/decoder/ALSA/X11 deps.
 *
 * The init sequence is the VALIDATED one from the physical A15W dongle:
 * heartbeat-before-init, then screen_dpi, Open(1280x720@60 phoneMode=2),
 * night_mode, hand_drive_mode, BoxSettings, Command 1000 (SupportWifi),
 * Command 1002 (StartAutoConnect). The 1002 command is what makes an
 * already-paired iPhone auto-reconnect.
 */
#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "cpc200_session.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef __ATOMIC_ACQUIRE                 /* GCC 4.6, the DevKit's compiler: x86 ordering */
#define __ATOMIC_ACQUIRE 2
#define __ATOMIC_RELEASE 3
#define __atomic_store_n(p, v, m) do { __sync_synchronize(); *(volatile __typeof__(*(p)) *)(p) = (v); } while (0)
#define __atomic_load_n(p, m) __extension__({ __typeof__(*(p)) v_ = *(volatile __typeof__(*(p)) *)(p); __sync_synchronize(); v_; })
#endif

#define CPC_DEFAULT_WIDTH  1280u
#define CPC_DEFAULT_HEIGHT 720u
#define CPC_DEFAULT_FPS    60u

struct cpc_session {
    cpc_usb *usb;
    cpc_session_config cfg;
    volatile sig_atomic_t running;
    pthread_t hb_thread;
    int hb_started;
    unsigned char *payload;
    size_t payload_cap;
    pthread_mutex_t error_lock;
    int heartbeat_error;
    /* Only the receiver sets this. Input threads take an atomic snapshot. */
    int android_auto_touch;
};

static void cpc_msleep(long ms)
{
    struct timespec ts;
    ts.tv_sec  = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* ---------------- frame TX ---------------- */

static int cpc_session_send_frame(cpc_session *s, uint32_t type, const void *payload, uint32_t len)
{
    size_t total = CPC_HEADER_SIZE + len;
    unsigned char *buf = (unsigned char *)malloc(total);
    if (!buf) return -1;
    cp_header_init((cp_header_t *)buf, type, len);
    if (len && payload) memcpy(buf + CPC_HEADER_SIZE, payload, len);
    int rc = cpc_usb_bulk_write(s->usb, buf, (int)total, 2000);
    free(buf);
    return rc;
}

static int cpc_session_send_file(cpc_session *s, const char *path, const void *content, uint32_t clen)
{
    uint32_t plen = (uint32_t)strlen(path);
    size_t total = 4 + plen + 1 + 4 + clen;
    unsigned char *p = (unsigned char *)malloc(total);
    if (!p) return -1;
    unsigned char *w = p;
    memcpy(w, &plen, 4); w += 4;
    memcpy(w, path, plen); w += plen;
    *w++ = 0;
    memcpy(w, &clen, 4); w += 4;
    if (clen && content) memcpy(w, content, clen);
    int rc = cpc_session_send_frame(s, CPC_TYPE_SENDFILE, p, (uint32_t)total);
    free(p);
    return rc;
}

static const char *cpc_default_boxsettings(void)
{
    return "{\"mediaSound\":1,\"screenPhysicalW\":250,\"screenPhysicalH\":100,"
           "\"drivePosition\":0,\"DashboardInfo\":5,\"GNSSCapability\":3}";
}

/* ---------------- heartbeat ---------------- */

static void *cpc_heartbeat_thread(void *arg)
{
    cpc_session *s = (cpc_session *)arg;
    while (s->running) {
        sleep(2);
        if (!s->running) break;
        int rc = cpc_session_send_frame(s, CPC_TYPE_HEARTBEAT, NULL, 0);
        if (rc != 0) {
            pthread_mutex_lock(&s->error_lock);
            s->heartbeat_error = rc;
            pthread_mutex_unlock(&s->error_lock);
            fprintf(stderr, "[transport] heartbeat OUT failed rc=%d\n", rc);
            s->running = 0;
            break;
        }
    }
    return NULL;
}

/* ---------------- lifecycle ---------------- */

cpc_session *cpc_session_create(cpc_usb *usb, const cpc_session_config *cfg)
{
    cpc_session *s = (cpc_session *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    pthread_mutex_init(&s->error_lock, NULL);
    s->usb = usb;
    if (cfg) {
        s->cfg = *cfg;
    }
    if (!s->cfg.width)  s->cfg.width  = CPC_DEFAULT_WIDTH;
    if (!s->cfg.height) s->cfg.height = CPC_DEFAULT_HEIGHT;
    if (!s->cfg.fps)    s->cfg.fps    = CPC_DEFAULT_FPS;
    s->running = 0;
    return s;
}

int cpc_session_init(cpc_session *s)
{
    if (!s || !s->usb) return -1;

    s->running = 1;
    if (pthread_create(&s->hb_thread, NULL, cpc_heartbeat_thread, s) != 0) {
        s->running = 0;
        return CPC_USB_ERROR_OTHER;
    }
    s->hb_started = 1;

    /* ~3 s post-attach settle (heartbeat first fires at ~2 s, before init) */
    cpc_msleep(3000);

    uint32_t dpi = 240, zero = 0;
    int rc;
#define INIT_SEND(expr) do { \
    if (!s->running) { \
        pthread_mutex_lock(&s->error_lock); rc = s->heartbeat_error; \
        pthread_mutex_unlock(&s->error_lock); \
        return rc ? rc : CPC_USB_ERROR_OTHER; \
    } \
    rc = (expr); if (rc != 0) { \
        fprintf(stderr, "[transport] initialization OUT failed: %s rc=%d\n", #expr, rc); \
        s->running = 0; return rc; \
    } \
} while (0)
    INIT_SEND(cpc_session_send_file(s, "/tmp/screen_dpi", &dpi, sizeof(dpi)));
    cpc_msleep(120);

    cp_open_t o;
    o.width       = s->cfg.width;
    o.height      = s->cfg.height;
    o.fps         = s->cfg.fps;
    o.format      = CPC_OPEN_FORMAT_FULL;   /* full H.264, aggressive IDR */
    o.packet_max  = 49152;
    o.box_version = 2;
    o.phone_mode  = CPC_PHONE_MODE_CARPLAY;
    INIT_SEND(cpc_session_send_frame(s, CPC_TYPE_OPEN, &o, sizeof(o)));
    cpc_msleep(120);

    INIT_SEND(cpc_session_send_file(s, "/tmp/night_mode", &zero, sizeof(zero)));
    cpc_msleep(120);
    INIT_SEND(cpc_session_send_file(s, "/tmp/hand_drive_mode", &zero, sizeof(zero)));
    cpc_msleep(120);
    if (s->cfg.android_auto) {
        /* The adapter starts its Android Auto service only when the host sends this at
         * every session start; without it a phone pairs but never connects. */
        uint32_t aa_mode = 1;
        INIT_SEND(cpc_session_send_file(s, "/etc/android_work_mode", &aa_mode, sizeof(aa_mode)));
        cpc_msleep(120);
    }

    INIT_SEND(cpc_session_send_boxsettings(s, s->cfg.boxsettings_json ? s->cfg.boxsettings_json : cpc_default_boxsettings()));
    cpc_msleep(120);

    INIT_SEND(cpc_session_send_command(s, CPC_CMD_SUPPORT_WIFI));
    cpc_msleep(120);
    INIT_SEND(cpc_session_send_command(s, CPC_CMD_START_AUTO_CONNECT));

    #undef INIT_SEND
    return 0;
}

void cpc_session_stop(cpc_session *s)
{
    if (!s) return;
    s->running = 0;
}

void cpc_session_destroy(cpc_session *s)
{
    if (!s) return;
    s->running = 0;
    if (s->hb_started) pthread_join(s->hb_thread, NULL);
    pthread_mutex_destroy(&s->error_lock);
    free(s->payload);
    free(s);
}

/* ---------------- read / dispatch ---------------- */

static int cpc_session_read_payload(cpc_session *s, uint32_t len)
{
    if (len > s->payload_cap) {
        size_t n = len ? len : 64;
        unsigned char *nb = (unsigned char *)realloc(s->payload, n);
        if (!nb) return -1;
        s->payload = nb;
        s->payload_cap = n;
    }
    if (len == 0) return 0;
    uint32_t got = 0;
    while (got < len) {
        int xfer = 0;
        int rc = cpc_usb_bulk_read(s->usb, s->payload + got, (int)(len - got), 2000, &xfer);
        if (rc != CPC_USB_OK) return rc;
        if (xfer <= 0) return CPC_USB_ERROR_IO;
        got += (uint32_t)xfer;
    }
    return 0;
}

static void cpc_dispatch(cpc_session *s, const cp_header_t *hdr, const uint8_t *payload)
{
    cpc_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type_id = hdr->type;
    ev.len = hdr->length;
    ev.payload = payload;

    switch (hdr->type) {
    case CPC_TYPE_PLUGGED:
        ev.type = CPC_EV_PLUGGED;
        if (hdr->length >= 4) memcpy(&ev.a, payload, 4);
        if (hdr->length >= 8) memcpy(&ev.b, payload + 4, 4);
        if (s->cfg.android_auto)
            __atomic_store_n(&s->android_auto_touch,
                             hdr->length >= 8 && ev.a == CPC_PHONE_ANDROID_AUTO && ev.b <= 1,
                             __ATOMIC_RELEASE);
        break;
    case CPC_TYPE_PHASE:
        ev.type = CPC_EV_PHASE;
        if (hdr->length >= 4) {
            memcpy(&ev.a, payload, 4);
            if (s->cfg.android_auto && ev.a == CPC_PHASE_ENDED)
                __atomic_store_n(&s->android_auto_touch, 0, __ATOMIC_RELEASE);
        }
        break;
    case CPC_TYPE_UNPLUGGED:
        ev.type = CPC_EV_UNPLUGGED;
        if (s->cfg.android_auto)
            __atomic_store_n(&s->android_auto_touch, 0, __ATOMIC_RELEASE);
        break;
    case CPC_TYPE_VIDEO:
    case CPC_TYPE_NAVI_VIDEO:
        if (hdr->length >= sizeof(cp_video_hdr_t)) {
            cp_video_hdr_t v;
            memcpy(&v, payload, sizeof(v));
            ev.type = (hdr->type == CPC_TYPE_VIDEO) ? CPC_EV_VIDEO : CPC_EV_NAVI_VIDEO;
            ev.w = v.width; ev.h = v.height; ev.pts = v.pts; ev.flags = v.flags;
            ev.data = payload + sizeof(v);
            ev.data_len = hdr->length - sizeof(v);
        } else {
            ev.type = CPC_EV_RAW;
        }
        break;
    case CPC_TYPE_AUDIO:
        if (hdr->length >= sizeof(cp_audio_hdr_t)) {
            cp_audio_hdr_t a;
            memcpy(&a, payload, sizeof(a));
            ev.a = a.decode_type; ev.b = a.audio_type;
            if (hdr->length == sizeof(a) + 1) {
                ev.type = CPC_EV_AUDIO_CMD;
                ev.data = payload + sizeof(a);
                ev.data_len = 1;
            } else {
                ev.type = CPC_EV_AUDIO;
                ev.data = payload + sizeof(a);
                ev.data_len = hdr->length - sizeof(a);
            }
        } else {
            ev.type = CPC_EV_RAW;
        }
        break;
    case CPC_TYPE_COMMAND:
        ev.type = CPC_EV_COMMAND;
        if (hdr->length >= 4) memcpy(&ev.a, payload, 4);
        break;
    case CPC_TYPE_BOXSETTINGS:
        ev.type = CPC_EV_BOXSETTINGS;
        ev.data = payload; ev.data_len = hdr->length;
        break;
    case CPC_TYPE_SOFTWAREVER:
        ev.type = CPC_EV_SOFTWAREVER;
        ev.data = payload; ev.data_len = hdr->length;
        break;
    default:
        ev.type = CPC_EV_RAW;
        ev.data = payload; ev.data_len = hdr->length;
        break;
    }
    if (s->cfg.on_event) s->cfg.on_event(s->cfg.user, &ev);
}

int cpc_session_run(cpc_session *s, double timeout_s)
{
    if (!s || !s->usb) return -1;

    double start = 0.0;
    {
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
        start = (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
    }

    int result = 0;
    unsigned char hdrbuf[CPC_HEADER_SIZE];
    unsigned header_got = 0;
    double header_started = 0;
    while (s->running) {
        if (timeout_s > 0) {
            struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
            double now = (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
            if (now - start >= timeout_s) break;
        }

        int xfer = 0;
        int remaining = CPC_HEADER_SIZE - header_got;
        int rc = cpc_usb_bulk_read(s->usb, hdrbuf + header_got, remaining, 200, &xfer);
        if (xfer < 0 || xfer > remaining) { result = CPC_USB_ERROR_IO; break; }
        if (rc != CPC_USB_OK && rc != CPC_USB_ERROR_TIMEOUT) {
            fprintf(stderr, "[transport] header IN failed rc=%d bytes=%u+%d\n", rc, header_got, xfer);
            result = rc; break;
        }
        if (xfer) {
            if (!header_got) {
                struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
                header_started = ts.tv_sec + ts.tv_nsec / 1e9;
            }
            header_got += xfer;
        }
        if (header_got != CPC_HEADER_SIZE) {
            if (header_got) {
                struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
                if (ts.tv_sec + ts.tv_nsec / 1e9 - header_started >= 2.0) {
                    fprintf(stderr, "[transport] incomplete header bytes=%u\n", header_got);
                    result = CPC_USB_ERROR_IO; break;
                }
            }
            continue;
        }
        header_got = 0;
        cp_header_t hdr;
        memcpy(&hdr, hdrbuf, CPC_HEADER_SIZE);
        if (!cp_header_valid(&hdr)) {
            fprintf(stderr, "[transport] invalid header magic=%08x length=%u type=%u check=%08x\n",
                    hdr.magic, hdr.length, hdr.type, hdr.type_check);
            result = CPC_USB_ERROR_IO; break;
        }
        result = cpc_session_read_payload(s, hdr.length);
        if (result != 0) {
            fprintf(stderr, "[transport] payload IN failed rc=%d type=%u expected=%u\n",
                    result, hdr.type, hdr.length);
            break;
        }
        cpc_dispatch(s, &hdr, s->payload);
    }
    pthread_mutex_lock(&s->error_lock);
    if (!result) result = s->heartbeat_error;
    pthread_mutex_unlock(&s->error_lock);
    return result;
}

/* ---------------- TX helpers ---------------- */

int cpc_session_send_command(cpc_session *s, uint32_t cmd_id)
{
    return cpc_session_send_frame(s, CPC_TYPE_COMMAND, &cmd_id, sizeof(cmd_id));
}

int cpc_session_request_keyframe(cpc_session *s)
{
    /* Two documented forms. The bare 0x0C frame request is the classic one; the
     * A15W also accepts Command 12 (RequestKeyFrame). Send both so we maximise
     * the chance of getting a fresh SPS+PPS+IDR mid-session. */
    int rc = cpc_session_send_frame(s, CPC_TYPE_FRAME, NULL, 0);
    cpc_session_send_command(s, CPC_CMD_REQUEST_KEYFRAME);
    return rc;
}

int cpc_session_send_boxsettings(cpc_session *s, const char *json)
{
    return cpc_session_send_frame(s, CPC_TYPE_BOXSETTINGS, json, (uint32_t)strlen(json));
}

int cpc_session_send_audio_uplink(cpc_session *s, uint32_t decode_type, uint32_t audio_type,
                                  float volume, const void *pcm, uint32_t len)
{
    /* 12-byte audio sub-header followed by PCM. The uplink (microphone) path uses
     * decode_type=5 (16 kHz mono) and audio_type=3 (mic). */
    uint8_t buf[12 + 8192];
    cp_audio_hdr_t h;
    if (len > sizeof(buf) - 12) return -1;
    memset(&h, 0, sizeof(h));
    memcpy(&h.volume, &volume, 4);
    h.decode_type = decode_type;
    h.audio_type = audio_type;
    memcpy(buf, &h, sizeof(h));
    if (len) memcpy(buf + sizeof(h), pcm, len);
    return cpc_session_send_frame(s, CPC_TYPE_AUDIO, buf, (uint32_t)(sizeof(h) + len));
}

static int aa_touch(cpc_session *s, const cp_mtouch_point_t *point)
{
    static const uint32_t actions[] = {
        CPC_TOUCH_SINGLE_UP, CPC_TOUCH_SINGLE_DOWN, CPC_TOUCH_SINGLE_MOVE
    };
    /* One factory contact, normalized by touch.c. Reject NaN as well. */
    if (point->action > CPC_TOUCH_MOVE ||
        !(point->x >= 0.0f && point->x <= 1.0f && point->y >= 0.0f && point->y <= 1.0f))
        return -1;
    return cpc_session_send_touch_single(s, actions[point->action],
                                         (uint32_t)(point->x * 10000.0f),
                                         (uint32_t)(point->y * 10000.0f));
}

int cpc_session_send_touch_multi(cpc_session *s, const cp_mtouch_point_t *pts, int n)
{
    if (!pts || n <= 0 || (unsigned)n > CPC_MAX_PAYLOAD / sizeof(*pts)) return -1;
    if (s->cfg.android_auto && __atomic_load_n(&s->android_auto_touch, __ATOMIC_ACQUIRE))
        return n == 1 ? aa_touch(s, pts) : -1;
    return cpc_session_send_frame(s, CPC_TYPE_MULTITOUCH, pts, (uint32_t)(n * sizeof(cp_mtouch_point_t)));
}

int cpc_session_send_touch_single(cpc_session *s, uint32_t action, uint32_t x, uint32_t y)
{
    cp_touch_t t;
    t.action = action; t.x = x; t.y = y; t.flags = 0;
    return cpc_session_send_frame(s, CPC_TYPE_TOUCH, &t, sizeof(t));
}
