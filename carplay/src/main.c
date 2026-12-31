/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * main.c — Genesis CarPlay frontend (full).
 *
 *   iPhone (wireless) ⇄ CPC200-CCPA ⇄ Genesis USB host
 *        video → factory GStreamer 0.10 (MixVideoDecoderH264 → MixVideoSink, full-screen X11 window)
 *        audio → factory ALSA media PCM (main_cp), S16LE 48 kHz stereo
 *        touch → factory touchscreen evdev → CPC200 MultiTouch (0x17)
 *
 * The Genesis stays a plain USB host throughout; no role switch, no native
 * CarPlay path. The adapter client is in ../adapter/.
 *
 * Exit: SIGINT/SIGTERM, or touch /tmp/genesis_carplay_stop.
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE          /* usleep() */

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "owned_log.h"
#include "instance_lock.h"

#include <alsa/asoundlib.h>
#include <alloca.h>

#include <X11/Xlib.h>
#include <X11/Xatom.h>

#include "cpc200_usb.h"
#include "cpc200_session.h"

#include "video.h"
#include "audio.h"
#include "touch.h"
#include "audio_route.h"
#include "source_policy.h"
#include "keys.h"
#include "keys_xtest.h"
#include "mic.h"
#include "echo_cancel.h"
#include "mic_mix.h"
#include "voice_out.h"
#include "mic_clock.h"
#include "cluster_nav.h"

#define STOP_FILE "/tmp/genesis_carplay_stop"

/* ---- configuration ---- */
static int  opt_panel_w = 1280, opt_panel_h = 1440;
static int  opt_rx = 0, opt_ry = 0, opt_rw = 1280, opt_rh = 720;
static int  opt_video = 1, opt_audio = 1, opt_touch = 1;
static const char *opt_audio_dev = "main_cp";
static const char *opt_touch_dev = "/dev/input/event0";
static const char *opt_test_file = NULL;   /* self-test: feed a local H.264 file */
static const char *opt_snapshot_log = "/home/meego/genesis_carplay/stall_snapshots.log";

/* ---- adapter display physical size (the pair the iPhone uses for CarPlay DPI) ----
 * The adapter forwards this pair to the iPhone as the AirPlay display's
 * widthPhysical/heightPhysical, and the phone renders CarPlay to be physically
 * correct on the DECLARED screen. A pair whose aspect disagrees with the 1280x720
 * (16:9) canvas therefore makes the phone pre-squeeze the UI anisotropically: the
 * previous 250x100 mm (2.5:1) value produced a measured 1.406x vertical stretch,
 * which the head unit then displays 1:1 on its 16:9 panel.
 *
 * The default below, 204 x 114 mm for the 1280x720 raster, is what a newer factory software
 * version declares for its own CarPlay display. It was read there, not measured on the panel.
 *
 * Optional override, read once at startup from the writable config partition:
 *   /app/data/genesis_carplay_display_mm   containing  "W H"  in millimetres
 * (each 0..1000, the range the adapter firmware accepts; "0 0" is valid and means
 * "let the iPhone derive DPI itself"). An absent, unreadable or invalid file keeps
 * the default. --screen-mm W H overrides both for a one-shot test.
 * The value is only read at startup, so restart the frontend to apply a new file. */
#define DISPLAY_MM_FILE "/app/data/genesis_carplay_display_mm"
#define DISPLAY_MM_DEFAULT_W 204
#define DISPLAY_MM_DEFAULT_H 114
static int  opt_screen_mm_w = -1, opt_screen_mm_h = -1;  /* -1 = not given on the CLI */
static char g_boxsettings_json[256];
static int opt_android_auto;
/* --android-auto-off: put an adapter that an Android Auto session changed back to CarPlay only. */
static int opt_android_auto_off;
/* --settings-dir: the managed OpenDH layout keeps one settings folder per projection app.
 * Without it the marker files are the installed ones. */
static const char *opt_settings_dir;

static const char *setting_path(char *buf, size_t n, const char *installed)
{
    const char *name = strrchr(installed, '/');
    if (!opt_settings_dir || !name) return installed;
    snprintf(buf, n, "%s%s", opt_settings_dir, name);
    return buf;
}

static void display_mm_load(int *w, int *h)
{
    FILE *f;
    int a = -1, b = -1;

    *w = DISPLAY_MM_DEFAULT_W;
    *h = DISPLAY_MM_DEFAULT_H;

    f = fopen(DISPLAY_MM_FILE, "r");
    if (!f) return;                        /* absent is the normal, silent case */
    if (fscanf(f, "%d %d", &a, &b) == 2 && a >= 0 && a <= 1000 && b >= 0 && b <= 1000) {
        *w = a;
        *h = b;
    } else {
        fprintf(stderr, "[main] ignoring invalid %s (want \"W H\" in mm, 0..1000)\n",
                DISPLAY_MM_FILE);
    }
    fclose(f);
}

static void boxsettings_build(int w, int h)
{
    snprintf(g_boxsettings_json, sizeof(g_boxsettings_json),
             "{\"mediaSound\":1,\"screenPhysicalW\":%d,\"screenPhysicalH\":%d,"
             "\"drivePosition\":0,\"DashboardInfo\":5,\"GNSSCapability\":3%s}", w, h,
             opt_android_auto ? ",\"androidAutoSizeW\":1280,\"androidAutoSizeH\":720,\"androidWorkMode\":1"
             : opt_android_auto_off ? ",\"androidWorkMode\":0" : "");
}
static int  opt_audio_route = 0;           /* opt-in: select the amp input via MICOM */
static int opt_native_source = 0;          /* explicit source selection, default off */
static source_policy g_source;
static pthread_mutex_t g_source_lock = PTHREAD_MUTEX_INITIALIZER;
/* New command sender has its own lifetime-protected session reference. */
static pthread_mutex_t g_source_session_lock = PTHREAD_MUTEX_INITIALIZER;
static cpc_session *g_source_session;
static unsigned long g_source_pkt_mark, g_source_audio_mark;
static volatile int g_source_hide_requested;
static volatile int g_route_held = 0;      /* we currently hold the amp input */
static volatile int g_route_suppressed = 0; /* released by request: do not reacquire this session */
static volatile int mic_phone_selected = 0; /* phone-mic mode announced to the adapter */
static volatile int g_ui_hidden = 0;        /* native HU UI in control, CarPlay unmapped */
/* CarPlay visibility state machine.
 *   g_ui_hidden    : the factory UI is (or must be) in front; the CarPlay window
 *                    is parked and the decoder released.
 *   g_want_visible : the user asked for CarPlay back; we map as soon as there is
 *                    actually video to draw. Mapping a full-screen override-redirect
 *                    window with a dead decoder paints BLACK over the factory UI -
 *                    the "takes over my car screen" bug.
 * The window is only ever visible when !g_ui_hidden. */
static volatile unsigned long g_pkt_in;      /* defined with the event stats below */
static volatile int g_want_visible = 0;
static volatile int g_ui_hide_request, g_ui_show_request;
enum { UI_HIDE_HOME = 1, UI_HIDE_HOST, UI_HIDE_MINIMISE };
static void request_owner_show(void) { __sync_lock_test_and_set(&g_ui_show_request, 1); }
static double       g_want_since = 0;
static double       g_owner_wait_until = 0;
static unsigned long g_owner_pkt_mark, g_show_frame_mark;
static volatile int g_route_initializing = 1;
#define OWNER_START_TIMEOUT 30
/* Current X truth, refreshed by ui_probe(): is the CarPlay window on screen, and
 * what is stacked over it. */
static int          g_win_mapped = 0;
static char         g_covered_by[64] = "-none-";
static char         g_display_yield_reason[96] = "none";
static int          g_gave_up = 0;
/* Set when we hid because the SESSION was lost rather than because the user
 * asked. In that case there is no point timing out: the phone is expected back, so
 * we keep the return intent and auto-remap when video resumes. Cleared by any
 * user-initiated hide. */
static int          g_await_reconnect = 0;
/* Reverse camera (factory backup view). While this latch is set the camera DOMINATES
 * every other visibility rule: no promotion, no auto-return, no re-raise, no tile.
 * The camera is a safety view and must never contend with CarPlay for the panel. */
static volatile int g_camera = 0;
static int          g_was_visible_before_camera = 0;
static unsigned long g_cam_hides = 0, g_cam_restores = 0;
/* pkt_in watermark taken when we started waiting for a lost session. Evidence that
 * video packets are ARRIVING is itself proof the session is back: the dongle only
 * emits PHASE/PLUGGED on a transition, so a host that attaches to an already-running
 * session never sees them . */
static unsigned long g_await_pkt_mark = 0;
#define SHOW_TIMEOUT 10          /* seconds to wait for video before giving up */
static int          g_session_fails = 0;

/* Factory integration (all opt-in so the plain video/audio/touch path is
 * unchanged when they are off). */
static int  opt_keys = 0;                  /* factory hard keys + dial -> CarPlay */
static const char *opt_hardkey_dev = "/dev/input/event1";
static const char *opt_dial_dev   = "/dev/input/event2";
static int  opt_mic = 0;                   /* car microphone -> CarPlay uplink */
static const char *opt_mic_dev = NULL;     /* NULL = try the fallback list */
static float opt_mic_gain = 1.0f;
static int  opt_volume_forward = 0;        /* forward volume level to CarPlay (cmd 700) */
static int  opt_volume_gain = 0;           /* scale our PCM from the volume level      */
static int  opt_mic_test = 0;              /* capture-only microphone check (seconds)  */
/* Microphone source: 0 = car mic via ML7213 (capture + uplink), 1 = the phone's
 * own microphone (adapter-side, no host capture), 2 = car mic with phone
 * fallback if the car capture never yields signal. */
static int mic_override_rejected;
static int  opt_mic_source = 0;
/* Car-mic opt-in without touching launch files: if this file exists at start, use the
 * car microphone (hw:1,0,3) and hold MICOM mixing channel opt_mic_mix_ch open while
 * Siri or a call needs it (measured: mixing ch 1 gates the car mic, but also mutes
 * CarPlay voice playback while open). Absent: the launch arguments decide, exactly as
 * before. The file may hold "ch=N" (mixing channel 0..9, -1 = no mixing)
 * and "gain=X" (0 < X <= 1, attenuation only) and "voice=tts|main" (where CarPlay voice
 * plays while mixing is open: the factory voice output hw:0,0, default, or the main
 * output); lines starting with '#' and other
 * words are ignored. A malformed ch=/gain= value rejects the whole file (launch
 * arguments decide). Explicit --mic-mix-ch / --mic-gain arguments win over the file. */
#define MIC_CAR_OVERRIDE "/home/meego/genesis_carplay/mic_source_car"
#define MIC_MIX_CH_DEFAULT 1                /* 1 = voice recognition: factory prompts play on hw:0,0 with it open */
#define MIC_CAR_GAIN_DEFAULT 0.5f           /* -6 dB: the raw left lane reached 32768 in the car */
static int  opt_mic_mix_ch = MIC_MIX_CH_DEFAULT;   /* <0 off */
static int  opt_mic_mix_ch_arg = 0, opt_mic_gain_arg = 0;   /* given on the command line */
/* While a mixing channel is open, play CarPlay voice on the factory voice
 * output (voice_out.h) instead of the main output, which the open mixing channel mutes
 * (measured). Only in car-mic opt-in mode; "voice=main" in the file turns it off. */
static int  opt_voice_tts = 1;
/* Navigation prompts mixed over the music: off unless this file exists. No log shows that the
 * adapter sends prompts apart from the music. */
/* Call-only echo cancellation, off unless this file exists (car microphone only). */
#ifndef ECHO_CANCEL_MARKER
#define ECHO_CANCEL_MARKER "/home/meego/genesis_carplay/echo_cancel_enable"
#endif
#ifndef NAV_AUDIO_MARKER
#define NAV_AUDIO_MARKER "/home/meego/genesis_carplay/nav_audio_enable"
#endif
static int  opt_nav_audio = 0;
static int  g_voice_out_on = 0;         /* CarPlay voice output (decode 5) started */
static int  opt_pcm_probe = 0;             /* enumerate PCM capabilities and exit      */
static int  opt_mic_rate = 0, opt_mic_ch = 0;   /* capture format override (0 = default) */
static int  opt_return_code = 59;               /* wheel key that brings CarPlay back */

/* CarPlay turn guidance on the factory cluster and HUD (cluster_nav.c). -1: decided by the opt-in
 * file CLUSTER_NAV_OPTIN at start; --cluster-nav 0|1 wins. TRANSMITS on the car's CAN bus when on. */
static int  opt_cluster_nav = -1;
/* Its distance units: -1 decided by CLUSTER_NAV_UNITS ("km") at start, else miles; --cluster-units km|mi wins. */
static int  opt_cluster_metric = -1;

/* Bounded hard-key takeover (off by default). See keys_xtest.h:
 * the forward path must verify itself against the X server before the real
 * device is grabbed, and the grab always self-releases. */
static int  opt_keys_grab = 0;
static int  opt_keys_grab_seconds = 90;         /* bounded test window          */
static const char *opt_keys_keymap = NULL;      /* rawcode -> action override   */
static const char *opt_keys_relay_name = NULL;  /* NULL = MICOM device name     */
static int  opt_keys_relay_vendor = 0;          /* 0 = 0x016e (is_micom rule)   */
static int  opt_keys_relay_product = 0;         /* 0 = 0x0002 (micom_buttons)   */
static int  opt_keys_relay_assume = 0;          /* grab without confirmation    */
static int  opt_keys_relay_confirm_ms = 10000;
static const char *opt_keys_release_file = NULL;
static const char *opt_keys_suppress = NULL;    /* extra raw codes to consume   */
static int  opt_keys_relay_selftest = 0;        /* pre-flight, never grabs      */
static int  opt_keys_grab_mech = 0;             /* 0 = xtest, 1 = uinput relay   */
static int  opt_keys_xtest_offset = 0;          /* <=0 = measured evdev+8        */
static int  opt_keys_xtest_selftest = 0;        /* verify XTEST only, never grab */

/* ---- globals ---- */
static volatile sig_atomic_t g_stop = 0;
static cpc_session *g_session = NULL;
static const char *g_transport_stage = "startup";
static int g_init_result;
static unsigned long g_transport_attempts;
static Display *g_dpy = NULL;
static Window   g_win = 0;

/* session statistics */
static volatile int g_streaming = 0;
static volatile int g_plugged = 0;
static unsigned long g_phase7 = 0, g_phase8 = 0;

/* Set by the explicit "phase 0 ended" / "phone unplugged" events. Only those
 * events mean CarPlay is really over: a phone sitting on a static CarPlay screen
 * legitimately stops producing video frames, so absence of data is NOT a
 * disconnect. */
static volatile int g_ended = 0;
/* Same events as g_ended, but never consumed: the route threads clear g_ended as
 * soon as they have seen it (150-300 ms), long before the UI's 5 s frame-age rule
 * could act on it, so a phone that left kept its last frame on the panel. */
static volatile int g_phone_gone = 0;

static int carplay_active(void);
static int g_current_session_live;
static unsigned long g_current_audio_mark, g_current_video_mark, g_current_idr_mark;
static pthread_mutex_t g_activity_lock = PTHREAD_MUTEX_INITIALIZER;

static double monotonic_seconds(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void activity_session_reset(int live)
{
    pthread_mutex_lock(&g_activity_lock);
    g_current_session_live = live;
    g_current_audio_mark = audio_chunks();
    g_current_video_mark = video_frames();
    g_current_idr_mark = video_nal_count(5);
    g_streaming = g_plugged = 0;
    pthread_mutex_unlock(&g_activity_lock);
}

static int session_available(void)
{
    int available;
    pthread_mutex_lock(&g_source_session_lock);
    available = g_source_session != NULL;
    pthread_mutex_unlock(&g_source_session_lock);
    return available;
}

/* Shared senders pin the published session until the operation completes.
 * Main removes it under this same lock before freeing it. Never use in a
 * signal handler or while already holding g_source_session_lock. */
static void session_command(uint32_t command)
{
    pthread_mutex_lock(&g_source_session_lock);
    if (g_source_session) cpc_session_send_command(g_source_session, command);
    pthread_mutex_unlock(&g_source_session_lock);
}
static void session_keyframe(void)
{
    pthread_mutex_lock(&g_source_session_lock);
    if (g_source_session) cpc_session_request_keyframe(g_source_session);
    pthread_mutex_unlock(&g_source_session_lock);
}
static void session_stop(void)
{
    pthread_mutex_lock(&g_source_session_lock);
    if (g_source_session) cpc_session_stop(g_source_session);
    pthread_mutex_unlock(&g_source_session_lock);
}


/* ---- native-UI handoff ----
 * Tapping the car/phone icon in CarPlay makes the adapter send
 * Command 3 (RequestHostUI); CarPlay's own minimise sends Command 14 (Hide).
 * Either way the user wants the factory UI, so we unmap our overlay. Pressing
 * the designated wheel key sends Command 410 (ShowUI) and maps it again - no
 * reboot, no phone reconnect. */
/* The GStreamer video sink calls XMapWindow on the WID it renders into, so a
 * plain unmap is undone within a second - that is what made the car icon work
 * only once. The window is therefore ALSO parked far off-screen; remapping it
 * cannot bring it back into view. */
#define UI_PARK_Y (-3000)

static Window ui_topmost_at(int cx, int cy);
static void   ui_win_name(Window w, char *out, size_t outlen);
static void   ui_keep_parked(void);
static void   ui_tick(void);
static void   ui_pump(void);
static void   msleep_us(long us);

/* The camera and foreground checks inspect every root child, several requests per
 * window and tick. A factory window that closes in between makes the X server
 * answer with an error, and Xlib's default handler then ends the program with
 * exit(1), its message only on stderr. */
#define XE_BAD_WINDOW    3
#define XE_BAD_DRAWABLE  9
#define XE_GET_ATTRS     3
#define XE_GET_GEOMETRY 14
#define XE_GET_PROPERTY 20

/* Only a read-only question about somebody else's window that is gone. The caller
 * gets a zero return and skips that window. */
static int x_error_window_gone(int code, int request, unsigned long xid, unsigned long own)
{
    if (code != XE_BAD_WINDOW && code != XE_BAD_DRAWABLE) return 0;
    if (request != XE_GET_ATTRS && request != XE_GET_GEOMETRY && request != XE_GET_PROPERTY) return 0;
    return xid != 0 && xid != own;
}

static XErrorHandler g_x_default_handler;
static volatile unsigned long g_x_gone;

/* Runs inside Xlib: no X call here except the default handler, which does not return. */
static int on_x_error(Display *dpy, XErrorEvent *e)
{
    int gone = x_error_window_gone(e->error_code, e->request_code, e->resourceid, g_win);
    unsigned long n = gone ? __sync_add_and_fetch(&g_x_gone, 1) : 0;
    if (!gone || n <= 20 || n % 1000 == 0)
        fprintf(stdout, "[x11] %s: error=%d request=%d.%d window=0x%lx own=0x%lx serial=%lu count=%lu\n",
                gone ? "window closed while being inspected - skipped" : "FATAL X error",
                e->error_code, e->request_code, e->minor_code, e->resourceid,
                (unsigned long)g_win, e->serial, n);
    if (gone) return 0;
    fflush(stdout);
    return g_x_default_handler(dpy, e);
}

static void ui_hide(const char *why)
{
    snprintf(g_display_yield_reason, sizeof(g_display_yield_reason), "%s", why);
    g_want_visible = g_await_reconnect = 0;
    g_owner_wait_until = 0;
    g_show_frame_mark = video_frames();
    if (g_ui_hidden) {
        video_pause(); /* A pending Show may have resumed the parked decoder. */
        return;
    }
    video_pause();          /* release the overlay BEFORE parking the window */
    if (g_dpy && g_win) {
        XMoveWindow(g_dpy, g_win, 0, UI_PARK_Y);
        XUnmapWindow(g_dpy, g_win);
        XFlush(g_dpy);
    }
    g_ui_hidden = 1;
    g_want_visible = 0;     /* cancel any pending "return to CarPlay" request */
    g_await_reconnect = 0;  /* an explicit hide supersedes auto-return */
    fprintf(stdout, "[ui] CarPlay hidden (%s) - native head unit UI is in control\n", why);
}

/* Request CarPlay in the foreground. NOTE: this deliberately does NOT map the
 * window. A full-screen override-redirect window with nothing drawing into it
 * paints black over the whole factory UI, so mapping is deferred until the
 * decoder is genuinely producing (see ui_tick), with a bounded give-up. Callers
 * that expect the window to be up immediately (e.g. /tmp/genesis_carplay_show)
 * must allow up to SHOW_TIMEOUT seconds. */
static void ui_show(void)
{
    if (!g_ui_hidden && !g_want_visible) {
        fprintf(stdout, "[ui] show ignored (already in the foreground)\n");
        return;
    }
    g_show_frame_mark = video_frames();
    video_resume();         /* decoder comes back on the next clean boundary */
    g_want_visible = 1;
    g_want_since = monotonic_seconds();
    g_gave_up = 0;
    if (session_available()) {
        session_command(CPC_CMD_SHOW_UI);
        session_keyframe();   /* fresh IDR for the redisplayed view */
    }
    fprintf(stdout, "[ui] CarPlay return requested - waiting for video before mapping\n");
}

/* Only a USER request selects audio. Camera/video repair calls ui_show()
 * directly, so they cannot steal a factory source selected in the meantime. */
static void owner_show(void)
{
    if (opt_native_source) {
        int ch;
        unsigned long seq;
        audio_route_factory_observation(&ch, &seq);
        pthread_mutex_lock(&g_source_lock);
        source_select(&g_source, seq);
        pthread_mutex_unlock(&g_source_lock);
    }
    if (!g_camera) {
        ui_show();
        if (g_want_visible) {
            g_owner_wait_until = monotonic_seconds() + OWNER_START_TIMEOUT;
            g_owner_pkt_mark = g_pkt_in;
        }
    }
}

/* Runs once a second: promote the request to a real window once video exists, or
 * give up so the factory UI is never left covered by an empty window. */
/* Is the factory reverse camera up? The camera window is literally named
 * "AppCamera"; being listed as a root child does NOT mean it is mapped, so the
 * map-state check is required. */
static int ui_camera_active(void)
{
    Window rr, pr, *kids = NULL;
    unsigned n = 0, i;
    int found = 0;
    if (!g_dpy) return 0;
    if (!XQueryTree(g_dpy, RootWindow(g_dpy, DefaultScreen(g_dpy)), &rr, &pr, &kids, &n))
        return 0;
    for (i = 0; i < n; i++) {
        XWindowAttributes ka;
        char nm[64];
        if (!XGetWindowAttributes(g_dpy, kids[i], &ka)) continue;
        if (ka.map_state != IsViewable) continue;
        ui_win_name(kids[i], nm, sizeof(nm));
        if (strstr(nm, "AppCamera")) { found = 1; break; }
    }
    if (kids) XFree(kids);
    return found;
}

/* Transition handling: called once per UI tick, before anything else. */
static void ui_camera_watch(void)
{
    int cam = ui_camera_active();
    if (cam && !g_camera) {
        g_camera = 1;
        g_was_visible_before_camera = (!g_ui_hidden && !g_want_visible);
        if (!g_ui_hidden) g_cam_hides++;
        /* A pending Show can have resumed decoding while still parked. */
        ui_hide("reverse camera");
        fprintf(stdout, "[ui] reverse camera ACTIVE - parking + releasing overlay "
                        "(was_visible=%d)\n", g_was_visible_before_camera);
    } else if (!cam && g_camera) {
        int restore = g_was_visible_before_camera;
        g_camera = 0;
        g_was_visible_before_camera = 0;
        fprintf(stdout, "[ui] reverse camera gone (restore=%d)\n", restore);
        /* Only resurrect CarPlay if it was genuinely visible before the camera: if the
         * user had parked it with HOME, coming out of reverse must not bring it back. */
        if (opt_native_source) {
            pthread_mutex_lock(&g_source_lock);
            restore = restore && g_source.selected;
            pthread_mutex_unlock(&g_source_lock);
        }
        if (restore) { ui_show(); g_cam_restores++; }
    }
}

static void ui_tick(void)
{
    /* The camera dominates: no promotion, no auto-return, no decoder-death or
     * session-lost handling while it is on screen. (The "session gone" branch below
     * sets g_want_visible/g_await_reconnect - without this guard it could re-arm a
     * promotion right on top of the camera, which is a direct cause of flicker.) */
    if (g_camera) return;

    /* Residual black-screen path: the decoder can die WHILE WE ARE SHOWN (phone
     * walked away, dongle dropped, gst-launch exited), leaving a full-screen
     * window with nothing drawing into it over the factory UI.
     *
     * Frame staleness is deliberately NOT used as the signal: a static CarPlay
     * screen legitimately sends almost no frames (measured ~1.4 fps with
     * multi-second gaps), so a frames-stale rule would hide CarPlay while the
     * user is looking at it. The child process itself is the honest signal.
     * Requiring a mapped window keeps this inert at startup. */
    (void)video_alive();     /* reap a dead decoder child wherever we are */

    /* A decoder that is only waiting for its first clean boundary (every promotion
     * restarts it, then asks for an IDR) is not a dead one: give it 3 s. */
    static double boundary_since;
    int alive = video_alive(), waiting = !alive && video_boundary_wait();
    if (!waiting) boundary_since = 0;
    else if (!boundary_since) boundary_since = monotonic_seconds();
    if (waiting && monotonic_seconds() - boundary_since < 3.0) alive = 1;

    if (!g_ui_hidden && !g_want_visible && g_win_mapped && !alive) {
        fprintf(stdout, "[ui] decoder died while shown - returning to the factory UI\n");
        ui_hide("decoder died");
        return;
    }

    /* Session gone (phone walked away / dropped): do not keep covering the factory
     * UI with a frozen last frame. The discriminator is the SESSION state - the
     * dongle's own unplug/phase events - never frame rate, because a static CarPlay
     * screen legitimately stops sending frames while the session is perfectly
     * healthy. Intent to return is kept, so a reconnect brings CarPlay back by
     * itself (subject to the same bounded give-up). */
    if (!g_ui_hidden && !g_want_visible && g_win_mapped &&
        (!session_available() || g_phone_gone) && video_last_frame_age() > 5.0) {
        fprintf(stdout, "[ui] session gone and no video for %.0fs - returning to the factory UI\n",
                video_last_frame_age());
        ui_hide("session lost");
        g_want_visible = 1;              /* come back automatically on reconnect */
        g_await_reconnect = 1;           /* and do NOT time out waiting for it */
        g_await_pkt_mark = g_pkt_in;     /* baseline for "is the dongle sending again?" */
        g_want_since = monotonic_seconds();
        return;
    }

    /* Auto-return across a lost session: the hide that got us here also PAUSED the
     * decoder, and a paused decoder drops every frame - so video_playing() can never
     * become true and the promotion below could never fire. (Observed in the car: CarPlay
     * did not come back on its own until the tile was tapped, which is what calls
     * video_resume().) Resume as soon as the session actually returns. */
    if (g_await_reconnect && video_paused()) {
        /* Three independent signs the session is back. The packet watermark matters
         * most: without it a dongle that resumes streaming WITHOUT re-sending
         * PHASE/PLUGGED left g_paused stuck at 1 forever, and every incoming frame
         * was discarded by the pause gate while the dongle kept streaming. */
        int session_back = g_plugged || g_streaming || (g_pkt_in != g_await_pkt_mark);
        if (session_back) {
            video_resume();
            if (session_available()) session_keyframe();
            fprintf(stdout, "[ui] session is back (plugged=%d streaming=%d pkt_in=%lu) - "
                            "decoder resumed, waiting for video to auto-return\n",
                    (int)g_plugged, (int)g_streaming, g_pkt_in);
        }
    }

    if (!g_want_visible) return;
    /* An early user tap survives transport/phone startup, with a finite
     * deadline. Data arrival starts the ordinary decoder wait. No auto-select. */
    if (g_owner_wait_until && g_pkt_in != g_owner_pkt_mark) {
        g_owner_wait_until = 0;
        g_want_since = monotonic_seconds();
    }

    if (video_frames() != g_show_frame_mark &&
        (video_playing() || (video_frames() > 0 && video_last_frame_age() >= 0.0 &&
                             video_last_frame_age() < 2.0))) {
        if (g_dpy && g_win) {
            XMoveWindow(g_dpy, g_win, opt_rx, opt_ry);
            XMapRaised(g_dpy, g_win);
            XFlush(g_dpy);
        }
        g_ui_hidden = 0;
        g_want_visible = 0;
        g_await_reconnect = 0;
        g_owner_wait_until = 0;
        /* The pipeline that got us here started while the window was still parked at
         * UI_PARK_Y, and MixVideoSink configures its EMGD overlay from the geometry
         * at start time - so the overlay sits off-screen and the user sees a FROZEN
         * image while frames keep decoding (observed after an auto-return).
         * Restart the pipeline now that the window is in its real position; the sink
         * re-reads the geometry and the overlay lands correctly. */
        if (!video_paused() && video_alive()) {
            video_pause();
            video_resume();
            if (session_available()) session_keyframe();
            fprintf(stdout, "[ui] pipeline restarted at the real window position "
                            "(overlay re-attached)\n");
        }
        fprintf(stdout, "[ui] video is live - CarPlay window mapped\n");
    } else if (monotonic_seconds() - g_want_since >= SHOW_TIMEOUT) {
        /* Waiting for a lost session to return is not a failure - keep waiting so a
         * reconnect restores CarPlay by itself, exactly as it did before. */
        if (g_await_reconnect) return;
        if (g_owner_wait_until && monotonic_seconds() < g_owner_wait_until) return;
        g_owner_wait_until = 0;
        g_want_visible = 0;
        video_pause(); /* No abandoned decoder/overlay after a timed-out Show. */
        if (!g_gave_up && session_available()) {
            g_gave_up = 1;
            session_keyframe();   /* one retry, then stop */
            fprintf(stdout, "[ui] gave up showing CarPlay - no video after %ds; "
                            "factory UI stays visible (keyframe re-requested)\n",
                    SHOW_TIMEOUT);
        } else {
            fprintf(stdout, "[ui] gave up showing CarPlay - no video after %ds; "
                            "factory UI stays visible\n", SHOW_TIMEOUT);
        }
    }
}

/* The video layer owns the CarPlay window and may re-map it on its own (stream
 * restart, pipeline relaunch). When that happens our hidden flag is stale and the
 * car icon silently stops working - a real bug once. So
 * the flag is re-derived from the real X state every second. */
/* Drain X events selected on the video window. */
static void ui_pump(void)
{
    XEvent ev;
    int guard = 0;
    if (!g_dpy) return;
    while (XPending(g_dpy) > 0 && guard++ < 64)
        XNextEvent(g_dpy, &ev);
}

/* --- fast, latency-critical half -------------------------------------------
 * Called every 300 ms. Both of these matter at that cadence: a window re-mapped
 * by the video sink must be re-parked promptly, and the factory HOME screen must
 * not stay covered for long. */
static void ui_keep_parked(void)
{
    XWindowAttributes wa;
    Window child;
    int wx = 0, wy = 0;
    if (!g_dpy || !g_win) return;
    if (!g_ui_hidden) return;
    if (!XGetWindowAttributes(g_dpy, g_win, &wa)) return;

    /* Self-heal: if the sink mapped the window again, park it once more. */
    XTranslateCoordinates(g_dpy, g_win, RootWindow(g_dpy, DefaultScreen(g_dpy)),
                          0, 0, &wx, &wy, &child);
    if (wa.map_state == IsViewable || wy != UI_PARK_Y) {
        XMoveWindow(g_dpy, g_win, 0, UI_PARK_Y);
        XUnmapWindow(g_dpy, g_win);
        XFlush(g_dpy);
    }
}

/* The physical HOME button. Detected from the MICOM hard-key device (code 37)
 * by the keys thread, NOT from window stacking.
 *
 * Watching for the factory Home window stacked ABOVE ours can never fire: our
 * window is override-redirect and full-screen, so Home is raised BELOW it and
 * ui_topmost_at() reports nothing foreign above us (`covered_by=-none-`).
 *
 * Reading the button directly is both simpler and strictly more reliable: it works
 * even when the CarPlay stream has stalled (which is exactly when the user reaches
 * for HOME), and the factory keeps its own HOME handling because we never grab the
 * input device. */
static void ui_yield_home(void)
{
    __sync_lock_test_and_set(&g_ui_hide_request, UI_HIDE_HOME);
}

static int ui_is_hidden(void) { return g_ui_hidden; }

/* XQueryTree returns root children bottom-to-top, so the last viewable child that
 * covers the point is the one the user actually sees there. */
static Window ui_topmost_at(int cx, int cy)
{
    Window rr, pr, *kids = NULL, top = 0;
    unsigned n = 0, i;
    if (!g_dpy) return 0;
    if (!XQueryTree(g_dpy, RootWindow(g_dpy, DefaultScreen(g_dpy)), &rr, &pr, &kids, &n))
        return 0;
    for (i = 0; i < n; i++) {
        XWindowAttributes ka;
        if (!XGetWindowAttributes(g_dpy, kids[i], &ka)) continue;
        if (ka.map_state != IsViewable) continue;
        if (ka.x <= cx && cx < ka.x + ka.width &&
            ka.y <= cy && cy < ka.y + ka.height) top = kids[i];
    }
    if (kids) XFree(kids);
    return top;
}

static void ui_win_name(Window w, char *out, size_t outlen)
{
    char *name = NULL;
    if (!out || !outlen) return;
    out[0] = 0;
    if (!g_dpy || !w) return;
    if (XFetchName(g_dpy, w, &name) && name) {
        snprintf(out, outlen, "%s", name);
        XFree(name);
    }
}

static void ui_probe(void)
{
    XWindowAttributes wa;
    int cx = opt_rx + opt_rw / 2, cy = opt_ry + opt_rh / 2;
    Window top = ui_topmost_at(cx, cy);
    g_win_mapped = 0;
    if (g_dpy && g_win && XGetWindowAttributes(g_dpy, g_win, &wa))
        g_win_mapped = (wa.map_state == IsViewable) ? 1 : 0;
    snprintf(g_covered_by, sizeof(g_covered_by), "-none-");
    if (top && top != g_win) {
        ui_win_name(top, g_covered_by, sizeof(g_covered_by));
        if (!g_covered_by[0]) snprintf(g_covered_by, sizeof(g_covered_by), "0x%lx",
                                       (unsigned long)top);
        /* A full-panel factory window taking the foreground is an explicit
         * display takeover, unlike a small OSD. Keep audio/session ownership;
         * release the EMGD overlay and require a user request to return.
         * Camera has already been handled by its dedicated watcher. */
        if (!g_camera && !g_ui_hidden && !g_want_visible && g_win_mapped &&
            XGetWindowAttributes(g_dpy, top, &wa) &&
            wa.x <= opt_rx && wa.y <= opt_ry &&
            wa.x + wa.width >= opt_rx + opt_rw &&
            wa.y + wa.height >= opt_ry + opt_rh) {
            ui_hide("full-screen factory foreground");
        }
    }
}

/* set when we detect we attached to an already-running CarPlay stream (video
 * arriving but no SPS, so the decoder can never leave PREROLLING). The session
 * is then dropped and re-established so the phone produces a fresh stream. */
static volatile int g_midstream = 0;
static int g_midstream_restarts = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
    /* Watchdog performs the lifetime-protected stop outside signal context. */
}

/* ---- audio focus / interruption state ----
 *
 * The adapter drives audio routing with 1-byte commands inside a 0x07 audio
 * packet. They tell us what stream is live so the microphone and the amplifier
 * are handled correctly:
 *
 *   INPUT_CONFIG / PHONECALL_START / SIRI_START  -> capture the car mic
 *   PHONECALL_STOP / SIRI_STOP                   -> stop capturing
 *   MEDIA_START/STOP, NAVI_START/STOP            -> media vs prompt (no ducking
 *                                                   needed: both mix into the
 *                                                   same PCM, and the phone
 *                                                   already ducks for prompts)
 *
 * Two hazards are handled explicitly:
 *   1. PHONECALL_START arrives ~130 ms BEFORE SIRI_STOP on Siri-dialled calls,
 *      so SIRI_STOP must not kill a microphone that a live call still needs.
 *   2. The adapter repeats OUTPUT_START/STOP every few seconds during a call as
 *      internal buffer management; those must never tear anything down.
 */
static volatile int g_media_on = 1, g_nav_on = 0, g_siri_on = 0, g_call_on = 0;

/* Diagnostics for the voice stream: media (48 kHz) is audible but 16 kHz voice
 * was not, so we need to know whether the adapter is sending real samples. */
/* g_pkt_in is declared near the UI state above so ui_tick() can read it. */
static volatile unsigned long g_voice_pkts = 0;
static volatile unsigned      g_voice_peak = 0;
static volatile unsigned      g_voice_len = 0;
static volatile unsigned      g_last_dt = 0, g_last_at = 0;
#define TONE_FILE "/tmp/genesis_carplay_tone"
static int g_mic_input_supported = 1; /* default 16k until INPUT_CONFIG */
static volatile int g_mic_recording = 0;    /* Command 1 sent, not yet stopped */
static volatile unsigned long g_focus_changes = 0;
static volatile unsigned g_incoming_calls = 0;

int carplay_call_active(void) { return g_call_on; }

static const char *audiocmd_name(unsigned c)
{
    switch (c) {
    case 0x01: return "OUTPUT_START";
    case 0x02: return "OUTPUT_STOP";
    case 0x03: return "INPUT_CONFIG";
    case 0x04: return "PHONECALL_START";
    case 0x05: return "PHONECALL_STOP";
    case 0x06: return "NAVI_START";
    case 0x07: return "NAVI_STOP";
    case 0x08: return "SIRI_START";
    case 0x09: return "SIRI_STOP";
    case 0x0A: return "MEDIA_START";
    case 0x0B: return "MEDIA_STOP";
    case 0x0E: return "INCOMING_CALL";
    case 0x0F: return "TBT_START";
    case 0x10: return "NAVI_COMPLETE";
    default:   return "?";
    }
}

/* Keep mixing (and the voice output) open while CarPlay voice still plays after the mic
 * closes: SIRI_STOP precedes OUTPUT_STOP, and Siri's reply ends inside that gap. */
static int voice_hold(void)
{
    return opt_voice_tts && opt_mic_mix_ch >= 0 && g_voice_out_on;
}

/* The factory's own voice functions need the voice output while they have the voice path. */
static int voice_out_wanted(int on) { return opt_voice_tts && on && mic_mix_factory_owner() < 0; }

static void mic_want(int on)
{
    if (!opt_mic) return;
    if (opt_mic_source == 1) {
        /* Phone microphone: the adapter captures it itself, so there is nothing
         * to stream from here - just remember the voice state. */
        if (on && !g_mic_recording) { g_mic_recording = 1; fprintf(stdout, "[focus] voice active (phone mic)\n"); }
        else if (!on && g_mic_recording) { g_mic_recording = 0; fprintf(stdout, "[focus] voice idle (phone mic)\n"); }
        return;
    }
    if (on && !g_mic_recording) {
        /* Factory order: mic clock 12.288 MHz (GPIO230, as the factory does before
         * voice), then mixing, then capture. Without it the mic runs at ~44.1k frames/s
         * until factory voice recognition has run once since boot (measured). */
        mic_clock_ensure();
        mic_mix_want(1);
        voice_out_want(voice_out_wanted(1));
        if (session_available()) session_command(CPC_CMD_START_RECORD_MIC);
        g_mic_recording = 1;
        mic_set_active(1);
        fprintf(stdout, "[focus] microphone ON\n");
    } else if (!on && g_mic_recording) {
        if (session_available()) session_command(CPC_CMD_STOP_RECORD_MIC);
        g_mic_recording = 0;
        mic_set_active(0);
        mic_mix_want(voice_hold());
        voice_out_want(voice_out_wanted(voice_hold()));
        fprintf(stdout, "[focus] microphone OFF\n");
    }
}

/* Mixing and the voice output follow mic || voice output (car-mic mode only). */
static void voice_path_sync(void)
{
    int on;
    if (!opt_mic || opt_mic_source == 1) return;
    on = g_mic_recording || voice_hold();
    mic_mix_want(on);
    voice_out_want(voice_out_wanted(on));
}

static void echo_call(int active)
{
    ec_stats s;
    if (!ec_armed()) return;
    if (!ec_call(active)) return;
    if (active) return;
    ec_get_stats(&s);
    fprintf(stdout, "[echo] cancelled=%lu bypassed=%lu no_ref=%lu resyncs=%lu ref_ppm=%d mic_ppm=%d "
            "ref_missing=%lu/%lu queued_ms(min/avg/max)=%d/%d/%d\n",
            s.frames, s.bypassed, s.no_ref, s.resyncs, s.ref_ppm, s.mic_ppm,
            s.missing, s.wanted, s.queued_min_ms, s.queued_avg_ms, s.queued_max_ms);
}

/* The call flag is re-read for every packet, so a path that clears it without telling
 * the canceller can never leave Siri going through it. */
static int echo_capture(int16_t *pcm, unsigned n, long avail)
{
    return g_call_on ? ec_capture(pcm, n, avail) : 0;
}

static void on_audio_cmd(unsigned decode_type, unsigned audio_type, unsigned cmd)
{
    fprintf(stdout, "[session] AUDIO_CMD decode=%u type=%u cmd=0x%02x (%s)\n",
            decode_type, audio_type, cmd, audiocmd_name(cmd));

    switch (cmd) {
    case 0x03:  /* INPUT_CONFIG: the adapter states the mic format it expects */
        g_mic_input_supported = decode_type == CPC_AUDIO_16K;
        if (!g_mic_input_supported)
            fprintf(stdout, "[focus] unsupported mic decode=%u; HU uplink disabled\n", decode_type);
        break;
    case 0x04: g_call_on = 1; echo_call(1); g_focus_changes++; fprintf(stdout, "[focus] CALL start\n"); break;
    case 0x05: g_call_on = 0; echo_call(0); g_focus_changes++; fprintf(stdout, "[focus] CALL end\n"); break;
    case 0x06: g_nav_on = 1;  g_focus_changes++; fprintf(stdout, "[focus] NAV prompt start\n"); break;
    case 0x07: g_nav_on = 0;  g_focus_changes++; fprintf(stdout, "[focus] NAV prompt end\n"); break;
    case 0x08: g_siri_on = 1; g_focus_changes++; fprintf(stdout, "[focus] SIRI start\n"); break;
    case 0x09: g_siri_on = 0; g_focus_changes++; fprintf(stdout, "[focus] SIRI end\n"); break;
    case 0x0A: g_media_on = 1; g_focus_changes++; fprintf(stdout, "[focus] MEDIA start\n"); break;
    case 0x0B: g_media_on = 0; g_focus_changes++; fprintf(stdout, "[focus] MEDIA stop\n"); break;
    case 0x01: if (decode_type == CPC_AUDIO_16K && !(opt_nav_audio && audio_type == CPC_AUDIO_TYPE_NAV)) g_voice_out_on = 1; break;
    case 0x02: if (decode_type == CPC_AUDIO_16K && !(opt_nav_audio && audio_type == CPC_AUDIO_TYPE_NAV)) g_voice_out_on = 0; break;
    case 0x0E: g_incoming_calls++; fprintf(stdout, "[focus] INCOMING CALL (%u)\n", g_incoming_calls); break;
    default: break;
    }

    /* The microphone follows Siri and calls. A live call always wins, because
     * PHONECALL_START can precede SIRI_STOP. */
    if (cmd == 0x04 || cmd == 0x05 || cmd == 0x08 || cmd == 0x09 || cmd == 0x03)
        mic_want((g_call_on || g_siri_on) && (opt_mic_source == 1 || g_mic_input_supported));
    if (opt_nav_audio && audio_type == CPC_AUDIO_TYPE_NAV) {
        if (cmd == 0x02 || cmd == 0x10) audio_duck(1.0f, 0.5f);   /* prompt over: music back */
        return;                         /* a 16 kHz prompt is not CarPlay voice */
    }
    if ((cmd == 0x01 || cmd == 0x02) && decode_type == CPC_AUDIO_16K)
        voice_path_sync();
}

/* ---- CPC200 event handling ---- */
static void on_event(void *user, const cpc_event_t *ev)
{
    (void)user;
    switch (ev->type) {
    case CPC_EV_PLUGGED:
        if (opt_android_auto && ev->len >= 8 && ev->a == CPC_PHONE_ANDROID_AUTO && ev->b <= 1)
            fprintf(stdout, "[session] ANDROID AUTO transport=%s\n", ev->b ? "wireless" : "usb");
        g_ended = 0; g_phone_gone = 0;
        g_plugged = 1;
        fprintf(stdout, "[session] PHONE PLUGGED phoneType=%u wifi=%u\n", ev->a, ev->b);
        break;
    case CPC_EV_PHASE:
        if (ev->a == CPC_PHASE_CONNECTING) { g_phase7++; fprintf(stdout, "[session] PHASE 7 CONNECTING\n"); }
        else if (ev->a == CPC_PHASE_STREAMING) {
            g_phase8++; g_streaming = 1; g_ended = 0; g_phone_gone = 0;
            fprintf(stdout, "[session] PHASE 8 STREAMING%s\n", opt_android_auto ? "" : " - CarPlay active");
        } else if (ev->a == CPC_PHASE_ENDED) {
            g_streaming = 0; g_plugged = 0; g_ended = 1; g_phone_gone = 1;
            pthread_mutex_lock(&g_source_session_lock);
            g_source_pkt_mark = g_pkt_in;
            g_source_audio_mark = audio_chunks();
            pthread_mutex_unlock(&g_source_session_lock);
            fprintf(stdout, "[session] PHASE 0 ENDED\n");
            if (opt_cluster_nav > 0) cluster_nav_session_end();
            g_siri_on = g_call_on = 0;
            echo_call(0);
            g_voice_out_on = 0;
            mic_want(0);
            voice_path_sync();
        }
        break;
    case CPC_EV_UNPLUGGED:
        g_streaming = 0; g_plugged = 0; g_ended = 1; g_phone_gone = 1;
        g_siri_on = g_call_on = 0;
        echo_call(0);
        g_voice_out_on = 0;
        mic_want(0);
        voice_path_sync();
        pthread_mutex_lock(&g_source_session_lock);
        g_source_pkt_mark = g_pkt_in;
        g_source_audio_mark = audio_chunks();
        pthread_mutex_unlock(&g_source_session_lock);
        fprintf(stdout, "[session] PHONE UNPLUGGED\n");
        if (opt_cluster_nav > 0) cluster_nav_session_end();
        break;
    case CPC_EV_RAW:
        /* 0x2A dashboard data; the adapter copies subtype 200 and returns at once */
        if (opt_cluster_nav > 0 && ev->type_id == 0x2A) cluster_nav_push(ev->data, ev->data_len);
        break;
    case CPC_EV_VIDEO:
        g_ended = 0; g_phone_gone = 0;
        g_pkt_in++;                  /* dongle is still sending video */
        if (opt_video) video_push(ev->data, ev->data_len);
        break;
    case CPC_EV_AUDIO:
        g_ended = 0; g_phone_gone = 0;
        /* Media (type 1) and nav prompts (type 2) both play through the one sink.
         * Voice (Siri/calls) also arrives here, but as 16 kHz MONO with
         * decode_type=5 - audio_push_format converts it, because feeding 16 kHz
         * into a 48 kHz stereo PCM would play it three octaves too slow. */
        if (ev->data_len == 4 && ev->len == 16) {     /* no PCM: volume for the media stream */
            float volume, seconds;
            memcpy(&volume, ev->payload + 4, 4);
            memcpy(&seconds, ev->data, 4);
            fprintf(stdout, "[audio] adapter volume %.2f over %.2f s (type %u)\n", volume, seconds, ev->b);
            if (opt_nav_audio) {
                if (opt_audio) audio_duck(volume, seconds);
                break;
            }
        }
        g_last_dt = ev->a;
        g_last_at = ev->b;
        if (ev->a == CPC_AUDIO_16K) {
            /* measure the raw voice samples so silence can be told from a
             * conversion/playback problem */
            const int16_t *s = (const int16_t *)ev->data;
            unsigned n = ev->data_len / 2, i, pk = g_voice_peak;
            for (i = 0; i < n; i++) {
                int v = s[i] < 0 ? -s[i] : s[i];
                if ((unsigned)v > pk) pk = (unsigned)v;
            }
            g_voice_peak = pk;
            g_voice_len = ev->data_len;
            g_voice_pkts++;
        }
        if (opt_nav_audio && opt_audio && ev->b == CPC_AUDIO_TYPE_NAV) {
            audio_push_nav(ev->data, ev->data_len, ev->a);
        } else if (opt_audio && (ev->b == CPC_AUDIO_TYPE_MAIN || ev->b == CPC_AUDIO_TYPE_NAV)) {
            /* voice_out_push() refuses unless the voice output is open (car-microphone mode) */
            if (!(ev->a == CPC_AUDIO_16K && voice_out_push(ev->data, ev->data_len) == 0))
                audio_push_format(ev->data, ev->data_len, ev->a, 1.0f);
        }
        break;
    case CPC_EV_AUDIO_CMD:
        on_audio_cmd(ev->a, ev->b, ev->data_len ? ev->data[0] : 0);
        break;
    case CPC_EV_COMMAND:
        if (ev->a == CPC_CMD_REQUEST_HOST_UI)
            __sync_lock_test_and_set(&g_ui_hide_request, UI_HIDE_HOST);
        else if (ev->a == CPC_CMD_HIDE)
            __sync_lock_test_and_set(&g_ui_hide_request, UI_HIDE_MINIMISE);
        else fprintf(stdout, "[session] COMMAND %u\n", ev->a);
        break;
    case CPC_EV_SOFTWAREVER:
        fprintf(stdout, "[session] FIRMWARE %.*s\n", (int)ev->data_len, ev->data);
        break;
    default:
        break;
    }
}

/* ---- touch → CPC200 ---- */
static int ui_is_hidden(void);

static void on_touch(void *user, float x, float y, int action, int id)
{
    cpc_session *s = (cpc_session *)user;
    cp_mtouch_point_t p;

    /* The native Home tile owns return taps while this overlay is hidden. */
    if (ui_is_hidden()) return;
    if (!s) return;
    p.x = x; p.y = y;
    p.action = (action == 1) ? CPC_TOUCH_DOWN : (action == 0 ? CPC_TOUCH_UP : CPC_TOUCH_MOVE);
    p.pointer_id = (uint32_t)id;
    cpc_session_send_touch_multi(s, &p, 1);
}

/* ---- X11 overlay window ----
 * Prepared unmapped before worker startup. Only the UI loop maps it after
 * decodable video exists; the video callback returns the already-published XID. */
static Window create_overlay_window(void *user)
{
    XSetWindowAttributes attrs;
    int screen;
    Window root;

    (void)user;
    if (g_win) return g_win;

    if (!g_dpy) {
        g_dpy = XOpenDisplay(NULL);
        if (!g_dpy) { fprintf(stdout, "[x11] cannot open display\n"); return 0; }
    }

    screen = DefaultScreen(g_dpy);
    root = RootWindow(g_dpy, screen);

    memset(&attrs, 0, sizeof(attrs));
    attrs.override_redirect = True;
    attrs.background_pixel = BlackPixel(g_dpy, screen);
    attrs.backing_store = Always;
    attrs.event_mask = ExposureMask | KeyPressMask | StructureNotifyMask;

    g_win = XCreateWindow(g_dpy, root, opt_rx, opt_ry,
                          (unsigned)opt_rw, (unsigned)opt_rh, 0,
                          CopyFromParent, InputOutput, CopyFromParent,
                          CWOverrideRedirect | CWBackPixel | CWBackingStore | CWEventMask,
                          &attrs);
    if (!g_win) { fprintf(stdout, "[x11] XCreateWindow failed\n"); return 0; }

    XStoreName(g_dpy, g_win, "GenesisCarPlay");
    XMoveWindow(g_dpy, g_win, 0, UI_PARK_Y);
    XFlush(g_dpy);
    fprintf(stdout, "[x11] overlay window 0x%lx prepared unmapped for %d,%d %dx%d\n",
            (unsigned long)g_win, opt_rx, opt_ry, opt_rw, opt_rh);
    return g_win;
}

/* ---- watchdog: stop file ---- */
static void *watchdog_thread(void *arg)
{
    (void)arg;
    while (!g_stop) {
        sleep(1);
        if (access(STOP_FILE, F_OK) == 0) {
            fprintf(stdout, "[main] stop file %s found - exiting\n", STOP_FILE);
            g_stop = 1;
            if (session_available()) session_stop();
            break;
        }
    }
    if (g_stop) session_stop();
    return NULL;
}

/* ---- fast UI loop ----------------------------------------------------------
 * The status loop only runs every 5 s, which is far too coarse for this state
 * machine: up to 5 s of black screen before yielding to HOME, and up to 5 s of
 * lag after the user taps the CarPlay tile. This loop does only the cheap,
 * latency-critical work (X events, promotion/timeout, HOME detection, the
 * out-of-band triggers). Parked-window self-heal is in here too, because a
 * window re-mapped by the video sink must be re-parked promptly. */
/* Record suspected stalls without changing visibility. A static CarPlay screen
 * can legitimately stop sending packets, so this is diagnostic only. */
static void ui_maybe_snapshot_fault(void)
{
    static unsigned long last_pkt, last_fed, logged_pipe_errors, logged_queue_drop;
    static double last_pkt_at, last_fed_at, last_snapshot_at;
    double now = monotonic_seconds();
    unsigned long pkt = g_pkt_in, fed = video_frames();
    unsigned long pipe_errors = video_pipe_write_failures();
    unsigned long queue_drop = video_dropped();
    const char *reason = NULL;
    FILE *f;

    if (!last_pkt_at) last_pkt_at = last_fed_at = now;
    if (pkt != last_pkt) { last_pkt = pkt; last_pkt_at = now; }
    if (fed != last_fed) { last_fed = fed; last_fed_at = now; }
    if (g_gave_up && pkt == g_owner_pkt_mark && fed == g_show_frame_mark) {
        reason = "owner-show-timeout-no-video-packets";
    } else if (pipe_errors != logged_pipe_errors) {
        reason = "pipe-write-failed";
    } else if (queue_drop != logged_queue_drop) {
        reason = "video-queue-overflow";
    } else if (!g_ui_hidden && !g_camera && (g_streaming || g_plugged) &&
               pkt > 0 && pkt > fed && now - last_fed_at >= 5) {
        reason = "packets-arrive-but-decoder-not-fed";
    } else if (!g_ui_hidden && !g_camera && (g_streaming || g_plugged) &&
               pkt > 0 && now - last_pkt_at >= 20) {
        reason = "video-packets-idle";
    }
    if (!reason || (last_snapshot_at && now - last_snapshot_at < 300)) return;
    { struct stat st;
      if (stat(opt_snapshot_log, &st) == 0 && st.st_size >= 1048576) {
          char backup[1024];
          snprintf(backup, sizeof(backup), "%s.1", opt_snapshot_log);
          rename(opt_snapshot_log, backup);
      }
    }
    f = fopen(opt_snapshot_log, "a");
    if (!f) return;
    last_snapshot_at = now;
    logged_pipe_errors = pipe_errors;
    logged_queue_drop = queue_drop;
    fprintf(f, "\n=== time=%ld reason=%s ===\n", (long)time(NULL), reason);
    fprintf(f, "pkt_in=%lu fed=%lu drop_paused=%lu queue_drop=%lu session_present=%d "
               "plugged=%d streaming=%d hidden=%d want_visible=%d "
               "camera=%d window_mapped=%d amp=%d\n",
            pkt, fed, video_dropped_paused(), queue_drop, session_available(),
            (int)g_plugged, (int)g_streaming, (int)g_ui_hidden,
            (int)g_want_visible, (int)g_camera, g_win_mapped, (int)g_route_held);
    fprintf(f, "transport_stage=%s init_result=%d transport_attempts=%lu\n",
            g_transport_stage, g_init_result, g_transport_attempts);
    video_snapshot(f);
    fclose(f);
    fprintf(stdout, "[diag] fault snapshot: %s\n", reason);
}

    /* Machine-readable state for external controllers (a launcher). Log
     * scraping is fragile; this is the authoritative answer to "is CarPlay
     * running, is it connected, and is it hidden or in the foreground?".
     * Written each UI tick (about 150-300 ms), atomically via rename. */
static void ui_publish_state(void)
{
    {
        static unsigned long st_seq = 0;
        FILE *sf = fopen("/tmp/genesis_carplay_state.tmp", "w");
        if (sf) {
        fprintf(sf, "pid=%d\n", (int)getpid());
        fprintf(sf, "projection=%s\n", opt_android_auto ? "androidauto" : "carplay");
        fprintf(sf, "mic_effective=%s\nmic_rejected=%d\n",
                !opt_mic ? "Off" : opt_mic_source == 1 ? "Phone" :
                opt_mic_source == 2 ? "Auto" : "Car", mic_override_rejected);
        fprintf(sf, "seq=%lu\n", ++st_seq);
        fprintf(sf, "hidden=%d\n", g_ui_hidden ? 1 : 0);
        fprintf(sf, "carplay=%s\n",
            carplay_active() ? "active" : (g_plugged ? "connecting" : "disconnected"));
        fprintf(sf, "video=%s\n", video_playing() ? "playing" : "stopped");
        fprintf(sf, "amp=%s\n", g_route_held ? "0x41" : "none");
        fprintf(sf, "frames=%lu\n", video_frames());
        /* Later additions; existing keys stay unchanged. */
        fprintf(sf, "window_mapped=%d\n", g_win_mapped ? 1 : 0);
        fprintf(sf, "want_visible=%d\n", g_want_visible ? 1 : 0);
        fprintf(sf, "covered_by=%s\ndisplay_yield_reason=%s\n",
                g_covered_by, g_display_yield_reason);
        fprintf(sf, "video_age_s=%.0f\n", video_last_frame_age());
        /* Frozen-stream instrumentation: splits "dongle stopped sending" from
         * "our SPS gate is stuck" from "our pause gate ate it". */
        fprintf(sf, "pkt_in=%lu\n", g_pkt_in);
        fprintf(sf, "transport_stage=%s\ninit_result=%d\ntransport_attempts=%lu\n",
                g_transport_stage, g_init_result, g_transport_attempts);
        fprintf(sf, "fed=%lu\n", video_frames());
        fprintf(sf, "drop_paused=%lu\n", video_dropped_paused());
        fprintf(sf, "camera=%d\n", g_camera ? 1 : 0);
        fprintf(sf, "cam_hides=%lu\n", g_cam_hides);
        fprintf(sf, "cam_restores=%lu\n", g_cam_restores);
        pthread_mutex_lock(&g_source_lock);
        fprintf(sf, "native_source=%d\nsource_selected=%d\n",
                opt_native_source && opt_audio_route, g_source.selected);
        fprintf(sf, "source_monitor=%d\nsource_initializing=%d\n",
                audio_route_monitor_alive(), g_route_initializing);
        fprintf(sf, "owner_start_wait=%d\ndecoder_paused=%d\n",
                g_owner_wait_until != 0, video_paused());
        pthread_mutex_unlock(&g_source_lock);
        fclose(sf);
        rename("/tmp/genesis_carplay_state.tmp", "/tmp/genesis_carplay_state");
        }
}
}

static void *ui_thread(void *arg)
{
    (void)arg;
    while (!g_stop) {
        int hide_request = __sync_lock_test_and_set(&g_ui_hide_request, 0);
        int show_request = __sync_lock_test_and_set(&g_ui_show_request, 0);
        if (hide_request) {
            ui_hide(hide_request == UI_HIDE_HOME ? "physical HOME button" :
                    hide_request == UI_HIDE_HOST ? "car/phone icon in CarPlay" : "CarPlay minimised");
            show_request = 0; /* A simultaneous hide wins. */
        }
        if (g_source_hide_requested) {
            g_source_hide_requested = 0;
            ui_hide("factory source selected");
            g_want_visible = g_await_reconnect = g_was_visible_before_camera = 0;
        }
        ui_camera_watch();    /* camera dominates: check before promotion */
        if (show_request) owner_show();
        keys_idle_loan_tick(); /* Apps must open with no adapter ever seen */
        ui_probe();           /* fresh X truth for every check below */
        ui_pump();
        ui_tick();
        ui_keep_parked();
        ui_publish_state();   /* 300 ms cadence so transient states are observable */
        ui_maybe_snapshot_fault();

        /* /tmp/genesis_carplay_show = REQUEST to return, not an instant action: the
         * window is mapped only once video is actually being produced, so allow up
         * to SHOW_TIMEOUT (10s) before expecting a visible change. If no video
         * arrives we deliberately leave the factory UI up - an empty full-screen
         * window would paint black over it. */
        if (access("/tmp/genesis_carplay_hide", F_OK) == 0) {
            unlink("/tmp/genesis_carplay_hide");
            ui_hide("test trigger");
        }
        if (opt_native_source && !g_route_initializing && access("/tmp/genesis_carplay_source_select", F_OK) == 0) {
            unlink("/tmp/genesis_carplay_source_select");
            owner_show();
        }
        if (access("/tmp/genesis_carplay_show", F_OK) == 0) {
            unlink("/tmp/genesis_carplay_show");
            owner_show();
        }
        /* --- control hook: re-sequence CarPlay without touching power ---------
         * Drops the CPC200 session and lets the existing mid-stream recovery hold
         * off the bus ~12 s, which forces the phone to re-establish CarPlay with a
         * fresh stream (SPS/PPS/IDR). This is the "reboot CarPlay" action: no
         * head-unit power cycle, no frontend restart, session object preserved. */
        if (access("/tmp/genesis_carplay_recarplay", F_OK) == 0) {
            unlink("/tmp/genesis_carplay_recarplay");
            if (session_available()) {
                g_midstream = 1;
                fprintf(stdout, "[ctl] CarPlay re-sequence requested - dropping the "
                                "session for a fresh stream (hold ~12s)\n");
                session_stop();
            } else {
                fprintf(stdout, "[ctl] re-sequence requested but there is no session\n");
            }
        }
        /* Control hook: re-attach the USB/session without restarting the process. */
        if (access("/tmp/genesis_carplay_usbreset", F_OK) == 0) {
            unlink("/tmp/genesis_carplay_usbreset");
            if (session_available()) {
                fprintf(stdout, "[ctl] USB/session reset requested\n");
                session_stop();
            }
        }
        if (access("/tmp/genesis_carplay_video_restart", F_OK) == 0) {
            unlink("/tmp/genesis_carplay_video_restart");
            if (!g_camera && !g_ui_hidden && session_available()) {
                ui_hide("DEV video restart"); /* shuts down decoder and releases overlay */
                ui_show();                  /* remaps only after fresh video */
                fprintf(stdout, "[ctl] video-only restart requested\n");
            } else {
                fprintf(stdout, "[ctl] video restart ignored (camera/hidden/no session)\n");
            }
        }
        if (access("/tmp/genesis_carplay_release_amp", F_OK) == 0) {
            unlink("/tmp/genesis_carplay_release_amp");
            g_route_suppressed = 1;
            fprintf(stdout, "[ctl] amp route release requested\n");
        }
        msleep_us(150000);
    }
    return NULL;
}

/* ---- periodic status + pipeline watchdog (never changes X stacking) ---- */
static void *status_thread(void *arg)
{
    int kf_boosts = 0;
    (void)arg;
    while (!g_stop) {
        sleep(5);
        if (g_stop) break;
        rotate_owned_log(stdout);
        rotate_owned_log(stderr);
        video_bound_log();

        /* If we are receiving video but the factory pipeline never reached
         * PLAYING, it is stuck waiting for codec data: ask the dongle for an IDR
         * so h264parse gets SPS/PPS. */
        if (opt_video && session_available() && video_frames() > 0 && !video_playing() &&
            kf_boosts < 12) {
            session_keyframe();
            kf_boosts++;
            fprintf(stdout, "[status] pipeline not PLAYING - keyframe request %d\n", kf_boosts);
        }

        /* We attached to an already-running stream: frames keep arriving but none
         * carries an SPS/PPS, so the decoder can never start. The only reliable
         * cure is a fresh stream — drop the session and let the phone
         * re-establish CarPlay (the CPC200 re-advertises after re-init). */
        if (opt_video && session_available() && !video_playing() &&
            video_frames() == 0 && video_skipped() > 150 && !g_midstream) {
            if (g_midstream_restarts < 6) {
                g_midstream_restarts++;
                g_midstream = 1;
                fprintf(stdout, "[status] MID-STREAM ATTACH (skipped %lu frames, no SPS) - "
                                "forcing session restart %d/6\n",
                        video_skipped(), g_midstream_restarts);
                session_stop();
            } else {
                fprintf(stdout, "[status] MID-STREAM ATTACH persists after 6 restarts - "
                                "leaving session up (screen stays black)\n");
            }
        }

        /* The /tmp/genesis_carplay_{show,hide} triggers are handled by ui_thread
         * every 300 ms, so they react promptly. */

        if (access(TONE_FILE, F_OK) == 0) {
            /* Prove the 16 kHz voice path end to end: synthesise mono voice-rate
             * PCM and push it through exactly the same conversion + sink. */
            static int16_t tone[16000];
            int i, f;
            unlink(TONE_FILE);
            for (f = 0; f < 4; f++) {
                for (i = 0; i < 8000; i++)
                    tone[i] = (int16_t)(12000.0 * ((i / 30) % 2 ? 1 : -1));  /* ~533 Hz */
                audio_push_format((const unsigned char *)tone, 16000, CPC_AUDIO_16K, 1.0f);
            }
            fprintf(stdout, "[diag] injected 2s test tone through the 16 kHz voice path\n");
        }

        fprintf(stdout, "[status] IN %lu pkt | fed=%lu dropPaused=%lu | VIDEO %lu f %lu B drop=%lu skip=%lu play=%d "
                        "NAL[sps=%lu pps=%lu idr=%lu p=%lu] | AUDIO %lu ch %lu B ur=%lu cv=%lu | "
                        "TOUCH %lu | CAM %d/%lu/%lu | KEYS %lu/%lu vol=%d grab=%d cons=%lu re=%lu | MIC %lu f pk=%u%s | VOICE %lu pkt len=%u pk=%u | FOCUS%s%s%s%s | %s%s\n",
                g_pkt_in, video_frames(), video_dropped_paused(),
                video_frames(), video_bytes(), video_dropped(), video_skipped(), video_playing(),
                video_nal_count(7), video_nal_count(8), video_nal_count(5), video_nal_count(1),
                audio_chunks(), audio_bytes(), audio_underruns(), audio_converted(),
                touch_events(),
                (int)g_camera, g_cam_hides, g_cam_restores,
                keys_events(), keys_actions(), keys_volume(),
                keys_grab_active(), keys_consumed(), keys_reinjected(),
                mic_frames(), mic_peak(), mic_is_active() ? " ON" : " off",
                g_voice_pkts, g_voice_len, g_voice_peak,
                g_media_on ? " media" : "",
                g_nav_on   ? " nav"   : "",
                g_siri_on  ? " siri"  : "",
                g_call_on  ? " CALL"  : "",
                carplay_active() ? "CARPLAY ACTIVE"
                                 : (g_plugged ? "CONNECTING" : "WAITING"),
                g_route_held ? " [amp=0x41]" : "");
    }
    return NULL;
}

/* usleep() is not exposed by this glibc under _POSIX_C_SOURCE */
static void msleep_us(long us)
{
    struct timespec ts;
    ts.tv_sec  = us / 1000000;
    ts.tv_nsec = (us % 1000000) * 1000;
    nanosleep(&ts, NULL);
}

/* ---- args ---- */
static void parse_args(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--android-auto")) opt_android_auto = 1;
        else if (!strcmp(argv[i], "--android-auto-off")) opt_android_auto_off = 1;
        else if (!strcmp(argv[i], "--settings-dir") && i + 1 < argc) opt_settings_dir = argv[++i];
        else if (!strcmp(argv[i], "--no-video")) opt_video = 0;
        else if (!strcmp(argv[i], "--no-audio")) opt_audio = 0;
        else if (!strcmp(argv[i], "--no-touch")) opt_touch = 0;
        else if (!strcmp(argv[i], "--panel") && i + 2 < argc) { opt_panel_w = atoi(argv[++i]); opt_panel_h = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "--rect") && i + 4 < argc) {
            opt_rx = atoi(argv[++i]); opt_ry = atoi(argv[++i]);
            opt_rw = atoi(argv[++i]); opt_rh = atoi(argv[++i]);
        }
        else if (!strcmp(argv[i], "--screen-mm") && i + 2 < argc) {
            opt_screen_mm_w = atoi(argv[++i]); opt_screen_mm_h = atoi(argv[++i]);
        }
        else if (!strcmp(argv[i], "--audio-dev") && i + 1 < argc) opt_audio_dev = argv[++i];
        else if (!strcmp(argv[i], "--touch-dev") && i + 1 < argc) opt_touch_dev = argv[++i];
        else if (!strcmp(argv[i], "--cluster-nav") && i + 1 < argc) opt_cluster_nav = atoi(argv[++i]) ? 1 : 0;
        else if (!strcmp(argv[i], "--cluster-units") && i + 1 < argc) opt_cluster_metric = !strcmp(argv[++i], "km");
        else if (!strcmp(argv[i], "--test-file") && i + 1 < argc) opt_test_file = argv[++i];
        else if (!strcmp(argv[i], "--snapshot-log") && i + 1 < argc) opt_snapshot_log = argv[++i];
        else if (!strcmp(argv[i], "--audio-route")) opt_audio_route = 1;
        else if (!strcmp(argv[i], "--native-source")) { opt_native_source = 1; opt_audio_route = 1; }
        /* OEM-baseline features */
        else if (!strcmp(argv[i], "--keys")) opt_keys = 1;
        else if (!strcmp(argv[i], "--hardkey-dev") && i + 1 < argc) opt_hardkey_dev = argv[++i];
        else if (!strcmp(argv[i], "--dial-dev") && i + 1 < argc) opt_dial_dev = argv[++i];
        else if (!strcmp(argv[i], "--mic")) opt_mic = 1;
        else if (!strcmp(argv[i], "--mic-dev") && i + 1 < argc) opt_mic_dev = argv[++i];
        else if (!strcmp(argv[i], "--mic-gain") && i + 1 < argc) { opt_mic_gain = (float)atof(argv[++i]); opt_mic_gain_arg = 1; }
        else if (!strcmp(argv[i], "--mic-source") && i + 1 < argc) {
            const char *v = argv[++i];
            opt_mic_source = !strcmp(v, "phone") ? 1 : (!strcmp(v, "auto") ? 2 : 0);
        }
        else if (!strcmp(argv[i], "--volume-forward")) opt_volume_forward = 1;
        else if (!strcmp(argv[i], "--volume-gain")) opt_volume_gain = 1;
        else if (!strcmp(argv[i], "--mic-test") && i + 1 < argc) opt_mic_test = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--pcm-probe")) opt_pcm_probe = 1;
        else if (!strcmp(argv[i], "--mic-rate") && i + 1 < argc) opt_mic_rate = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--return-code") && i + 1 < argc) opt_return_code = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--mic-ch") && i + 1 < argc) opt_mic_ch = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--mic-mix-ch") && i + 1 < argc) { opt_mic_mix_ch = atoi(argv[++i]); opt_mic_mix_ch_arg = 1; }
        /* Bounded hard-key takeover (off unless explicitly requested). */
        else if (!strcmp(argv[i], "--keys-grab")) opt_keys_grab = 1;
        else if (!strcmp(argv[i], "--keys-grab-seconds") && i + 1 < argc) opt_keys_grab_seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--keys-keymap") && i + 1 < argc) opt_keys_keymap = argv[++i];
        else if (!strcmp(argv[i], "--keys-relay-name") && i + 1 < argc) opt_keys_relay_name = argv[++i];
        else if (!strcmp(argv[i], "--keys-relay-vendor") && i + 1 < argc) opt_keys_relay_vendor = (int)strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--keys-relay-product") && i + 1 < argc) opt_keys_relay_product = (int)strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--keys-relay-assume")) opt_keys_relay_assume = 1;
        else if (!strcmp(argv[i], "--keys-relay-confirm-ms") && i + 1 < argc) opt_keys_relay_confirm_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--keys-release-file") && i + 1 < argc) opt_keys_release_file = argv[++i];
        else if (!strcmp(argv[i], "--keys-suppress") && i + 1 < argc) opt_keys_suppress = argv[++i];
        else if (!strcmp(argv[i], "--keys-relay-selftest")) opt_keys_relay_selftest = 1;
        else if (!strcmp(argv[i], "--keys-grab-mech") && i + 1 < argc)
            opt_keys_grab_mech = !strcmp(argv[++i], "relay") ? 1 : 0;
        else if (!strcmp(argv[i], "--keys-xtest-keyoffset") && i + 1 < argc) opt_keys_xtest_offset = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--keys-xtest-selftest")) opt_keys_xtest_selftest = 1;
    }
}

/*
 * Is CarPlay actually live right now?
 *
 * The dongle only emits a "phase 8 streaming" message on the *transition* into
 * streaming. A host that attaches while the phone is already connected (e.g.
 * after a frontend restart) therefore never sees one, even though the phone's
 * video is flowing normally. Gating the amp selection on that message alone
 * left CarPlay silent in exactly that case, so we also accept the direct
 * evidence: an SPS-fed decoder receiving frames, or real audio packets.
 * Keyframe (IDR) presence distinguishes a healthy stream from the mid-stream
 * attach case where frames arrive but the decoder stays in PREROLLING.
 */
static int carplay_active(void)
{
    int active;
    pthread_mutex_lock(&g_activity_lock);
    active = g_current_session_live && !g_ended && !g_phone_gone &&
             (g_streaming ||
              (video_frames() - g_current_video_mark > 30 &&
               video_nal_count(5) != g_current_idr_mark) ||
              audio_chunks() != g_current_audio_mark);
    pthread_mutex_unlock(&g_activity_lock);
    return active;
}

/*
 * Amplifier input selection (opt-in, --audio-route).
 *
 * The Genesis amp does not follow ALSA: its input is chosen by the MICOM. While
 * CarPlay is streaming we select the front iPod SPDIF input (the one fed by
 * hw:0,1, which our media PCM is mixed into); when the session ends we restore
 * whichever channel was selected before we took it. If the user (or a
 * higher-priority factory function) changes the source, we do not fight it — we
 * only ever send the request once per streaming session.
 */
/*
 * Main-channel re-select after a mixing close. Measured: with the amp on 0x41
 * (acknowledged) and audio chunks flowing, CarPlay output stayed silent after mixing
 * channel 1 opened and closed; without mixing it is audible. The factory
 * re-sends its main-channel select after a voice session, so after an acknowledged
 * [ch,0] (ours or the factory's) we re-send the 0x41 select we already hold, once.
 * Navigation channels (0x00, 0x15, 0x70) are left out: they mix over the music without
 * muting it, and the re-select itself mutes the music for a moment.
 * The re-send waits MIX_REASSERT_DELAY_S: a factory VR end sends [1,0] just before
 * moving the main channel itself (0x00), and that takeover must be seen first. It is
 * sent only while we still hold the route and the MICOM still reports 0x41.
 */
#define MIX_REASSERT_DELAY_S 1.0
static pthread_mutex_t g_mix_close_lock = PTHREAD_MUTEX_INITIALIZER;
static double g_mix_closed_at = -1.0;   /* monotonic time of the last [ch,0], -1 none */

static void mix_note_ack(int on, double now)
{
    pthread_mutex_lock(&g_mix_close_lock);
    g_mix_closed_at = on ? -1.0 : now;   /* a re-open cancels a pending re-select */
    pthread_mutex_unlock(&g_mix_close_lock);
}

static void on_mix_ack(int channel, int on)
{
    int had = mic_mix_factory_owner(), has;
    mic_mix_on_ack(channel, on);
    has = mic_mix_factory_owner();
    if ((had < 0) != (has < 0)) voice_out_want(voice_out_wanted(g_mic_recording || voice_hold()));
    if (mic_mix_close_mutes_main(channel)) mix_note_ack(on, monotonic_seconds());
}

/* 1 once, MIX_REASSERT_DELAY_S after the last close; the pending close is consumed. */
static int mix_reassert_due(double now)
{
    int due = 0;
    pthread_mutex_lock(&g_mix_close_lock);
    if (g_mix_closed_at >= 0.0 && now - g_mix_closed_at >= MIX_REASSERT_DELAY_S) {
        g_mix_closed_at = -1.0;
        due = 1;
    }
    pthread_mutex_unlock(&g_mix_close_lock);
    return due;
}

static void mix_reassert_route(void)
{
    if (audio_route_current() != AUDIO_ROUTE_IPOD_SPDIF) {
        fprintf(stdout, "[mix] mixing closed; main channel 0x%02x is not ours - no re-select\n",
                audio_route_current());
        return;
    }
    fprintf(stdout, "[mix] mixing closed - re-selecting main channel 0x%02x\n", AUDIO_ROUTE_IPOD_SPDIF);
    audio_route_acquire(AUDIO_ROUTE_IPOD_SPDIF, 3000);
}

/* Parse the opt-in file's text. Returns 0 and fills *ch / *gain (left unchanged when
 * absent), or -1 with a reason. Pure: no globals, no I/O. */
static int mic_car_optin_parse(const char *text, int *ch, float *gain, int *voice, const char **why)
{
    int seen_ch = 0, seen_gain = 0, seen_voice = 0;
    const char *p = text;
    while (*p) {
        const char *tok, *end;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
        if (!*p) break;
        if (*p == '#') { while (*p && *p != '\n') p++; continue; }
        tok = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != ',') p++;
        end = p;
        if ((size_t)(end - tok) > 3 && !strncmp(tok, "ch=", 3)) {
            char buf[16], *stop;
            long v;
            size_t n = (size_t)(end - tok) - 3;
            if (seen_ch++) { *why = "ch= given twice"; return -1; }
            if (n >= sizeof(buf)) { *why = "ch= value too long"; return -1; }
            memcpy(buf, tok + 3, n); buf[n] = 0;
            errno = 0;
            v = strtol(buf, &stop, 10);
            if (errno || *stop || v < -1 || v > 9) { *why = "ch= must be -1 or 0..9"; return -1; }
            *ch = (int)v;
        } else if ((size_t)(end - tok) > 5 && !strncmp(tok, "gain=", 5)) {
            char buf[24], *stop;
            double v;
            size_t n = (size_t)(end - tok) - 5;
            if (seen_gain++) { *why = "gain= given twice"; return -1; }
            if (n >= sizeof(buf)) { *why = "gain= value too long"; return -1; }
            memcpy(buf, tok + 5, n); buf[n] = 0;
            errno = 0;
            v = strtod(buf, &stop);
            if (errno || *stop || !(v > 0.0 && v <= 1.0)) { *why = "gain= must be > 0 and <= 1"; return -1; }
            *gain = (float)v;
        } else if (!strncmp(tok, "voice=", 6)) {
            size_t n = (size_t)(end - tok) - 6;
            if (seen_voice++) { *why = "voice= given twice"; return -1; }
            if (n == 3 && !strncmp(tok + 6, "tts", 3)) *voice = 1;
            else if (n == 4 && !strncmp(tok + 6, "main", 4)) *voice = 0;
            else { *why = "voice= must be tts or main"; return -1; }
        } else if (!strncmp(tok, "ch=", 3) || !strncmp(tok, "gain=", 5)) {
            *why = "empty ch=/gain= value"; return -1;
        }
    }
    return 0;
}

/* Apply the opt-in file at start. 1 = car mic on, 0 = file absent or rejected. */
static int mic_car_optin_apply(const char *path)
{
    char text[512];
    size_t n;
    int ch = MIC_MIX_CH_DEFAULT;
    float gain = MIC_CAR_GAIN_DEFAULT;
    int voice = 1;
    const char *why = NULL;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    n = fread(text, 1, sizeof(text) - 1, f);
    if (!feof(f)) why = "file longer than 511 bytes";
    fclose(f);
    text[n] = 0;
    if (!why && memchr(text, 0, n)) why = "NUL byte in file";
    if (why || mic_car_optin_parse(text, &ch, &gain, &voice, &why)) {
        mic_override_rejected = 1;
        fprintf(stdout, "[main] %s rejected (%s); launch arguments decide the microphone\n", path, why);
        return 0;
    }
    if (!opt_mic_mix_ch_arg) opt_mic_mix_ch = ch;
    if (!opt_mic_gain_arg) opt_mic_gain = gain;
    opt_voice_tts = voice;
    opt_mic_source = 0;
    if (!opt_mic_dev) opt_mic_dev = "hw:1,0,3";
    fprintf(stdout, "[main] %s present: car microphone %s, MICOM mixing ch %d, gain %.3f, voice %s\n",
            path, opt_mic_dev, opt_mic_mix_ch, (double)opt_mic_gain,
            opt_voice_tts ? "factory voice output " VOICE_OUT_DEVICE : "main output");
    return 1;
}

static void native_source_tick(void)
{
    int ch, live;
    unsigned long seq;
    audio_route_factory_observation(&ch, &seq);
    pthread_mutex_lock(&g_source_lock);
    if (!g_route_initializing && !audio_route_monitor_alive() && g_source.selected) {
        source_yield(&g_source);
        audio_route_forget();
        g_route_held = 0;
        g_source_hide_requested = 1;
        fprintf(stdout, "[source] route monitor lost; refusing audio takeover\n");
    }
    if (access("/tmp/genesis_carplay_source_factory", F_OK) == 0) {
        unlink("/tmp/genesis_carplay_source_factory");
        source_yield(&g_source);
        audio_route_forget(); /* Factory launch owns routing; never restore over it. */
        g_route_held = 0;
        g_source_hide_requested = 1;
    }
    if (source_observe(&g_source, seq, ch)) {
        audio_route_forget();
        g_route_held = 0;
        g_source_hide_requested = 1;
        fprintf(stdout, "[source] factory takeover channel=0x%02x\n", ch);
    }
    /* Observe user changes BEFORE release, so a disconnect or release cannot restore
     * an old baseline over the source just chosen by the user. */
    if (g_route_suppressed) {
        if (g_source.acquired) audio_route_release();
        source_yield(&g_source);
        g_route_held = 0;
        g_route_suppressed = 0;
    }
    if (g_ended) {
        source_disconnected(&g_source);
        g_ended = 0;
    }
    pthread_mutex_lock(&g_source_session_lock);
    live = g_source_session && (g_streaming || g_pkt_in > g_source_pkt_mark ||
                               audio_chunks() > g_source_audio_mark);
    if (g_source.pause_pending == 1 && live &&
        cpc_session_send_command(g_source_session, CPC_CMD_MUSIC_PAUSE) == 0) {
        /* Keep pause_pending as the resume-on-selection latch; do not resend. */
        g_source.pause_pending = 2;
    }
    pthread_mutex_unlock(&g_source_session_lock);
    if (mix_reassert_due(monotonic_seconds()) && g_route_held && g_source.acquired &&
        !g_source_hide_requested) {
        mix_reassert_route();
        audio_route_factory_observation(&ch, &seq);
        if (source_observe(&g_source, seq, ch)) {
            audio_route_forget();
            g_route_held = 0;
            g_source_hide_requested = 1;
        }
    }
    if (source_needs_acquire(&g_source, live)) {
        if (g_route_held) {
            audio_route_forget();
            g_route_held = 0;
        }
        /* One attempt per explicit selection/session. A failure needs a new
         * user request, not a loop that fights subsequent factory selection. */
        g_source.pending = 0;
        if (audio_route_acquire(AUDIO_ROUTE_IPOD_SPDIF, 3000) == 0) {
            source_acquired(&g_source);
            g_route_held = 1;
            audio_route_factory_observation(&ch, &seq);
            if (source_observe(&g_source, seq, ch)) {
                audio_route_forget();
                g_route_held = 0;
                g_source_hide_requested = 1;
            }
        }
    }
    pthread_mutex_lock(&g_source_session_lock);
    if (g_source.resume_pending && g_source.acquired && live &&
        cpc_session_send_command(g_source_session, CPC_CMD_MUSIC_PLAY) == 0)
        g_source.resume_pending = 0;
    pthread_mutex_unlock(&g_source_session_lock);
    pthread_mutex_unlock(&g_source_lock);
}

static void *route_thread(void *arg)
{
    int failures = 0;
    unsigned long last_seen = 0;
    int idle_polls = 0;
    (void)arg;
    while (!g_stop) {
        if (opt_native_source) {
            native_source_tick();
            msleep_us(150000);
            continue;
        }
        if (g_route_suppressed && !session_available()) g_route_suppressed = 0;
        if (opt_audio_route && !g_route_held && !g_route_suppressed && carplay_active()) {
            if (audio_route_acquire(AUDIO_ROUTE_IPOD_SPDIF, 3000) == 0) {
                g_route_held = 1;
                g_ended = 0;
                failures = 0;
            } else if (++failures < 3) {
                msleep_us(1500000);           /* let the MICOM settle, retry */
            } else {
                fprintf(stdout, "[route] giving up on amp selection after %d tries\n", failures);
                failures = 0;
                msleep_us(10000000);
            }
        } else if (g_route_held && mix_reassert_due(monotonic_seconds()) && carplay_active()) {
            mix_reassert_route();
        } else if (g_route_held) {
            /* Hold the amp for as long as the CarPlay session exists. A static
             * phone screen stops producing video frames, so idle data is not a
             * disconnect; only an explicit end/unplug event, a dead session, or
             * ~60 s of complete silence releases the channel back. */
            unsigned long seen = video_frames() + audio_chunks();
            if (seen != last_seen) { last_seen = seen; idle_polls = 0; } else { idle_polls++; }

            if (g_route_suppressed || g_ended || !session_available() || idle_polls > 200) {
                fprintf(stdout, "[route] session over (%s) - releasing amp channel\n",
                        g_route_suppressed ? "DEV request" : (g_ended ? "phone ended" : (!session_available() ? "session closed" : "no data 60s")));
                audio_route_release();
                g_route_held = 0;
                g_ended = 0;
                idle_polls = 0;
            }
        }
        msleep_us(300000);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    pthread_t wd, st, rt, ut;
    int rc, route_started = 0, route_initialized = 0;
    int wd_started = 0, st_started = 0, ut_started = 0;
    int exit_result = 0;

    /* Xlib is NOT thread-safe unless this is called, and it must happen before any
     * other Xlib call or thread creation. This process drives X from several
     * threads (the session/read thread creates and maps the video window, a 300 ms
     * UI thread, the keys thread, and shutdown), and unsynchronised Xlib access is
     * undefined behaviour whose symptoms - lost requests, a window not where the
     * code believes it is, black screens, hangs - are exactly the intermittent
     * failures chased in this project. */
    if (!XInitThreads()) {
        fprintf(stderr, "[main] XInitThreads failed - refusing unsafe X access\n");
        return 1;
    }
    g_x_default_handler = XSetErrorHandler(on_x_error);

    parse_args(argc, argv);
    if (opt_android_auto && (opt_rw != 1280 || opt_rh != 720)) {
        fprintf(stderr, "[main] Android Auto trial requires 1280x720\n");
        return 1;
    }
    if (opt_mic) {
        static char path[192];
        mic_car_optin_apply(setting_path(path, sizeof(path), MIC_CAR_OVERRIDE));
    }
    /* Boot, launcher and manual starts can race. /proc checks alone cannot
     * atomically reserve USB/X/audio ownership. Hold this fd for our lifetime;
     * FD_CLOEXEC prevents a decoder child retaining it after this app exits.
     * Standalone diagnostics do not own the frontend session.
     */
    if (!opt_pcm_probe && !opt_mic_test && !opt_keys_relay_selftest &&
            !opt_keys_xtest_selftest &&
            instance_lock_acquire("/tmp/genesis_carplay.instance.lock") < 0) {
        fprintf(stdout, "[main] frontend lifetime lock unavailable: %s; refusing startup\n",
                strerror(errno));
        return 1;
    }
    if (opt_native_source) {
        g_ui_hidden = 1;
        /* Camera detection must work even before the first CarPlay window. */
        g_dpy = XOpenDisplay(NULL);
    }

    /* --pcm-probe: enumerate what each candidate device really supports. Uses
     * SND_PCM_NONBLOCK so a device owned by the factory UI can never wedge us. */
    if (opt_pcm_probe) {
        const char *devs[] = {
            "hw:1,0,0", "hw:1,0,1", "hw:1,0,2", "hw:1,0,3", "hw:1,0,4", "hw:1,0,5",
            "hw:0,0", "hw:0,1", "plughw:1,0,2", "plughw:0,0", NULL
        };
        int k;
        setvbuf(stdout, NULL, _IOLBF, 0);
        for (k = 0; devs[k]; k++) {
            int dir;
            for (dir = 0; dir < 2; dir++) {
                snd_pcm_t *p = NULL;
                snd_pcm_hw_params_t *hp;
                unsigned rmin = 0, rmax = 0, cmin = 0, cmax = 0;
                int err = snd_pcm_open(&p, devs[k],
                                       dir ? SND_PCM_STREAM_PLAYBACK : SND_PCM_STREAM_CAPTURE,
                                       SND_PCM_NONBLOCK);
                if (err < 0) {
                    fprintf(stdout, "%-14s %-8s OPEN FAIL: %s\n", devs[k],
                            dir ? "play" : "capture", snd_strerror(err));
                    continue;
                }
                snd_pcm_hw_params_alloca(&hp);
                if (snd_pcm_hw_params_any(p, hp) < 0) {
                    fprintf(stdout, "%-14s %-8s (no hw_params)\n", devs[k], dir ? "play" : "capture");
                } else {
                    snd_pcm_hw_params_get_rate_min(hp, &rmin, 0);
                    snd_pcm_hw_params_get_rate_max(hp, &rmax, 0);
                    snd_pcm_hw_params_get_channels_min(hp, &cmin);
                    snd_pcm_hw_params_get_channels_max(hp, &cmax);
                    fprintf(stdout, "%-14s %-8s rates %u..%u  ch %u..%u\n", devs[k],
                            dir ? "play" : "capture", rmin, rmax, cmin, cmax);
                }
                snd_pcm_close(p);
            }
        }
        return 0;
    }

    /* --mic-test SECS: capture-only microphone check (no CarPlay needed). Opens
     * the device exactly like the real path (SND_PCM_NONBLOCK, so a device the
     * factory UI owns can never wedge us) and reports the signal level. */
    if (opt_mic_test > 0) {
        const char *cand[] = { opt_mic_dev ? opt_mic_dev : "hw:1,0,3", NULL };
        int k;
        setvbuf(stdout, NULL, _IOLBF, 0);
        for (k = 0; cand[k]; k++) {
            unsigned pk;
            if (opt_mic_dev && strcmp(cand[k], opt_mic_dev)) continue;
            if (opt_mic_rate) mic_set_format((unsigned)opt_mic_rate,
                                             (unsigned)(opt_mic_ch ? opt_mic_ch : 1));
            if (mic_start(cand[k], NULL) != 0) { mic_stop(); continue; }
            mic_set_active(1);
            msleep_us((long)opt_mic_test * 1000000L);
            mic_set_active(0);
            pk = mic_peak();
            fprintf(stdout, "[mic-test] %-14s frames=%-7lu peak=%-6u %s\n",
                    cand[k], mic_frames(), pk, pk > 0 ? "(nonzero; speech UNKNOWN)" : "(no nonzero samples)");
            mic_stop();
            msleep_us(200000);
        }
        fprintf(stdout, "[mic-test] scan complete\n");
        return 0;
    }

    /* --keys-relay-selftest: create the virtual relay, report whether the X
     * server opens it, then remove it again. This is the pre-flight for the
     * bounded takeover: it NEVER grabs and never changes CarPlay state, so it
     * proves the hot-plug chain before any input is taken away from the factory. */
    if (opt_keys_relay_selftest) {
        setvbuf(stdout, NULL, _IOLBF, 0);
        return keys_relay_selftest(opt_hardkey_dev, opt_keys_relay_name,
                                   opt_keys_relay_vendor, opt_keys_relay_product,
                                   opt_keys_relay_confirm_ms);
    }

    /* --keys-xtest-selftest: verify the XTEST forward path against the running
     * X server and print the raw-code -> keycode table. This is the pre-flight
     * for the bounded takeover on the path that actually works on this unit: it
     * NEVER grabs, never takes input and only injects one keycode that carries
     * no keysym (so it cannot trigger a factory shortcut). */
    if (opt_keys_xtest_selftest) {
        Display *d = XOpenDisplay(NULL);
        int rc2;
        setvbuf(stdout, NULL, _IOLBF, 0);
        if (!d) {
            fprintf(stdout, "[keys-xtest] cannot open the X display - refusing\n");
            return 1;
        }
        rc2 = keys_xtest_init(d, opt_keys_xtest_offset);
        keys_xtest_print(stdout);
        fprintf(stdout, "[keys-xtest] %s (%s)\n",
                rc2 == 0 ? "PASS" : "FAIL", keys_xtest_summary());
        keys_xtest_shutdown();
        XCloseDisplay(d);
        return rc2 == 0 ? 0 : 1;
    }

    /* Our diagnostics go to stdout (line-buffered); the factory alsa-lib emits
     * very verbose debug on stderr, so run.sh keeps the two streams separate. */
    setvbuf(stdout, NULL, _IOLBF, 0);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    unlink(STOP_FILE);

    fprintf(stdout, "=== Genesis CarPlay frontend ===\n");

    /* Publish one unmapped window before any worker exists. The video callback
     * only returns its XID; mapping belongs to the UI owner after fresh video.
     * This avoids video-lock -> UI-lock inversion and a transient empty map. */
    if (opt_video && !create_overlay_window(NULL)) {
        fprintf(stderr, "[main] cannot prepare video window\n");
        exit_result = 1; g_stop = 1; goto shutdown;
    }
    if (opt_video && video_start(create_overlay_window, NULL) != 0) {
        fprintf(stdout, "[main] video init failed (continuing without video)\n");
        opt_video = 0;
    }
    if (opt_native_source && opt_video) video_pause();
    else if (opt_video) { g_ui_hidden = 1; ui_show(); }

    if (opt_audio) {
        /* The factory rootfs ships only a minimal /etc/asound.conf (no main_cp).
         * Try our private dmix PCM first (from ~/.asoundrc), then the factory routes. */
        static const char *cands[] = {
            "carplay", "main_cp", "default", "plug:default",
            "plughw:0,1", "plughw:0,0", "hw:0,1", "hw:0,0", "plughw:1,0", NULL
        };
        int ok = 0;
        char nav_path[192], echo_path[192];
        opt_nav_audio = access(setting_path(nav_path, sizeof(nav_path), NAV_AUDIO_MARKER), F_OK) == 0;
        if (opt_mic && opt_mic_source != 1 && ec_start(setting_path(echo_path, sizeof(echo_path), ECHO_CANCEL_MARKER), NULL) == 0) {
            audio_written_tap = ec_reference_main;
            voice_written_tap = ec_reference;
            mic_capture_tap = echo_capture;
        }
        audio_nav_enable(opt_nav_audio);
        fprintf(stdout, "[audio] navigation prompt mixing %s\n", opt_nav_audio ? "on" : "off (default)");
        if (strcmp(opt_audio_dev, "auto") != 0) ok = (audio_start(opt_audio_dev, 48000, 2) == 0);
        for (int i = 0; !ok && cands[i]; i++)
            ok = (audio_start(cands[i], 48000, 2) == 0);
        if (!ok) {
            fprintf(stdout, "[main] no usable ALSA playback device (continuing without audio)\n");
            opt_audio = 0;
        }
    }

    if (cpc_usb_init() != CPC_USB_OK) {
        /* Not fatal: the session loop retries init, so a transient failure (or an
         * environment without libusb) keeps running. */
        fprintf(stdout, "[main] libusb init failed - will keep retrying\n");
    }

    wd_started = pthread_create(&wd, NULL, watchdog_thread, NULL) == 0;
    st_started = pthread_create(&st, NULL, status_thread, NULL) == 0;
    ut_started = pthread_create(&ut, NULL, ui_thread, NULL) == 0;
    if (!wd_started || !st_started || !ut_started) {
        fprintf(stderr, "[main] required worker creation failed - shutting down\n");
        exit_result = 1;
        g_stop = 1;
        goto shutdown;
    }

    if (opt_audio_route) {
        audio_route_set_mix_hook(on_mix_ack);
        if (audio_route_init() == 0) {
            route_initialized = 1;
            route_started = pthread_create(&rt, NULL, route_thread, NULL) == 0;
            if (!route_started) {
                fprintf(stderr, "[main] source worker creation failed - shutting down\n");
                exit_result = 1; g_stop = 1; goto shutdown;
            }
        } else {
            fprintf(stdout, "[main] audio route monitor unavailable; disabling --audio-route\n");
            opt_audio_route = 0;
        }
    }

    g_route_initializing = 0;

    if (opt_mic && opt_mic_source != 1) {
        mic_mix_configure(opt_mic_mix_ch);
        mic_mix_start(route_initialized ? audio_route_monitor_alive : NULL);
        if (opt_voice_tts && opt_mic_mix_ch >= 0 && opt_audio) voice_out_start(VOICE_OUT_DEVICE);
    }

    if (opt_cluster_nav < 0) opt_cluster_nav = cluster_nav_optin_present();
    if (opt_cluster_nav > 0 && !opt_test_file) {
        if (opt_cluster_metric < 0) opt_cluster_metric = cluster_nav_units_file_metric();
        cluster_nav_set_metric(opt_cluster_metric);
        fprintf(stdout, "[main] cluster/HUD navigation adapter on (%s), units %s\n", CLUSTER_NAV_OPTIN,
                opt_cluster_metric ? "km" : "miles");
        if (cluster_nav_start()) opt_cluster_nav = 0;
    } else {
        opt_cluster_nav = 0;
    }

    /* ---- self-test: drive the real video path from a local H.264 file ---- */
    if (opt_test_file) {
        FILE *f = fopen(opt_test_file, "rb");
        if (!f) {
            fprintf(stdout, "[test] cannot open %s\n", opt_test_file);
        } else {
            static unsigned char tbuf[16384];
            size_t n;
            fprintf(stdout, "[test] feeding %s through the video path\n", opt_test_file);
            while (!g_stop && (n = fread(tbuf, 1, sizeof(tbuf), f)) > 0) {
                video_push(tbuf, (unsigned)n);
                msleep_us(20000);          /* ~2 MB/s, similar to live video */
                if (video_frames() > 300 && video_playing()) break;
            }
            fclose(f);
            fprintf(stdout, "[test] feed done: frames=%lu play=%d dropped=%lu\n",
                    video_frames(), video_playing(), video_dropped());
            while (!g_stop) sleep(1);          /* hold the window until stopped */
        }
        goto shutdown;
    }

    /* Resolve and log the adapter display physical size once (top of this file).
     * 0..1000 mm are the values the adapter firmware accepts; 0/0 asks the iPhone to
     * derive DPI itself. */
    {
        int mmw = opt_screen_mm_w, mmh = opt_screen_mm_h;
        if (mmw < 0 || mmh < 0) display_mm_load(&mmw, &mmh);
        if (mmw < 0 || mmw > 1000 || mmh < 0 || mmh > 1000) {
            mmw = DISPLAY_MM_DEFAULT_W;
            mmh = DISPLAY_MM_DEFAULT_H;
        }
        boxsettings_build(mmw, mmh);
        fprintf(stdout, "[main] adapter display physical size: %d x %d mm "
                        "(canvas %dx%d; a 16:9 pair for width %d is %.1f mm)\n"
                        "[main] BoxSettings payload: %s\n",
                mmw, mmh, opt_rw, opt_rh, mmw, (double)mmw * 720.0 / 1280.0,
                g_boxsettings_json);
    }

    /* session loop with reconnect */
    while (!g_stop) {
        /* Bounded so that a stop request is honoured promptly: a single 60s retry
         * would keep stop.sh waiting up to a minute when no dongle is present. */
        g_transport_stage = "discovering";
        cpc_usb *usb = NULL;
        while (!g_stop && !usb) usb = cpc_usb_open_with_retry(3.0);
        if (g_stop) break;
        if (!usb) {
            fprintf(stdout, "[main] CPC200 not found - retrying\n");
            sleep(1);
            continue;
        }
        ++g_transport_attempts;
        g_transport_stage = "initializing";
        fprintf(stdout, "[main] CPC200 FOUND IN=0x%02x OUT=0x%02x\n",
                cpc_usb_ep_in(usb), cpc_usb_ep_out(usb));

        cpc_session_config cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.on_event = on_event;
        cfg.width = (uint32_t)opt_rw;
        cfg.height = (uint32_t)opt_rh;
        cfg.fps = 60;
        cfg.android_auto = opt_android_auto;
        cfg.boxsettings_json = g_boxsettings_json;   /* display size, see top of file */

        activity_session_reset(0);
        g_session = cpc_session_create(usb, &cfg);
        if (!g_session) { cpc_usb_close(usb); sleep(2); continue; }
        /* Hand the fresh session to the input and microphone threads. */
        keys_set_session(g_session);
        mic_set_session(g_session);

        fprintf(stdout, "[main] ACCESSORY IF CLAIMED\n");
        rc = cpc_session_init(g_session);
        g_init_result = rc;
        if (rc != 0 || g_stop) {
            fprintf(stdout, "[main] session init failed/stopped (rc=%d)\n", rc);
            keys_set_session(NULL);
            mic_set_session(NULL);
            cpc_session_destroy(g_session);
            g_session = NULL;
            cpc_usb_close(usb);
            if (!g_stop) sleep(2);
            continue;
        }
        fprintf(stdout, "[main] SESSION INITIALIZED\n");
        pthread_mutex_lock(&g_source_session_lock);
        g_source_pkt_mark = g_pkt_in;
        g_source_audio_mark = audio_chunks();
        g_source_session = g_session;
        pthread_mutex_unlock(&g_source_session_lock);

        /* Force a clean decode start. The CPC200 only emits SPS/PPS/IDR at stream
         * start; if we attached while the phone was already streaming, h264parse
         * never gets codec data and the pipeline stalls in PREROLLING. Requesting
         * an IDR (type 0x0C, empty payload) makes the adapter re-send SPS+PPS+IDR. */
        sleep(1);
        cpc_session_request_keyframe(g_session);
        video_reset_stream();   /* feed the decoder starting from the next SPS */
        fprintf(stdout, "[main] keyframe (SPS/PPS/IDR) requested\n");

        if (opt_touch && !touch_active())
            touch_start(opt_touch_dev, opt_panel_w, opt_panel_h,
                        opt_rx, opt_ry, opt_rw, opt_rh, on_touch, g_session);

        /* Tell the adapter to take voice from the car microphone rather than the
         * phone or the (absent) box mic. It only becomes real once the adapter
         * asks for input via INPUT_CONFIG/SIRI_START/PHONECALL_START. */
        if (opt_mic && opt_mic_source == 1) {
            /* Tell the adapter to use the phone's microphone instead of the car's.
             * The car mic sits behind the ML7213 and is only routed by the MICOM
             * during a factory voice session, so this is the dependable path. */
            if (!mic_phone_selected) {
                cpc_session_send_command(g_session, CPC_CMD_USE_PHONE_MIC);
                mic_phone_selected = 1;
                fprintf(stdout, "[main] using the PHONE microphone for voice "
                                "(HU activation remains unproven)\n");
            }
        } else if (opt_mic) {
            /* The factory's voice capture path. Arm only: ALSA opens on a voice
             * transition, closes on idle, and never sweeps other codecs. */
            mic_set_format(16000, 2);
            mic_set_gain(opt_mic_gain);
            mic_start(opt_mic_dev ? opt_mic_dev : "hw:1,0,3", g_session);
            cpc_session_send_command(g_session, CPC_CMD_USE_CAR_MIC);
            fprintf(stdout, "[main] HU mic armed; factory activation dependency UNKNOWN\n");
        }

        /* Factory hard keys + rotary dial -> CarPlay. Read-only by default, so
         * the factory UI keeps every event it already handled. --keys-grab adds
         * the bounded, self-releasing, relay-backed takeover. */
        if (opt_keys && !keys_active()) {
            keys_config kc;
            memset(&kc, 0, sizeof(kc));
            kc.hardkey_dev = opt_hardkey_dev;
            kc.dial_dev = opt_dial_dev;
            kc.session = g_session;
            kc.forward_volume = opt_volume_forward;
            kc.apply_gain = opt_volume_gain;
            kc.call_active = carplay_call_active;
            kc.streaming = carplay_active;
            kc.return_code = opt_return_code;
            kc.ui_hidden = ui_is_hidden;
            kc.show_ui = request_owner_show;
            kc.yield_home = ui_yield_home;
            kc.grab = opt_keys_grab;
            kc.grab_test_secs = opt_keys_grab_seconds;
            kc.grab_mech = opt_keys_grab_mech;
            kc.xtest_key_offset = opt_keys_xtest_offset;
            kc.keymap_path = opt_keys_keymap;
            kc.relay_name = opt_keys_relay_name;
            kc.relay_vendor = opt_keys_relay_vendor;
            kc.relay_product = opt_keys_relay_product;
            kc.relay_confirm_ms = opt_keys_relay_confirm_ms;
            kc.relay_assume = opt_keys_relay_assume;
            kc.release_file = opt_keys_release_file;
            kc.suppress_codes = opt_keys_suppress;
            /* Install the XTEST forward path BEFORE keys_start so the grab is
             * refused unless it verified itself against this X server. */
            if (opt_keys_grab && opt_keys_grab_mech == 0) {
                if (!g_dpy) g_dpy = XOpenDisplay(NULL);
                if (keys_xtest_init(g_dpy, opt_keys_xtest_offset) != 0)
                    fprintf(stdout, "[main] XTEST forward path NOT verified - "
                                    "the grab will be refused\n");
                else
                    fprintf(stdout, "[main] XTEST forward path verified: %s\n",
                            keys_xtest_summary());
            }
            keys_start(&kc);
        }

        activity_session_reset(1);
        g_ended = 0; g_phone_gone = 0;
        g_transport_stage = "reading";
        rc = cpc_session_run(g_session, 0.0);
        g_transport_stage = "backoff";
        if (carplay_active()) g_session_fails = 0;   /* it worked; reset backoff */
        fprintf(stdout, "[main] session ended (rc=%d)\n", rc);
        /* The adapter was unplugged or the USB link failed. Neither always sends PHASE 0 or
         * UNPLUGGED first, and the last turn arrow must not outlive the session. */
        if (opt_cluster_nav > 0) cluster_nav_session_end();

        activity_session_reset(0);

        /* The touch reader's callback user is the session pointer passed to
         * touch_start(). It is not refreshed by the next session, unlike the
         * keys/mic readers. Stop and join it before destroying this session;
         * the next loop starts a fresh reader with the fresh session pointer.
         * Without this, a midstream reconnect counts taps but sends them
         * through a freed session object. Observed after a
         * stop/start while disconnected. */
        if (touch_active()) touch_stop();
        /* The session object is about to be freed: make sure no other thread
         * (keys/mic) can still reach it. */
        keys_set_session(NULL);
        mic_set_session(NULL);
        pthread_mutex_lock(&g_source_lock);
        pthread_mutex_lock(&g_source_session_lock);
        g_source_session = NULL;
        pthread_mutex_unlock(&g_source_session_lock);
        if (opt_native_source) {
            int ch;
            unsigned long seq;
            audio_route_factory_observation(&ch, &seq);
            if (source_observe(&g_source, seq, ch)) audio_route_forget();
            g_route_held = g_source.acquired;
            source_disconnected(&g_source);
        }
        pthread_mutex_unlock(&g_source_lock);
        if (g_mic_recording && opt_mic_source != 1) mic_set_active(0);
        g_voice_out_on = 0;
        voice_out_want(0);
        mic_mix_want(0);
        g_mic_recording = 0;
        g_siri_on = g_call_on = 0;
        echo_call(0);                       /* session dropped mid-call */
        g_mic_input_supported = 1;
        mic_phone_selected = 0;
        cpc_session_destroy(g_session);
        g_session = NULL;
        cpc_usb_close(usb);
        g_streaming = 0; g_plugged = 0;

        if (g_stop) break;

        if (g_midstream) {
            /* Stay off the bus long enough for the dongle to reset its accessory
             * gadget (ON ~7 s / OFF ~4 s) so the phone drops and re-attaches,
             * giving us a fresh stream that starts with SPS/PPS/IDR. */
            g_midstream = 0;
            fprintf(stdout, "[main] holding off the bus 12s to force a fresh CarPlay stream\n");
            sleep(12);
        } else {
            /* Escalating backoff. The dongle resets its accessory gadget after a
             * host detach (ON ~7 s / OFF ~4 s); retrying every 2 s just races it
             * and produced a long rc=5 reconnect loop after rapid restarts. */
            g_session_fails++;
            {
                int wait_s = 2 * (g_session_fails < 6 ? g_session_fails : 5);
                fprintf(stdout, "[main] reconnecting in %ds (attempt %d)...\n",
                        wait_s, g_session_fails);
                sleep(wait_s);
            }
        }
    }

shutdown:
    /* ---- clean shutdown ---- */
    fprintf(stdout, "[main] shutting down\n");
    g_stop = 1;
    if (route_started) pthread_join(rt, NULL);
    if (ut_started) pthread_join(ut, NULL);
    if (st_started) pthread_join(st, NULL);
    if (wd_started) pthread_join(wd, NULL);
    if (keys_active()) keys_stop();
    if (opt_mic) {
        /* Release the adapter's microphone before we disappear, otherwise the
         * phone keeps waiting on a stream that will never come. */
        if (g_mic_recording && g_session)
            cpc_session_send_command(g_session, CPC_CMD_STOP_RECORD_MIC);
        mic_set_active(0);
        mic_stop();
        voice_out_stop();
        ec_stop();
        mic_mix_stop();
    }
    if (opt_audio_route) {
        if (opt_native_source) {
            int ch;
            unsigned long seq;
            pthread_mutex_lock(&g_source_lock);
            audio_route_factory_observation(&ch, &seq);
            if (source_observe(&g_source, seq, ch)) {
                audio_route_forget();
                g_route_held = 0;
            }
            pthread_mutex_unlock(&g_source_lock);
        }
        if (g_route_held) { audio_route_release(); g_route_held = 0; }
    }
    if (opt_cluster_nav > 0) cluster_nav_stop();   /* clears the displays first */
    if (route_initialized) audio_route_shutdown();
    if (touch_active()) touch_stop();
    if (opt_audio) audio_stop();
    if (opt_video) video_stop();

    if (g_dpy && g_win) { XDestroyWindow(g_dpy, g_win); XFlush(g_dpy); }
    if (g_dpy) XCloseDisplay(g_dpy);
    cpc_usb_exit();

    fprintf(stdout, "[main] exit. video=%lu frames/%lu B audio=%lu chunks/%lu B touch=%lu events "
                    "keys=%lu events/%lu commands/%lu consumed/%lu reinjected mic=%lu frames/%lu uplink volume=%d\n",
            video_frames(), video_bytes(), audio_chunks(), audio_bytes(), touch_events(),
            keys_events(), keys_actions(), keys_consumed(), keys_reinjected(),
            mic_frames(), mic_sent(), keys_volume());
    return exit_result;
}
