/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-FileCopyrightText: 2025 lvalen91 */
/* SPDX-License-Identifier: MPL-2.0 AND MIT */
/*
 * cpc200_protocol.h — CarlinKit CPC200-CCPA "A15W" wire protocol (pure, no I/O).
 *
 * Framing, message types and sub-headers. Field meanings come from community protocol
 * documentation (THIRD_PARTY_NOTICES.md) and were checked against one physical A15W.
 *
 * Measured on that adapter (these win over older documentation):
 *   - accessory bulk IN 0x81 / OUT 0x01 (NOT 0x83/0x02)
 *   - firmware 2025.10.15.1127CHY, productType A15W
 *   - Plugged for wireless CarPlay arrives as phoneType=3 wifi=1
 *   - host MUST send Command 1002 (StartAutoConnect) to auto-reconnect a paired phone
 *
 * All integers little-endian. A message = 16-byte header + payload.
 */
#ifndef CPC200_PROTOCOL_H
#define CPC200_PROTOCOL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- USB identity ---- */
#define CPC_VID           0x1314u
#define CPC_PID_STOCK_A   0x1520u
#define CPC_PID_STOCK_B   0x1521u
#define CPC_PID_OCBM      0x2d00u
#define CPC_VID_ALT       0x08E4u
#define CPC_PID_ALT       0x01C0u

/* ---- framing ---- */
#define CPC_MAGIC_CLEAR     0x55AA55AAu
#define CPC_MAGIC_ENCRYPTED 0x55BB55BBu
#define CPC_MAX_PAYLOAD     (1024u * 1024u)   /* 1 MiB */
#define CPC_HEADER_SIZE     16u

typedef struct {
    uint32_t magic;       /* 0x55AA55AA (or 0x55BB55BB if encrypted) */
    uint32_t length;      /* payload byte count (<= CPC_MAX_PAYLOAD) */
    uint32_t type;        /* message type ID */
    uint32_t type_check;  /* must equal type ^ 0xFFFFFFFF */
} cp_header_t;

/* ---- message types (host-relevant) ---- */
enum {
    CPC_TYPE_OPEN         = 0x01,
    CPC_TYPE_PLUGGED      = 0x02,
    CPC_TYPE_PHASE        = 0x03,
    CPC_TYPE_UNPLUGGED    = 0x04,
    CPC_TYPE_TOUCH        = 0x05,
    CPC_TYPE_VIDEO        = 0x06,
    CPC_TYPE_AUDIO        = 0x07,
    CPC_TYPE_COMMAND      = 0x08,
    CPC_TYPE_DEVLIST      = 0x0B,
    CPC_TYPE_FRAME        = 0x0C,   /* H->A 0-byte payload = request IDR */
    CPC_TYPE_BT_NAME      = 0x0D,
    CPC_TYPE_WIFI_NAME    = 0x0E,
    CPC_TYPE_BTPAIRED     = 0x12,
    CPC_TYPE_MULTITOUCH   = 0x17,
    CPC_TYPE_HICARLINK    = 0x18,
    CPC_TYPE_BOXSETTINGS  = 0x19,
    CPC_TYPE_OPEN_ECHO    = 0x1E,
    CPC_TYPE_BT_LISTEN    = 0x26,
    CPC_TYPE_GNSS         = 0x29,
    CPC_TYPE_METADATA     = 0x2A,
    CPC_TYPE_NAVI_VIDEO   = 0x2C,
    CPC_TYPE_SENDFILE     = 0x99,
    CPC_TYPE_HEARTBEAT    = 0xAA,
    CPC_TYPE_SOFTWAREVER  = 0xCC,
    CPC_TYPE_ACK          = 0xFF,
};

/* ---- video sub-header (types 0x06 / 0x2C): 20 bytes after the 16-byte header ---- */
typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t encoder_state; /* stream generation counter; do NOT use to pick a decoder */
    uint32_t pts;           /* 1 kHz stream-relative clock */
    uint32_t flags;         /* usually 0 */
    /* H.264 Annex-B NAL units follow (00 00 00 01 start codes) */
} cp_video_hdr_t;

/* ---- audio sub-header (type 0x07): 12 bytes after the 16-byte header ---- */
typedef struct {
    uint32_t decode_type;   /* 2=44.1kHz/cmd, 4=48kHz stereo, 5=16kHz mono */
    uint32_t volume;        /* float bits 0.0..1.0 */
    uint32_t audio_type;    /* 1=main(playback), 2=nav, 3=mic(capture) */
    /* PCM S16LE follows, OR a 1-byte command when total payload == 13 */
} cp_audio_hdr_t;

#define CPC_AUDIO_44K  2
#define CPC_AUDIO_48K  4
#define CPC_AUDIO_16K  5
#define CPC_AUDIO_TYPE_MAIN 1
#define CPC_AUDIO_TYPE_NAV  2
#define CPC_AUDIO_TYPE_MIC  3

/* ---- Open (0x01): 7 x uint32-LE ---- */
typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t fps;
    uint32_t format;        /* 1=basic IDR, 5=full H.264 aggressive IDR */
    uint32_t packet_max;    /* e.g. 49152 */
    uint32_t box_version;   /* 2 */
    uint32_t phone_mode;    /* 2=CarPlay */
} cp_open_t;

#define CPC_OPEN_FORMAT_BASIC 1u
#define CPC_OPEN_FORMAT_FULL  5u
#define CPC_PHONE_MODE_CARPLAY 2u

/* ---- touch ---- */
/* single-touch (0x05): [u32 action][u32 x][u32 y][u32 flags] (raw pixels) */
typedef struct { uint32_t action, x, y, flags; } cp_touch_t;
/* multi-touch (0x17): N x 16-byte points, no count header */
typedef struct { float x, y; uint32_t action, pointer_id; } cp_mtouch_point_t;

#define CPC_TOUCH_UP    0u
#define CPC_TOUCH_DOWN  1u
#define CPC_TOUCH_MOVE  2u
#define CPC_TOUCH_SINGLE_DOWN 14u
#define CPC_TOUCH_SINGLE_MOVE 15u
#define CPC_TOUCH_SINGLE_UP   16u

/* ---- Phase (0x03) values ---- */
#define CPC_PHASE_ENDED      0u
#define CPC_PHASE_CONNECTING 7u
#define CPC_PHASE_STREAMING  8u

/* ---- Plugged (0x02) phoneType ---- */
#define CPC_PHONE_ANDROID_AUTO     5u
#define CPC_PHONE_CARPLAY_USB      3u
#define CPC_PHONE_CARPLAY_WIRELESS 8u

/* ---- Command (0x08) IDs ---- */
#define CPC_CMD_REQUEST_HOST_UI    3    /* P->A->H: show the NATIVE host UI - this is
                                         * the CarPlay "car/phone" icon being tapped */
#define CPC_CMD_HIDE               14   /* P->A->H: projection view minimised     */
#define CPC_CMD_START_RECORD_MIC   1    /* H->A: begin microphone recording      */
#define CPC_CMD_STOP_RECORD_MIC    2    /* H->A: stop microphone recording       */
#define CPC_CMD_SIRI_BUTTON_DOWN   5    /* H->A: voice/Siri button pressed       */
#define CPC_CMD_SIRI_BUTTON_UP     6    /* H->A: voice/Siri button released      */
#define CPC_CMD_USE_CAR_MIC        7    /* H->A: use the head unit's microphone  */
#define CPC_CMD_USE_PHONE_MIC      21   /* H->A: use the phone's own microphone  */
#define CPC_CMD_REQUEST_KEYFRAME   12
#define CPC_CMD_START_NIGHT        16
#define CPC_CMD_STOP_NIGHT         17
#define CPC_CMD_START_GNSS         18
#define CPC_CMD_MUSIC_HOME         200
#define CPC_CMD_MUSIC_PLAY         201
#define CPC_CMD_MUSIC_PAUSE        202
#define CPC_CMD_MUSIC_TOGGLE       203
#define CPC_CMD_MUSIC_NEXT         204
#define CPC_CMD_MUSIC_PREV         205
#define CPC_CMD_PHONE_ANSWER       300
#define CPC_CMD_PHONE_HANGUP       301
#define CPC_CMD_PHONE_HOOK_SWITCH  314
#define CPC_CMD_SHOW_UI            410  /* H->A: ask CarPlay to show its UI again  */
#define CPC_CMD_STOP_UI            411  /* H->A: hide/stop the CarPlay UI          */
#define CPC_CMD_UPDATE_AUDIO_VOLUME 700 /* H->A: forward HU volume level to CarPlay */
#define CPC_CMD_REQUEST_NAVI_SCREEN 508
#define CPC_CMD_RELEASE_NAVI_SCREEN 509
#define CPC_CMD_SUPPORT_WIFI       1000
#define CPC_CMD_SUPPORT_AUTO_CONNECT 1001
#define CPC_CMD_START_AUTO_CONNECT 1002  /* MUST send to auto-reconnect paired phone */

/* ---- audio commands (payload==13, last byte) ---- */
#define CPC_AUDIOCMD_OUTPUT_START   0x01
#define CPC_AUDIOCMD_OUTPUT_STOP    0x02
#define CPC_AUDIOCMD_INPUT_CONFIG   0x03
#define CPC_AUDIOCMD_PHONECALL_START 0x04
#define CPC_AUDIOCMD_PHONECALL_STOP 0x05
#define CPC_AUDIOCMD_NAVI_START     0x06
#define CPC_AUDIOCMD_NAVI_STOP      0x07
#define CPC_AUDIOCMD_SIRI_START     0x08
#define CPC_AUDIOCMD_SIRI_STOP      0x09
#define CPC_AUDIOCMD_MEDIA_START    0x0A
#define CPC_AUDIOCMD_MEDIA_STOP     0x0B

/* ---- inline helpers ---- */
static inline uint32_t cp_type_check(uint32_t type) { return type ^ 0xFFFFFFFFu; }

static inline int cp_header_valid(const cp_header_t *h)
{
    if (h->magic != CPC_MAGIC_CLEAR && h->magic != CPC_MAGIC_ENCRYPTED) return 0;
    if (h->type_check != cp_type_check(h->type)) return 0;
    if (h->length > CPC_MAX_PAYLOAD) return 0;
    return 1;
}

static inline void cp_header_init(cp_header_t *h, uint32_t type, uint32_t len)
{
    h->magic      = CPC_MAGIC_CLEAR;
    h->length     = len;
    h->type       = type;
    h->type_check = cp_type_check(type);
}

static inline int cp_annex_b_start(const uint8_t *p, uint32_t len)
{
    uint32_t i;
    for (i = 0; i + 3 < len && i < 64; i++) {
        if (p[i] == 0 && p[i+1] == 0 && p[i+2] == 1) return 1;
        if (p[i] == 0 && p[i+1] == 0 && p[i+2] == 0 && p[i+3] == 1) return 1;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* CPC200_PROTOCOL_H */
