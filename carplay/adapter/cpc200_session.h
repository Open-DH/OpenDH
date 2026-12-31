/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * cpc200_session.h — CPC200-CCPA session layer.
 *
 * Owns the heartbeat, the init handshake, the read loop, and event dispatch.
 * The session/state layer knows the wire protocol but NOT libusb details (it
 * goes through cpc_usb) and NOT any renderer/decoder/ALSA/X11 sink.
 */
#ifndef CPC200_SESSION_H
#define CPC200_SESSION_H

#include <stdint.h>
#include "cpc200_usb.h"
#include "cpc200_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cpc_session cpc_session;

typedef enum {
    CPC_EV_UNKNOWN = 0,
    CPC_EV_PLUGGED,       /* a=phoneType, b=wifi */
    CPC_EV_PHASE,         /* a=phase (7 connecting, 8 streaming, 0 ended) */
    CPC_EV_UNPLUGGED,
    CPC_EV_VIDEO,         /* w,h,pts; data=h264 Annex-B, data_len */
    CPC_EV_NAVI_VIDEO,
    CPC_EV_AUDIO,         /* a=decode_type, b=audio_type; data=PCM S16LE */
    CPC_EV_AUDIO_CMD,     /* a=decode_type, b=audio_type; data[0]=cmd byte */
    CPC_EV_COMMAND,       /* a=cmd id */
    CPC_EV_BOXSETTINGS,   /* data=json, data_len */
    CPC_EV_SOFTWAREVER,   /* data=version string */
    CPC_EV_RAW,           /* unhandled: type_id + raw payload */
} cpc_event_type;

typedef struct {
    cpc_event_type type;
    uint32_t type_id;          /* raw message type */
    uint32_t len;              /* payload length */
    const uint8_t *payload;    /* full payload (valid during callback only) */
    uint32_t a, b;             /* decoded convenience */
    uint32_t w, h, pts, flags; /* video */
    const uint8_t *data;       /* sub-payload (h264/pcm/json/str) */
    uint32_t data_len;
} cpc_event_t;

typedef void (*cpc_event_fn)(void *user, const cpc_event_t *ev);

typedef struct {
    cpc_event_fn on_event;
    void *user;
    uint32_t width, height, fps;      /* Open geometry (default 1280x720@60) */
    const char *boxsettings_json;     /* optional override; NULL = minimal default */
    const char *bt_wifi_name;         /* optional; unused for a stock dongle */
    int android_auto;                /* AA single-touch on confirmed AA sessions */
} cpc_session_config;

cpc_session *cpc_session_create(cpc_usb *usb, const cpc_session_config *cfg);

/* spawn heartbeat thread + send the full init sequence (blocking ~1.5s + settle) */
int  cpc_session_init(cpc_session *s);

/* read loop + dispatch. timeout_s <= 0 = run until cpc_session_stop(). */
int  cpc_session_run(cpc_session *s, double timeout_s);

void cpc_session_stop(cpc_session *s);
void cpc_session_destroy(cpc_session *s);

/* ---- host -> dongle TX ---- */
int cpc_session_send_command(cpc_session *s, uint32_t cmd_id);
int cpc_session_request_keyframe(cpc_session *s);
int cpc_session_send_touch_multi(cpc_session *s, const cp_mtouch_point_t *pts, int n);
int cpc_session_send_touch_single(cpc_session *s, uint32_t action, uint32_t x, uint32_t y);
int cpc_session_send_boxsettings(cpc_session *s, const char *json);

/* Upstream audio (type 0x07): the microphone path. PCM must be S16LE mono at the
 * rate implied by decode_type (CPC_AUDIO_16K = 16 kHz for CarPlay voice). */
int cpc_session_send_audio_uplink(cpc_session *s, uint32_t decode_type, uint32_t audio_type,
                                  float volume, const void *pcm, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* CPC200_SESSION_H */
