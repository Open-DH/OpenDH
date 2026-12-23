/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Adapter audio packets to the ALSA write boundary, with the real queue, conversion and
 * player thread of audio.c. Known samples go in; the fake device records what is written. */
#define _POSIX_C_SOURCE 200809L
#include "audio.c"
#include <assert.h>
#include <time.h>
#include <errno.h>

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int16_t rec[2 * 400000];
static size_t rec_frames;
static int opens, closes, recovers, drains, epipe_once, stalled;
static unsigned got_rate, got_ch, got_latency;

int snd_pcm_open(snd_pcm_t **p, const char *n, snd_pcm_stream_t s, int m)
{ (void)m; assert(!strcmp(n, "main_cp") && s == SND_PCM_STREAM_PLAYBACK); opens++; *p = (snd_pcm_t *)1; return 0; }
int snd_pcm_set_params(snd_pcm_t *p, snd_pcm_format_t f, snd_pcm_access_t a, unsigned c, unsigned r, int s, unsigned l)
{ (void)p; (void)s; assert(f == SND_PCM_FORMAT_S16_LE && a == SND_PCM_ACCESS_RW_INTERLEAVED); got_rate = r; got_ch = c; got_latency = l; return 0; }
snd_pcm_sframes_t snd_pcm_writei(snd_pcm_t *p, const void *b, snd_pcm_uframes_t n)
{
    (void)p;
    for (;;) {                     /* a stalled device blocks, as ALSA does */
        struct timespec t = {0, 1000000};
        pthread_mutex_lock(&mu);
        if (!stalled) break;
        pthread_mutex_unlock(&mu); nanosleep(&t, NULL);
    }
    if (epipe_once) { epipe_once = 0; pthread_mutex_unlock(&mu); return -EPIPE; }
    assert(rec_frames + n <= sizeof(rec) / 4);
    memcpy(rec + rec_frames * 2, b, n * 4); rec_frames += n;
    pthread_mutex_unlock(&mu);
    return (snd_pcm_sframes_t)n;
}
int snd_pcm_recover(snd_pcm_t *p, int e, int s) { (void)p; (void)s; assert(e == -EPIPE); recovers++; return 0; }
int snd_pcm_drain(snd_pcm_t *p) { (void)p; drains++; return 0; }
int snd_pcm_close(snd_pcm_t *p) { (void)p; closes++; return 0; }

static size_t frames(void) { size_t v; pthread_mutex_lock(&mu); v = rec_frames; pthread_mutex_unlock(&mu); return v; }
static void await(size_t n)
{
    int i; struct timespec t = {0, 1000000};
    for (i = 0; i < 2000 && frames() < n; i++) nanosleep(&t, NULL);
    if (frames() != n) { printf("FAIL frames %zu want %zu\n", frames(), n); exit(1); }
}

int main(void)
{
    int16_t media[2 * 960], voice[480], loud[2 * 960];
    static unsigned char big[64 * 1024];
    size_t i, at;
    for (i = 0; i < 960; i++) { media[2 * i] = (int16_t)i; media[2 * i + 1] = (int16_t)-(int)i; }
    for (i = 0; i < 480; i++) voice[i] = (int16_t)(100 + i);

    assert(!audio_start("main_cp", 48000, 2));
    assert(got_rate == 48000 && got_ch == 2 && got_latency == 100000);
    audio_push_format((unsigned char *)media, sizeof(media), 4, 1.0f);
    await(960);
    assert(!memcmp(rec, media, sizeof(media)));
    puts("PASS 48 kHz stereo media reaches ALSA unchanged");

    at = frames();
    audio_push_format((unsigned char *)voice, sizeof(voice), 5, 1.0f);
    await(at + 1440);
    for (i = 0; i < 1440; i++) assert(rec[2 * (at + i)] == voice[i / 3] && rec[2 * (at + i) + 1] == voice[i / 3]);
    puts("PASS 16 kHz mono voice becomes 48 kHz stereo at the right pitch");

    /* Two adapter streams at once are QUEUED one after the other, not mixed. */
    pthread_mutex_lock(&mu); stalled = 1; pthread_mutex_unlock(&mu);
    at = frames();
    audio_push_format((unsigned char *)media, sizeof(media), 4, 1.0f);
    audio_push_format((unsigned char *)voice, sizeof(voice), 5, 1.0f);
    pthread_mutex_lock(&mu); stalled = 0; pthread_mutex_unlock(&mu);
    await(at + 960 + 1440);
    assert(!memcmp(rec + 2 * at, media, sizeof(media)) && rec[2 * (at + 960)] == 100);
    puts("PASS concurrent media and voice share one queue in arrival order (no mixing here)");

    audio_set_gain(0.5f); at = frames();
    for (i = 0; i < 1920; i++) loud[i] = 20000;
    audio_push_format((unsigned char *)loud, sizeof(loud), 4, 1.0f); await(at + 960);
    assert(rec[2 * at] == 10000);
    audio_set_gain(1.0f);
    puts("PASS output gain");

    epipe_once = 1; at = frames();
    audio_push_format((unsigned char *)media, sizeof(media), 4, 1.0f);
    await(at + 960); assert(recovers == 1 && audio_underruns() == 1);
    puts("PASS an underrun is recovered and the packet is written again");

    /* A stuck device must never block the USB thread: the 512 KiB queue drops whole records. */
    pthread_mutex_lock(&mu); stalled = 1; pthread_mutex_unlock(&mu);
    for (i = 0; i < 20; i++) audio_push(big, sizeof(big));
    assert(g_rb.dropped >= 10);
    pthread_mutex_lock(&mu); stalled = 0; pthread_mutex_unlock(&mu);
    puts("PASS stalled device: bounded queue, caller not blocked");

    audio_stop(); assert(opens == 1 && closes == 1 && drains == 1);
    audio_push((unsigned char *)media, sizeof(media));   /* after stop: ignored */
    assert(!audio_start("main_cp", 48000, 2)); audio_stop(); assert(opens == 2 && closes == 2);
    puts("PASS stop, late packet, restart");
    return 0;
}
