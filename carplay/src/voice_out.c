/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* voice_out.c — CarPlay voice downlink on the factory voice output. See voice_out.h.
 * One worker thread owns the PCM. It opens on want(1), writes queued packets
 * non-blocking, and on want(0) lets the queued audio play out (bounded) and closes, so
 * the factory's own VR/nav TTS can use the device again. No mixer, codec, GPIO or MICOM
 * access. */
#define _POSIX_C_SOURCE 200809L
#include "voice_out.h"
#include <alsa/asoundlib.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define VO_RATE 16000
#define VO_LATENCY_US 120000
#define VO_SLOT_BYTES 4096
#define VO_QUEUE 8                  /* 8 x 30 ms packets; oldest dropped when full */
#define VO_DRAIN_MAX_MS 300

typedef struct { unsigned len; unsigned char pcm[VO_SLOT_BYTES]; } vo_packet;

static pthread_t worker;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int started, running, want, is_open;
static unsigned epoch;                  /* bumped on every want change */
static char dev[128];
static vo_packet queue[VO_QUEUE];
static unsigned q_head, q_count;
static unsigned long written, dropped, xruns;

static void sleep_ms(unsigned ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}

static void wait_ms(unsigned ms)      /* lock held */
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += (long)ms * 1000000L;
    while (t.tv_nsec >= 1000000000L) { t.tv_sec++; t.tv_nsec -= 1000000000L; }
    pthread_cond_timedwait(&cond, &lock, &t);
}

void (*voice_written_tap)(const int16_t *pcm, unsigned frames, unsigned channels, unsigned rate, long delay);

static snd_pcm_t *open_out(void)
{
    snd_pcm_t *pcm = NULL;
    int rc = snd_pcm_open(&pcm, dev, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
    if (rc < 0) {
        fprintf(stdout, "[vout] open %s failed: %s - voice stays on the main output\n", dev, snd_strerror(rc));
        return NULL;
    }
    rc = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                            1, VO_RATE, 1, VO_LATENCY_US);
    if (rc < 0) {
        fprintf(stdout, "[vout] %s refused 16 kHz mono: %s - voice stays on the main output\n", dev, snd_strerror(rc));
        snd_pcm_close(pcm);
        return NULL;
    }
    fprintf(stdout, "[vout] opened %s 16000 Hz mono (CarPlay voice -> factory voice output)\n", dev);
    return pcm;
}

static void close_out(snd_pcm_t *pcm, int drain)
{
    if (drain) {
        snd_pcm_sframes_t delay = 0;
        unsigned waited = 0;
        while (waited < VO_DRAIN_MAX_MS && snd_pcm_delay(pcm, &delay) == 0 && delay > 0) {
            sleep_ms(10); waited += 10;
        }
    }
    snd_pcm_drop(pcm);
    snd_pcm_close(pcm);
    pthread_mutex_lock(&lock);
    is_open = 0;
    fprintf(stdout, "[vout] closed: written=%lu frames dropped=%lu xruns=%lu\n", written, dropped, xruns);
    pthread_mutex_unlock(&lock);
}

/* Write one packet; 0 ok, -1 the device failed (closed by the caller). */
static int write_packet(snd_pcm_t *pcm, const vo_packet *p, unsigned my_epoch)
{
    const int16_t *s = (const int16_t *)p->pcm;
    snd_pcm_uframes_t left = p->len / 2;
    unsigned spins = 0;
    while (left) {
        snd_pcm_sframes_t n = snd_pcm_writei(pcm, s, left);
        if (n == -EAGAIN) {
            int stale;
            pthread_mutex_lock(&lock);
            stale = !running || epoch != my_epoch;
            pthread_mutex_unlock(&lock);
            if (stale || ++spins > 200) return 0;     /* give up on this packet, never hang */
            sleep_ms(2);
            continue;
        }
        if (n == -EPIPE) {
            pthread_mutex_lock(&lock); xruns++; pthread_mutex_unlock(&lock);
            if (snd_pcm_prepare(pcm) < 0) return -1;
            continue;
        }
        if (n < 0) {
            fprintf(stdout, "[vout] write failed: %s\n", snd_strerror((int)n));
            return -1;
        }
        if (voice_written_tap && n > 0) {
            snd_pcm_sframes_t delay = 0;
            if (snd_pcm_delay(pcm, &delay) == 0) voice_written_tap(s, (unsigned)n, 1, VO_RATE, delay);
        }
        pthread_mutex_lock(&lock); written += (unsigned long)n; pthread_mutex_unlock(&lock);
        s += n; left -= (snd_pcm_uframes_t)n;
    }
    return 0;
}

static void *run(void *unused)
{
    snd_pcm_t *pcm = NULL;
    unsigned failed_epoch = 0, my_epoch = 0;
    int failed = 0;
    (void)unused;
    pthread_mutex_lock(&lock);
    for (;;) {
        vo_packet p;
        if (!running) break;
        if (!pcm && want && !(failed && failed_epoch == epoch)) {
            my_epoch = epoch;
            pthread_mutex_unlock(&lock);
            pcm = open_out();
            pthread_mutex_lock(&lock);
            if (!pcm) { failed = 1; failed_epoch = my_epoch; continue; }
            failed = 0;
            q_head = q_count = 0;
            is_open = want && epoch == my_epoch;
            if (!is_open) {              /* closed again while opening */
                pthread_mutex_unlock(&lock);
                close_out(pcm, 0); pcm = NULL;
                pthread_mutex_lock(&lock);
            }
            continue;
        }
        if (pcm && q_count) {
            p = queue[q_head]; q_head = (q_head + 1) % VO_QUEUE; q_count--;
            my_epoch = epoch;
            pthread_mutex_unlock(&lock);
            if (write_packet(pcm, &p, my_epoch)) { close_out(pcm, 0); pcm = NULL; }
            pthread_mutex_lock(&lock);
            if (!pcm) { failed = 1; failed_epoch = epoch; }
            continue;
        }
        if (pcm && want && !is_open) {   /* re-wanted while draining */
            is_open = 1;
            continue;
        }
        if (pcm && !want) {
            pthread_mutex_unlock(&lock);
            close_out(pcm, 1); pcm = NULL;
            pthread_mutex_lock(&lock);
            continue;
        }
        wait_ms(20);
    }
    pthread_mutex_unlock(&lock);
    if (pcm) close_out(pcm, 0);
    return NULL;
}

int voice_out_start(const char *device)
{
    pthread_mutex_lock(&lock);
    if (started) { pthread_mutex_unlock(&lock); return 0; }
    snprintf(dev, sizeof(dev), "%s", device && *device ? device : VOICE_OUT_DEVICE);
    running = 1; want = 0; is_open = 0; q_head = q_count = 0;
    if (pthread_create(&worker, NULL, run, NULL)) { running = 0; pthread_mutex_unlock(&lock); return -1; }
    started = 1;
    pthread_mutex_unlock(&lock);
    fprintf(stdout, "[vout] armed: CarPlay voice plays on %s while MICOM mixing is open\n", dev);
    return 0;
}

void voice_out_want(int on)
{
    pthread_mutex_lock(&lock);
    if (started && running && want != !!on) {
        want = !!on;
        epoch++;
        if (!want) is_open = 0;          /* new packets go to the main output from now */
        pthread_cond_signal(&cond);
    }
    pthread_mutex_unlock(&lock);
}

int voice_out_push(const void *pcm, unsigned len)
{
    int rc = -1;
    if (!pcm || !len || len > VO_SLOT_BYTES || (len & 1)) return -1;
    pthread_mutex_lock(&lock);
    if (started && running && want && is_open) {
        if (q_count == VO_QUEUE) { q_head = (q_head + 1) % VO_QUEUE; q_count--; dropped++; }
        vo_packet *slot = &queue[(q_head + q_count) % VO_QUEUE];
        slot->len = len;
        memcpy(slot->pcm, pcm, len);
        q_count++;
        pthread_cond_signal(&cond);
        rc = 0;
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

void voice_out_stop(void)
{
    pthread_mutex_lock(&lock);
    if (!started) { pthread_mutex_unlock(&lock); return; }
    running = 0; want = 0; is_open = 0;
    pthread_cond_signal(&cond);
    pthread_mutex_unlock(&lock);
    pthread_join(worker, NULL);
    pthread_mutex_lock(&lock); started = 0; pthread_mutex_unlock(&lock);
}

#define GETTER(name, var, type) type name(void) { type v; pthread_mutex_lock(&lock); v = var; pthread_mutex_unlock(&lock); return v; }
GETTER(voice_out_is_open, is_open, int)
GETTER(voice_out_written, written, unsigned long)
GETTER(voice_out_dropped, dropped, unsigned long)
GETTER(voice_out_xruns, xruns, unsigned long)
