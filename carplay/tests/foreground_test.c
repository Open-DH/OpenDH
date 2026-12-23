/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Who owns the panel: the real UI code of main.c on an in-memory X server (fake_x.c), with
 * a simulated decoder, session and factory windows. Nothing here involves the head unit's
 * GPU overlay: that needs the car. */
#define main unused_frontend_main
#define sleep test_sleep
#define time test_wall_time
#include "main.c"
#undef main
#undef sleep
#undef time
#include <assert.h>
#include "fake_x.h"
static time_t wall_time = 1700000000;
time_t test_wall_time(time_t *out) { if (out) *out = wall_time; return wall_time; }
static unsigned long frames = 100, idrs = 4, chunks = 10;
static int video_ready = 1;
static double frame_age = .1;
static int paused, pause_calls, resume_calls, commands, stops, status_ticks;
unsigned int test_sleep(unsigned int seconds)
{ (void)seconds; if (++status_ticks == 4) g_stop = 1; return 0; }
void video_bound_log(void) {}
void video_pause(void) { paused = 1; ++pause_calls; }
void video_resume(void) { paused = 0; ++resume_calls; }
int video_paused(void) { return paused; }
static int boundary_wait;              /* resumed, no keyframe yet: no decoder process */
int video_alive(void) { return !paused && !boundary_wait; }
int video_boundary_wait(void) { return !paused && boundary_wait; }
void mic_mix_want(int on) { (void)on; }
void voice_out_want(int on) { (void)on; }
int mic_mix_factory_owner(void) { return -1; }
void audio_push_nav(const unsigned char *p, unsigned n, unsigned t) { (void)p; (void)n; (void)t; }
void audio_duck(float v, float t) { (void)v; (void)t; }
int voice_out_push(const void *b, unsigned n) { (void)b; (void)n; return 0; }
int mic_clock_ensure(void) { return 1; }
void mic_set_active(int on) { (void)on; }
static int pushed;
void video_push(const unsigned char *h, unsigned n) { (void)h; (void)n; pushed++; }
int video_playing(void) { return video_ready && !paused; }
double video_last_frame_age(void) { return frame_age; }
unsigned long video_frames(void) { return frames; }
unsigned long video_nal_count(int type) { return type == 5 ? idrs : 0; }
unsigned long video_bytes(void) { return 0; }
unsigned long video_dropped(void) { return 0; }
unsigned long video_dropped_paused(void) { return 0; }
unsigned long video_skipped(void) { return 0; }
unsigned long audio_chunks(void) { return chunks; }
unsigned long audio_bytes(void) { return 0; }
unsigned long audio_underruns(void) { return 0; }
unsigned long audio_converted(void) { return 0; }
void audio_push_format(const unsigned char *p, unsigned n, unsigned t, float v)
{ (void)p; (void)n; (void)t; (void)v; assert(0); }
unsigned long touch_events(void) { return 0; }
unsigned long keys_events(void) { return 0; }
unsigned long keys_actions(void) { return 0; }
int keys_volume(void) { return 0; }
/* Bounded-takeover diagnostics referenced by the production status line. */
int keys_grab_active(void) { return 0; }
unsigned long keys_consumed(void) { return 0; }
unsigned long keys_reinjected(void) { return 0; }
unsigned long mic_frames(void) { return 0; }
unsigned mic_peak(void) { return 0; }
int mic_is_active(void) { return 0; }
int cpc_session_request_keyframe(cpc_session *s) { (void)s; ++commands; return 0; }
int cpc_session_send_command(cpc_session *s, uint32_t c) { (void)s; (void)c; ++commands; return 0; }
void cpc_session_stop(cpc_session *s) { (void)s; ++stops; }
void audio_route_factory_observation(int *c, unsigned long *seq) { *c = 0x41; *seq = 0; }
static Window make_window(const char *name, int w, int h) { return fake_x_window(name, w, h, 1); }

/* CarPlay in front, playing, with a session. */
static void in_front(void)
{
    opt_native_source = 0; g_camera = 0;
    g_source_session = (cpc_session *)1; g_streaming = g_plugged = 1; g_ended = g_phone_gone = 0;
    frame_age = .1; video_ready = 1; boundary_wait = 0; g_await_reconnect = 0;
    if (!g_ui_hidden && !g_want_visible) return;
    ui_show(); ++frames; ui_probe(); ui_tick(); ui_probe();
    assert(!g_ui_hidden && g_win_mapped && !g_want_visible);
}

static int fatal_x_errors;
static int note_fatal(Display *d, XErrorEvent *e) { (void)d; (void)e; ++fatal_x_errors; return 0; }
static int is_fatal(int code, int request, Window w)
{
    XErrorEvent e;
    memset(&e, 0, sizeof(e));
    e.resourceid = w; e.error_code = (unsigned char)code; e.request_code = (unsigned char)request;
    fatal_x_errors = 0; on_x_error(g_dpy, &e);
    return fatal_x_errors;
}

/* A factory window may close between any two requests of one check. */
static void closing_window_cases(void)
{
    unsigned long before = g_x_gone;
    Window camera = make_window("AppCamera", 1280, 720);
    int answers;
    in_front();
    for (answers = 0; answers < 2; answers++) {
        /* 0: gone before its attributes are read. 1: gone before its name is read. */
        fake_x_close_after(make_window("AppPopup", 300, 200), answers);
        XMapRaised(g_dpy, camera);
        assert(ui_camera_active());
        XUnmapWindow(g_dpy, camera);
        fake_x_close_after(make_window("AppPopup", 300, 200), answers);
        assert(!ui_camera_active());
    }
    assert(g_x_gone == before + 4);
    fake_x_close_after(make_window("AppPopup", 1280, 720), 0);
    XMapRaised(g_dpy, g_win);
    assert(ui_topmost_at(640, 360) == g_win && g_x_gone == before + 5);
    XDestroyWindow(g_dpy, camera);

    /* Everything else still ends the program: our own window, a request that changes
     * something, another kind of error. */
    { XErrorHandler keep = g_x_default_handler;
      Window other = g_win + 1000;
      g_x_default_handler = note_fatal;
      assert(!is_fatal(3, 3, other) && !is_fatal(9, 14, other) && !is_fatal(3, 20, other));
      assert(is_fatal(3, 3, g_win) && is_fatal(3, 8, other) && is_fatal(8, 3, other) && is_fatal(11, 53, other));
      g_x_default_handler = keep; }
    puts("PASS a window that closes during a check is skipped; other X errors stay fatal");
}

static void session_end_cases(void)
{
    cpc_event_t ev;
    static const unsigned char nal[8] = {0, 0, 0, 1, 0x65};
    memset(&ev, 0, sizeof(ev));

    /* The phone leaves, the adapter stays attached. The route thread consumes g_ended
     * within 300 ms; the panel must still go back to the factory screen after 5 s. */
    in_front();
    ev.type = CPC_EV_UNPLUGGED; on_event(NULL, &ev);
    g_ended = 0;
    frame_age = 4; ui_probe(); ui_tick(); assert(!g_ui_hidden);
    frame_age = 6; ui_probe(); ui_tick(); assert(g_ui_hidden && paused && g_await_reconnect);
    assert(!carplay_active());
    /* It stays there while nothing arrives, and returns by itself with fresh video. */
    ui_probe(); ui_tick(); assert(g_ui_hidden);
    ev.type = CPC_EV_VIDEO; ev.data = nal; ev.data_len = sizeof(nal); on_event(NULL, &ev);
    ui_probe(); ui_tick(); assert(!paused && g_ui_hidden);      /* resumed, no new frame yet */
    ++frames; frame_age = .1; ui_probe(); ui_tick(); ui_probe();
    assert(!g_ui_hidden && g_win_mapped && pushed == 1);
    puts("PASS phone leaves with the adapter attached: factory screen after 5 s, returns with video");

    /* The adapter itself is pulled: no session object at all. */
    in_front();
    g_source_session = NULL; g_streaming = g_plugged = 0; frame_age = 6;
    ui_probe(); ui_tick(); assert(g_ui_hidden && paused && g_await_reconnect);
    puts("PASS adapter removed: factory screen, return armed");

    /* A phone that is slow to send its first keyframe is not a dead decoder... */
    in_front();
    boundary_wait = 1; ui_probe(); ui_tick(); msleep_us(500000); ui_tick(); assert(!g_ui_hidden);
    boundary_wait = 0; ui_tick(); assert(!g_ui_hidden);
    /* ...but the wait is bounded at 3 s... */
    boundary_wait = 1; ui_tick(); msleep_us(3200000); ui_tick(); assert(g_ui_hidden);
    /* ...and a decoder that started and died goes back to the factory at once. */
    boundary_wait = 0; g_want_visible = 0; in_front();
    paused = 1; ui_probe(); ui_tick(); assert(g_ui_hidden);
    paused = 0;
    puts("PASS late first keyframe tolerated for 3 s; a dead decoder hides at once");

    /* HOME parks the window, keeps the session, and the camera does not undo it. */
    in_front(); stops = 0;
    ui_yield_home(); assert(g_ui_hide_request == UI_HIDE_HOME);
    ui_hide("physical HOME button"); g_ui_hide_request = 0; ui_probe();
    assert(g_ui_hidden && !g_win_mapped && paused && stops == 0);
    { Window camera = make_window("AppCamera", 1280, 720);
      ui_camera_watch(); ui_probe(); ui_tick(); assert(g_camera && g_ui_hidden);
      XUnmapWindow(g_dpy, camera); ui_camera_watch();
      assert(!g_camera && !g_want_visible);
      /* With CarPlay in front the camera hides it and brings it back. */
      in_front(); XMapRaised(g_dpy, camera);
      ui_camera_watch(); ui_probe(); ui_tick(); assert(g_ui_hidden && paused);
      XUnmapWindow(g_dpy, camera); ui_camera_watch(); assert(g_want_visible);
      ++frames; ui_probe(); ui_tick(); assert(!g_ui_hidden);
      XDestroyWindow(g_dpy, camera); }
    puts("PASS HOME and camera precedence");
}

int main(void)
{
    Window climate, osd;
    assert(XInitThreads());
    g_dpy = XOpenDisplay(NULL); assert(g_dpy);
    g_x_default_handler = XSetErrorHandler(on_x_error);
    opt_native_source = 1; g_source.selected = g_route_held = 1;
    g_win = make_window("GenesisCarPlay", 1280, 720);
    osd = make_window("VolumeOSD", 1280, 80);
    ui_probe(); assert(!g_ui_hidden && !paused);
    XUnmapWindow(g_dpy, osd);
    climate = make_window("AppInfo", 1280, 720);
    /* Before yielding, status must never reclaim an otherwise visible overlay. */
    status_thread(NULL); g_stop = 0;
    assert(ui_topmost_at(640, 360) == climate);
    ui_probe(); assert(g_ui_hidden && paused && pause_calls == 1);
    assert(!g_want_visible && !g_await_reconnect && g_source.selected && g_route_held);
    status_ticks = 0; status_thread(NULL); g_stop = 0;
    assert(ui_topmost_at(640, 360) == climate && stops == 0 && commands == 0);
    XUnmapWindow(g_dpy, climate); XSync(g_dpy, False);
    ui_probe(); ui_tick(); assert(g_ui_hidden && !g_want_visible);
    owner_show(); assert(g_want_visible && !paused && g_source.selected);
    wall_time += 1000000000;
    ui_tick(); assert(g_want_visible); /* Old frames may not remap. */
    ++frames; ui_tick(); XSync(g_dpy, False); assert(!g_ui_hidden && !g_want_visible);
    assert(ui_topmost_at(640, 360) == g_win);
    /* Static video and absent transition messages do not mean disconnect. */
    g_source_session = (cpc_session *)1; frame_age = 10;
    g_streaming = g_plugged = g_ended = 0; ui_probe(); ui_tick();
    assert(!g_ui_hidden && !g_want_visible);
    frame_age = .1; g_source_session = NULL;
    /* Factory takeover suppresses a previously armed automatic reconnect. */
    g_await_reconnect = 1; XMapRaised(g_dpy, climate); XSync(g_dpy, False);
    ui_probe(); assert(g_ui_hidden && !g_await_reconnect);
    /* Camera never restores over an explicit factory display yield. */
    XUnmapWindow(g_dpy, climate);
    { Window camera = make_window("AppCamera", 1280, 720);
      ui_camera_watch(); assert(g_camera && paused);
      XUnmapWindow(g_dpy, camera); XSync(g_dpy, False);
      ui_camera_watch(); assert(!g_camera && !g_want_visible);
    }
    /* Lifetime traffic cannot bless a new session/backoff or status. */
    activity_session_reset(1); g_ended = 0;
    assert(!carplay_active()); ++chunks; assert(carplay_active());
    activity_session_reset(0); assert(!carplay_active());
    activity_session_reset(1); assert(!carplay_active());
    frames += 31; assert(!carplay_active()); ++idrs; assert(carplay_active());
    g_ended = 1; assert(!carplay_active());
    /* Monotonic deadlines are independent of wall clock and remain bounded. */
    g_ended = 0; frames = 0; paused = 1; video_ready = 0;
    owner_show(); g_owner_wait_until = monotonic_seconds() - 1;
    g_want_since = monotonic_seconds() - SHOW_TIMEOUT - 1;
    ui_tick(); assert(!g_want_visible && paused);
    video_ready = 1; paused = 0; frames = 100;
    session_end_cases();
    closing_window_cases();
    XCloseDisplay(g_dpy);
    puts("PASS foreground, status, readiness and deadline rules");
    return 0;
}
