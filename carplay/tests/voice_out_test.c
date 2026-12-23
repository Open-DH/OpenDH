/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* voice_out.c on a fake ALSA: device and format, open only while wanted, voice packets
 * reach the PCM, close on want(0) with the queued audio played, fallback when the device
 * is busy, xrun recovery, a stuck device never hangs callers or stop(). */
#define _POSIX_C_SOURCE 200809L
#include "voice_out.c"
#include <assert.h>
#include <stdlib.h>

static pthread_mutex_t fl = PTHREAD_MUTEX_INITIALIZER;
static int f_open_rc, f_opens, f_closes, f_prepares, f_eagain, f_epipe_once, f_params_ok;
static unsigned long f_frames;
static char f_dev[64];

int snd_pcm_open(snd_pcm_t **p, const char *name, snd_pcm_stream_t st, int mode)
{
    pthread_mutex_lock(&fl);
    snprintf(f_dev, sizeof(f_dev), "%s", name);
    assert(st == SND_PCM_STREAM_PLAYBACK && mode == SND_PCM_NONBLOCK);
    f_opens++;
    pthread_mutex_unlock(&fl);
    if (f_open_rc) return f_open_rc;
    *p = (snd_pcm_t *)1;
    return 0;
}
int snd_pcm_set_params(snd_pcm_t *p, snd_pcm_format_t f, snd_pcm_access_t a, unsigned ch,
                       unsigned rate, int resample, unsigned latency)
{
    (void)p;
    f_params_ok = f == SND_PCM_FORMAT_S16_LE && a == SND_PCM_ACCESS_RW_INTERLEAVED && ch == 1 &&
                  rate == 16000 && resample == 1 && latency == 120000;
    return 0;
}
snd_pcm_sframes_t snd_pcm_writei(snd_pcm_t *p, const void *b, snd_pcm_uframes_t n)
{
    (void)p; (void)b;
    pthread_mutex_lock(&fl);
    if (f_eagain) { pthread_mutex_unlock(&fl); return -EAGAIN; }
    if (f_epipe_once) { f_epipe_once = 0; pthread_mutex_unlock(&fl); return -EPIPE; }
    f_frames += n;
    pthread_mutex_unlock(&fl);
    return (snd_pcm_sframes_t)n;
}
int snd_pcm_prepare(snd_pcm_t *p) { (void)p; pthread_mutex_lock(&fl); f_prepares++; pthread_mutex_unlock(&fl); return 0; }
int snd_pcm_drop(snd_pcm_t *p) { (void)p; return 0; }
int snd_pcm_close(snd_pcm_t *p) { (void)p; pthread_mutex_lock(&fl); f_closes++; pthread_mutex_unlock(&fl); return 0; }
int snd_pcm_delay(snd_pcm_t *p, snd_pcm_sframes_t *d) { (void)p; *d = 0; return 0; }
const char *snd_strerror(int e) { (void)e; return "fake"; }

static int get(int *v) { int x; pthread_mutex_lock(&fl); x = *v; pthread_mutex_unlock(&fl); return x; }
static unsigned long frames_now(void) { unsigned long x; pthread_mutex_lock(&fl); x = f_frames; pthread_mutex_unlock(&fl); return x; }
static int await_open(int want_open)
{
    int i;
    for (i = 0; i < 500; i++) { if (voice_out_is_open() == want_open) return 1; sleep_ms(2); }
    return 0;
}
static int await_closes(int n)
{
    int i;
    for (i = 0; i < 500; i++) { if (get(&f_closes) >= n) return 1; sleep_ms(2); }
    return 0;
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
#define CHECK(c, what) do { if (!(c)) { printf("FAIL %s\n", what); exit(1); } printf("PASS %s\n", what); } while (0)

int main(void)
{
    static int16_t pkt[480];
    int i;
    double t;

    CHECK(voice_out_push(pkt, sizeof(pkt)) == -1, "push before start -> main output");
    CHECK(voice_out_start(NULL) == 0, "start");
    CHECK(get(&f_opens) == 0, "start opens nothing");
    CHECK(voice_out_push(pkt, sizeof(pkt)) == -1, "push before want -> main output");

    voice_out_want(1);
    CHECK(await_open(1), "want(1) opens the voice output");
    CHECK(!strcmp(f_dev, "plughw:0,0") && f_params_ok, "device plughw:0,0, S16LE 16 kHz mono, 120 ms");
    for (i = 0; i < 5; i++) CHECK(voice_out_push(pkt, sizeof(pkt)) == 0, "voice packet queued");
    for (i = 0; i < 500 && frames_now() < 5 * 480; i++) sleep_ms(2);
    CHECK(frames_now() == 5 * 480, "all queued frames written to the PCM");
    CHECK(voice_out_push(pkt, 4097) == -1 && voice_out_push(pkt, 3) == -1, "oversized/odd packet refused");

    voice_out_want(0);
    CHECK(voice_out_push(pkt, sizeof(pkt)) == -1, "push after want(0) -> main output immediately");
    CHECK(await_closes(1) && !voice_out_is_open(), "want(0) closes the device (factory TTS can use it)");

    voice_out_want(1);
    CHECK(await_open(1), "re-open on the next voice session");
    pthread_mutex_lock(&fl); f_epipe_once = 1; pthread_mutex_unlock(&fl);
    CHECK(voice_out_push(pkt, sizeof(pkt)) == 0, "packet after an underrun");
    for (i = 0; i < 500 && voice_out_xruns() < 1; i++) sleep_ms(2);
    CHECK(voice_out_xruns() == 1 && get(&f_prepares) == 1, "underrun -> one prepare, playback continues");
    voice_out_want(0);
    CHECK(await_closes(2), "closed again");

    f_open_rc = -EBUSY;
    voice_out_want(1);
    sleep_ms(50);
    CHECK(!voice_out_is_open() && voice_out_push(pkt, sizeof(pkt)) == -1, "device busy -> voice stays on the main output");
    i = get(&f_opens); sleep_ms(80);
    CHECK(get(&f_opens) == i, "busy device: no open retry loop in the same session");
    voice_out_want(0);
    f_open_rc = 0;
    voice_out_want(1);
    CHECK(await_open(1), "next session retries the open");

    pthread_mutex_lock(&fl); f_eagain = 1; pthread_mutex_unlock(&fl);
    t = now();
    for (i = 0; i < 40; i++) voice_out_push(pkt, sizeof(pkt));
    CHECK(now() - t < 0.05, "stuck device: push never blocks");
    sleep_ms(50);
    CHECK(voice_out_dropped() > 0, "stuck device: oldest packets dropped, queue bounded");
    t = now();
    voice_out_stop();
    CHECK(now() - t < 1.0, "stop() returns while the device is stuck");
    CHECK(voice_out_push(pkt, sizeof(pkt)) == -1, "after stop -> main output");
    puts("PASS: voice_out");
    return 0;
}
