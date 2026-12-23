/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Exercise the production native_source_tick with fake hardware/session I/O.
 * Link-time section GC discards the real device startup and UI code. */
#define main unused_frontend_main
#define access test_access
#define unlink test_unlink
#include "main.c"
#undef main
#undef access
#undef unlink
#include <assert.h>

static int factory_trigger, observed_channel = -1, acquisitions, releases, forgotten;
static unsigned long observation_seq, chunks;
static int pauses, plays, acquire_failure, takeover_in_acquire;
static int monitor_alive = 1;
static cpc_session *expected_session;

int test_access(const char *path, int mode)
{
    (void)mode;
    return factory_trigger && !strcmp(path, "/tmp/genesis_carplay_source_factory") ? 0 : -1;
}
int test_unlink(const char *path) { (void)path; factory_trigger = 0; return 0; }
unsigned long audio_chunks(void) { return chunks; }
void audio_route_factory_observation(int *channel, unsigned long *seq)
{ *channel = observed_channel; *seq = observation_seq; }
int audio_route_acquire(int channel, int timeout)
{
    (void)timeout;
    assert(channel == 0x41);
    ++acquisitions;
    if (takeover_in_acquire) { ++observation_seq; observed_channel = 0xd5; }
    return acquire_failure ? -1 : 0;
}
int audio_route_release(void) { ++releases; return 0; }
void audio_route_forget(void) { ++forgotten; }
int audio_route_current(void) { return observed_channel; }
int audio_route_monitor_alive(void) { return monitor_alive; }
int cpc_session_send_command(cpc_session *session, uint32_t command)
{
    assert(session && session == expected_session);
    if (command == CPC_CMD_MUSIC_PAUSE) ++pauses;
    else if (command == CPC_CMD_MUSIC_PLAY) ++plays;
    else assert(0);
    return 0;
}
static void reset(void)
{
    memset(&g_source, 0, sizeof(g_source));
    expected_session = g_source_session = (cpc_session *)1;
    observation_seq = g_source_pkt_mark = g_source_audio_mark = chunks = 0;
    g_pkt_in = 1; /* Direct traffic proves life; no PHASE/PLUGGED needed. */
    g_streaming = g_ended = g_route_held = g_route_suppressed = g_source_hide_requested = 0;
    factory_trigger = acquisitions = releases = forgotten = pauses = plays = 0;
    acquire_failure = takeover_in_acquire = 0;
    monitor_alive = 1; g_route_initializing = 0;
    observed_channel = -1;
}
static void *send_stress(void *unused)
{
    int i; (void)unused;
    for (i=0; i<10000; ++i) session_command(CPC_CMD_MUSIC_PAUSE);
    return NULL;
}
int main(void)
{
    reset();
    native_source_tick(); assert(acquisitions == 0); /* Traffic alone never selects. */
    source_select(&g_source, observation_seq);
    native_source_tick(); native_source_tick();
    assert(acquisitions == 1 && g_source.acquired && plays == 0);
    /* HOME does not touch source intent. */
    g_ui_hidden = 1; native_source_tick(); assert(g_source.selected);
    ++observation_seq; observed_channel = 0xd5;
    native_source_tick(); native_source_tick();
    assert(!g_source.selected && pauses == 1 && releases == 0 && acquisitions == 1);
    assert(g_source_hide_requested);
    /* Even immediate disconnect may not restore over a new factory choice. */
    g_ended = 1; native_source_tick(); assert(releases == 0);
    source_select(&g_source, observation_seq);
    source_select(&g_source, observation_seq); /* Duplicate request preserves resume latch. */
    native_source_tick(); native_source_tick();
    assert(acquisitions == 2 && plays == 1);
    factory_trigger = 1; native_source_tick(); native_source_tick();
    assert(pauses == 2 && releases == 0 && !g_route_held);
    /* Same-channel iPod takeover is supplied by Media UI, not guessed from amp. */
    reset(); source_select(&g_source, 0); native_source_tick();
    factory_trigger = 1; native_source_tick(); assert(pauses == 1 && releases == 0);
    reset(); source_select(&g_source, 0); acquire_failure = 1;
    native_source_tick(); native_source_tick(); assert(acquisitions == 1);
    reset(); source_select(&g_source, 0); takeover_in_acquire = 1;
    native_source_tick(); assert(!g_source.selected && !g_route_held && releases == 0);
    reset(); source_select(&g_source, 0);
    ++observation_seq; observed_channel = 0x12; /* User changes mind before acquire. */
    native_source_tick(); assert(acquisitions == 0);
    reset(); source_select(&g_source, 0); native_source_tick();
    ++observation_seq; observed_channel = 0xd5;
    source_select(&g_source, observation_seq); /* User explicitly returns before next poll. */
    native_source_tick(); assert(acquisitions == 2 && g_source.acquired && forgotten == 1);
    reset(); source_select(&g_source, 0); native_source_tick();
    g_route_suppressed = 1; native_source_tick();
    assert(releases == 1 && !g_source.selected && pauses == 1);
    reset(); source_select(&g_source, 0); native_source_tick();
    g_ended = 1; g_source_pkt_mark = g_pkt_in;
    native_source_tick(); assert(releases == 0 && acquisitions == 1 && g_source.selected);
    ++g_pkt_in; native_source_tick(); assert(acquisitions == 1); /* Lease survives reconnect. */
    g_source_session = NULL; expected_session = NULL;
    source_disconnected(&g_source); factory_trigger = 1;
    native_source_tick(); /* No command can use the retired session. */
    expected_session = g_source_session = (cpc_session *)2;
    native_source_tick(); assert(pauses == 1);
    reset(); source_select(&g_source, 0); native_source_tick();
    monitor_alive = 0; native_source_tick();
    assert(!g_source.selected && acquisitions == 1 && releases == 0 && pauses == 1);
    reset();
    { pthread_t worker; int i;
      assert(pthread_create(&worker, NULL, send_stress, NULL)==0);
      for (i=0; i<10000; ++i) {
          pthread_mutex_lock(&g_source_session_lock);
          expected_session = g_source_session = i % 2 ? (cpc_session *)1 : NULL;
          pthread_mutex_unlock(&g_source_session_lock);
      }
      pthread_join(worker, NULL);
      pthread_mutex_lock(&g_source_session_lock);
      expected_session = g_source_session = NULL;
      pthread_mutex_unlock(&g_source_session_lock);
      session_command(CPC_CMD_MUSIC_PAUSE);
    }
    puts("native source integration: PASS (mock amp/dongle; real route tick)");
    return 0;
}
