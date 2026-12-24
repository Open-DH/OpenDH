/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* CarPlay -> cluster/HUD navigation adapter (design: cluster/PROTOCOL.md).
 *
 * Reads the CPC200 0x2A subtype-200 navigation JSON the frontend already receives and
 * shows the next turn, distance, trip page and road name on the factory cluster and HUD
 * with the factory's own frames. TRANSMITS on can0 and through the factory CAN-TP D-Bus
 * call when enabled; off unless CLUSTER_NAV_OPTIN exists at start (or --cluster-nav 1).
 * The core (cn_*) is a port of cluster/model/adapter_model.py and must match its
 * test vectors exactly.
 *
 * v2 (after the first drive): 0x123 countdown bar; NaviStatus 0 clears only after CN_CLEAR_DELAY_S
 * (reroutes); the factory's idle 0x115/0x123/0x506 frames seen on can0 are answered with
 * ours, a factory guidance frame makes the adapter silent for CN_FACTORY_HOLD_S.
 *
 * v3 (after the drive home with v2): a reroute keeps the route until the delayed clear
 * (a changed turn still waits for a fresh distance); AppNavi's empty DestInfo / CrossName
 * calls seen on D-Bus are answered with our text (cn_tp_call); a factory idle frame is
 * answered even when it equals one we sent earlier.
 *
 * v5 (after two test drives with v4): the phone sends the maneuver to
 * make next and the one after it; the first is current, the rest are queued and become current
 * when the distance resets after the current turn was counted down (Sample Ave). A new maneuver
 * never reuses the old one's distance: the last picture stays up to CN_HOLD_MAX_S until its own
 * distance arrives. U-turn pictures. Time is in seconds as a double (the model's float seconds).
 *
 * v5.2 (stale guidance): guidance silent for CN_STALE_SILENT_S while the factory heading
 * changed CN_STALE_MOVES times, or silent for CN_STALE_MAX_S, clears the displays until the next
 * guidance message; core timers run on a steady clock, the arrival time on the wall clock; a lost
 * dongle or USB error ends the session; the shim gets a heartbeat and reports the factory heading.
 */
#ifndef CLUSTER_NAV_H
#define CLUSTER_NAV_H

#include <stddef.h>
#include <stdint.h>

#define CLUSTER_NAV_OPTIN "/home/meego/genesis_carplay/cluster_nav_enable"
/* Distance units: "km" in this file (or --cluster-units km) sends km and metres, for a cluster set
 * to km. Anything else, or no file: miles and feet. Read once at start. */
#define CLUSTER_NAV_UNITS "/home/meego/genesis_carplay/cluster_nav_units"
#ifndef CLUSTER_NAV_MARKER
#define CLUSTER_NAV_MARKER "/tmp/genesis_carplay_cluster_showing"
#endif
#ifndef CLUSTER_NAV_STATE        /* v5: what we show, for the AppNavi shim (cluster/shim/cnshim.c) */
#define CLUSTER_NAV_STATE "/tmp/genesis_carplay_cluster_state"
#endif
#ifndef CLUSTER_NAV_HEADING      /* v5.2: the factory heading, written by the shim while it swaps idle frames */
#define CLUSTER_NAV_HEADING "/tmp/genesis_carplay_cluster_heading"
#endif

/* ---- frontend API (threads, sockets, D-Bus) ---- */
int  cluster_nav_optin_present(void);
int  cluster_nav_units_file_metric(void);                       /* 1 if CLUSTER_NAV_UNITS says km */
void cluster_nav_set_metric(int metric);                       /* before cluster_nav_start */
int  cluster_nav_metric(void);
int  cluster_nav_start(void);                                  /* 0 ok; clears a crash leftover */
void cluster_nav_push(const uint8_t *payload, uint32_t len);   /* USB thread, one 0x2A payload */
void cluster_nav_session_end(void);                            /* phone session ended/unplugged */
void cluster_nav_stop(void);                                   /* clear, then join */
unsigned long cluster_nav_frames_sent(void);
unsigned long cluster_nav_dropped(void);

/* ---- core (no I/O), exposed for tests ---- */
#define CN_TEXT_MAX 128            /* UTF-16 code units kept per string */
#define CN_OUT_MAX 8
#define CN_FRAME_MAX 72
#define CN_CLEAR_DELAY_S 3
#define CN_FACTORY_HOLD_S 5
#define CN_RECENT 8
#define CN_BURST_S 3.0             /* v5: see adapter_model.BURST_S */
#define CN_DONE_M 15
#define CN_HOLD_MAX_S 2.5
#define CN_AWAIT_S 1.0             /* v5.1: see adapter_model.AWAIT_S */
#define CN_STALE_SILENT_S 120.0    /* v5.2: see adapter_model.STALE_SILENT_S */
#define CN_STALE_MOVES 4
#define CN_STALE_MAX_S 1200.0
#define CN_QUEUE_MAX 4

enum { CN_CAN = 1, CN_TP = 2 };
enum { CN_KEY_115, CN_KEY_123, CN_KEY_506, CN_KEY_CROSS, CN_KEY_DEST, CN_KEY_N, CN_KEY_CLEAR = 99 };

typedef struct {
    int kind;                      /* CN_CAN / CN_TP */
    unsigned id;                   /* CAN id (CN_CAN) */
    int key;                       /* CN_KEY_* (CN_KEY_CLEAR for clear frames) */
    int restore;                   /* v4: puts back a frame/text already sent (an answer to AppNavi) */
    int len;
    uint8_t data[CN_FRAME_MAX];
} cn_out_t;

typedef struct {
    int n;
    cn_out_t f[CN_OUT_MAX];
} cn_outs_t;

typedef struct {                   /* one parsed subtype-200 message (presence flags + values) */
    int has_status, has_remain, has_type, has_dist, has_time, has_road, has_dest;
    long status, remain, type, dist, time;
    uint16_t road[CN_TEXT_MAX];  int road_len;
    uint16_t dest[CN_TEXT_MAX];  int dest_len;
} cn_msg_t;

typedef struct {                   /* v5: one maneuver = type + first NaviRoadName */
    long type;
    int has_road, road_len;
    uint16_t road[CN_TEXT_MAX];
} cn_man_t;

typedef struct {
    int has_status, has_remain, has_dist, has_time;
    long status, remain, dist, time;
    long maneuver;                 /* -1 = none */
    uint16_t road[CN_TEXT_MAX];  int road_len;
    uint16_t dest[CN_TEXT_MAX];  int dest_len;
    int sent_valid[CN_KEY_N];
    int sent_len[CN_KEY_N];
    uint8_t sent[CN_KEY_N][CN_FRAME_MAX];
    int showing;
    int factory_active;
    int has_clear;                 /* a clear is pending at clear_at */
    double clear_at;
    double hold_until;             /* factory guidance seen on the bus */
    /* v5 maneuver tracking (adapter_model.Adapter._route_reset) */
    int has_cur;
    cn_man_t cur;
    int queue_n;
    cn_man_t queue[CN_QUEUE_MAX];
    int awaiting, dist_since, has_last_d, counted, fresh_d, has_unknown, has_await;
    double burst_t, unknown_since, awaiting_since;
    /* v5.2 stale guidance */
    int heading;                   /* last factory heading byte, -1 = none */
    int has_guidance, moves, stale_cleared;
    double guidance_t, wall_off;
    long last_d;
    int recent_n;                  /* last CN_RECENT CAN frames we sent (ring) */
    unsigned recent_id[CN_RECENT];
    uint8_t recent[CN_RECENT][8];
} cn_adapter_t;

int  cn_parse(const char *json, size_t len, cn_msg_t *m);      /* 0 ok, -1 malformed */
void cn_format_distance(long m, int *unit, long *whole, int *tenths);
int  cn_bar(long m);
int  cn_encode_115(long maneuver, long m, uint8_t out[8]);     /* 1 frame, 0 unmapped */
int  cn_pct(long m);                                           /* 0x123 byte 7 */
int  cn_encode_123(long maneuver, long m, uint8_t out[8]);     /* 1 frame, 0 unmapped */
int  cn_factory_idle(unsigned id, const uint8_t d[8]);
void cn_encode_506(long dest_m, long eta_epoch, uint8_t out[8]);
int  cn_tp_cross(const uint16_t *t, int n, uint8_t *out);      /* returns length */
int  cn_tp_dest(const uint16_t *t, int n, uint8_t *out);
void cn_adapter_init(cn_adapter_t *a);
void cn_update(cn_adapter_t *a, const cn_msg_t *m, double now, double wall, cn_outs_t *o);   /* now steady, wall epoch */
void cn_factory_heading(cn_adapter_t *a, int h, double now);   /* v5.2: heading from can0 or the shim */
void cn_tick(cn_adapter_t *a, double now, cn_outs_t *o);      /* delayed clear, v5 hold timeout */
void cn_bus_frame(cn_adapter_t *a, unsigned id, const uint8_t d[8], double now, cn_outs_t *o);
void cn_tp_call(cn_adapter_t *a, const uint8_t *d, int len, double now, cn_outs_t *o);   /* D-Bus TP seen */
void cn_set_factory_active(cn_adapter_t *a, int active, cn_outs_t *o);
void cn_disconnect(cn_adapter_t *a, cn_outs_t *o);
void cn_clear(cn_adapter_t *a, cn_outs_t *o);
void cn_forget(cn_adapter_t *a, int key);                      /* a send failed: resend next time */
int  cn_guard(const cn_out_t *f);                              /* 1 allowed, 0 refused */

#endif
