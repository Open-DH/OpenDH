/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Car microphone capture and uplink. Capture and serialized USB output have
 * separate workers and locks; a stalled USB write must never stop draining ALSA.
 * This file does no DSP loading and no GPIO, MICOM or codec control: mic_clock.c
 * and mic_mix.c do that before main.c activates capture. On the target driver
 * hw_params/hw_free themselves still touch the codec. See docs/AUDIO.md.
 */
#define _POSIX_C_SOURCE 200809L
#include "mic.h"
#include "cpc200_session.h"
#include "cpc200_protocol.h"
#include <alsa/asoundlib.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define MIC_RATE 16000
#define PACKET_FRAMES 320
#define READ_FRAMES 1024
#define QUEUE_PACKETS 6 /* 120ms; oldest packets discarded, never block capture */
#define PACKET_MAX_AGE 0.12
#define NO_DATA_SECONDS 0.5
#define XRUN_LIMIT 3

typedef struct {
    int16_t pcm[PACKET_FRAMES];
    unsigned epoch;
    double time;
} mic_packet;
static pthread_t capture_worker, send_worker;
static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
/* Only sender and session detach hold send_lock, never the ALSA reader. */
static pthread_mutex_t send_lock = PTHREAD_MUTEX_INITIALIZER;
static int started, running, active, opened;
static unsigned generation, channels = 2;
static float requested_gain = 1.0f;
static cpc_session *session;
static char device[128];
static mic_packet queue[QUEUE_PACKETS];
static unsigned q_head, q_count;
static unsigned long frames, bytes, sent, dropped, send_errors, xruns;
static unsigned peak, right_peak, output_peak;
static uint64_t raw_squares, raw_right_squares;
static int64_t raw_sum;
static double monotonic(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}
static void idle_pause(void) {
    struct timespec t = {0, 1000000}; nanosleep(&t, NULL);
}
static void clear_queue(void) { q_head = q_count = 0; }
static int still_wanted(unsigned epoch) {
    int yes;
    pthread_mutex_lock(&state_lock);
    yes = running && active && generation == epoch;
    pthread_mutex_unlock(&state_lock);
    return yes;
}
static void log_stats(void) {
    double mean = frames ? (double)raw_sum / frames : 0;
    double power = frames ? (double)raw_squares / frames : 0;
    double ac = power - mean * mean;
    fprintf(stdout, "[mic] stats raw_frames=%lu raw_left_peak=%u raw_right_peak=%u "
            "raw_left_mean=%.2f raw_left_ac_rms=%.2f raw_right_rms=%.2f "
            "output_peak=%u sent=%lu queue_drop=%lu send_errors=%lu xruns=%lu\n",
            frames, peak, right_peak, mean, sqrt(ac > 0 ? ac : 0),
            frames ? sqrt((double)raw_right_squares / frames) : 0,
            output_peak, sent, dropped, send_errors, xruns);
}
static int open_capture(snd_pcm_t **out, unsigned ch) {
    snd_pcm_t *pcm = NULL;
    snd_pcm_hw_params_t *p = NULL;
    unsigned rate = MIC_RATE, actual_rate = 0, actual_ch = 0;
    /* Exact target table: 64..128 period bytes. Stereo S16 =>16..32 frames.
     * The older request1024 always negotiated32. No rate/device sweep. */
    snd_pcm_uframes_t period = 32, buffer = 0;
    snd_pcm_format_t format;
    snd_pcm_access_t access;
    int rc, dir = 0;
#define CHECK(x) do { rc = (x); if (rc < 0) goto fail; } while (0)
    CHECK(snd_pcm_open(&pcm, device, SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK));
    CHECK(snd_pcm_hw_params_malloc(&p));
    CHECK(snd_pcm_hw_params_any(pcm, p));
    CHECK(snd_pcm_hw_params_set_access(pcm, p, SND_PCM_ACCESS_RW_INTERLEAVED));
    CHECK(snd_pcm_hw_params_set_format(pcm, p, SND_PCM_FORMAT_S16_LE));
    CHECK(snd_pcm_hw_params_set_rate_near(pcm, p, &rate, &dir));
    if (rate != MIC_RATE) { rc = -EINVAL; goto fail; }
    CHECK(snd_pcm_hw_params_set_channels(pcm, p, ch));
    CHECK(snd_pcm_hw_params_set_period_size_near(pcm, p, &period, &dir));
    CHECK(snd_pcm_hw_params(pcm, p));
    CHECK(snd_pcm_hw_params_current(pcm, p));
    CHECK(snd_pcm_hw_params_get_rate(p, &actual_rate, &dir));
    CHECK(snd_pcm_hw_params_get_channels(p, &actual_ch));
    CHECK(snd_pcm_hw_params_get_format(p, &format));
    CHECK(snd_pcm_hw_params_get_access(p, &access));
    CHECK(snd_pcm_hw_params_get_period_size(p, &period, &dir));
    CHECK(snd_pcm_hw_params_get_buffer_size(p, &buffer));
    fprintf(stdout, "[mic] applied %s rate=%u ch=%u period=%lu buffer=%lu\n",
            device, actual_rate, actual_ch, (unsigned long)period, (unsigned long)buffer);
    if (actual_rate != MIC_RATE || actual_ch != ch ||
        format != SND_PCM_FORMAT_S16_LE || access != SND_PCM_ACCESS_RW_INTERLEAVED ||
        (period != 32 && !(ch == 1 && period == 64)) || buffer < 1024) {
        rc = -EINVAL; goto fail;
    }
    CHECK(snd_pcm_prepare(pcm));
    snd_pcm_hw_params_free(p); *out = pcm; return 0;
fail:
    fprintf(stdout, "[mic] capture refused rc=%d: %s; next voice transition may retry\n", rc, snd_strerror(rc));
    if (p) snd_pcm_hw_params_free(p);
    if (pcm) snd_pcm_close(pcm);
    return -1;
#undef CHECK
}
/* Fixed-gain DC block and a block limiter. The limiter only reduces gain;
 * there is no automatic silence/noise boost. 64x is explicit launch policy,
 * not evidence that the recorded low samples contain speech. */
static void finish_packet(mic_packet *packet, const float *filtered, float gain) {
    unsigned i;
    float largest = 0, effective;
    for (i = 0; i < PACKET_FRAMES; ++i) {
        float value = fabsf(filtered[i]);
        if (value > largest) largest = value;
    }
    effective = gain;
    if (largest * effective > 30000.0f) effective = 30000.0f / largest;
    for (i = 0; i < PACKET_FRAMES; ++i)
        packet->pcm[i] = (int16_t)(filtered[i] * effective);
}
static void enqueue(mic_packet *packet) {
    unsigned i;
    pthread_mutex_lock(&state_lock);
    if (running && active && packet->epoch == generation) {
        if (q_count == QUEUE_PACKETS) {
            q_head = (q_head + 1) % QUEUE_PACKETS; --q_count; ++dropped;
        }
        queue[(q_head + q_count) % QUEUE_PACKETS] = *packet; ++q_count;
        for (i = 0; i < PACKET_FRAMES; ++i) {
            int v = packet->pcm[i];
            unsigned a = (unsigned)(v < 0 ? -v : v);
            if (a > output_peak) output_peak = a;
        }
        pthread_cond_signal(&ready);
    }
    pthread_mutex_unlock(&state_lock);
}
int (*mic_capture_tap)(int16_t *pcm, unsigned n, long avail);
static void *send_thread(void *unused) {
    (void)unused;
    for (;;) {
        mic_packet packet;
        cpc_session *s = NULL;
        int rc;
        pthread_mutex_lock(&state_lock);
        while (running && q_count == 0) pthread_cond_wait(&ready, &state_lock);
        if (!running) { pthread_mutex_unlock(&state_lock); return NULL; }
        packet = queue[q_head]; q_head = (q_head + 1) % QUEUE_PACKETS; --q_count;
        pthread_mutex_unlock(&state_lock);
        pthread_mutex_lock(&send_lock);
        pthread_mutex_lock(&state_lock);
        if (running && active && packet.epoch == generation &&
            monotonic() - packet.time <= PACKET_MAX_AGE) s = session;
        if (!s) ++dropped;
        pthread_mutex_unlock(&state_lock);
        if (s) {
            rc = cpc_session_send_audio_uplink(s, CPC_AUDIO_16K, CPC_AUDIO_TYPE_MIC,
                                              1.0f, packet.pcm, sizeof(packet.pcm));
            pthread_mutex_lock(&state_lock);
            if (rc == 0) ++sent; else ++send_errors;
            pthread_mutex_unlock(&state_lock);
        }
        pthread_mutex_unlock(&send_lock);
    }
}
static void *capture_thread(void *unused) {
    snd_pcm_t *pcm = NULL;
    int16_t raw[READ_FRAMES * 2];
    float filtered[PACKET_FRAMES], previous_input = 0, previous_output = 0;
    mic_packet packet;
    unsigned epoch = 0, failed_epoch = 0, ch = 2, used = 0, xrun_cursor = 0;
    int filter_ready = 0;
    double last_data = 0, xrun_times[XRUN_LIMIT] = {0, 0, 0};
    (void)unused;
    for (;;) {
        int run, want;
        float gain;
        unsigned current;
        snd_pcm_sframes_t got;
        pthread_mutex_lock(&state_lock);
        run = running; want = active; current = generation; ch = channels; gain = requested_gain;
        pthread_mutex_unlock(&state_lock);
        if (!run || !want || epoch != current) {
            if (pcm) { snd_pcm_drop(pcm); snd_pcm_close(pcm); pcm = NULL; }
            pthread_mutex_lock(&state_lock); opened = 0; pthread_mutex_unlock(&state_lock);
            used = 0; previous_input = previous_output = 0; filter_ready = 0; xrun_cursor = 0;
            memset(xrun_times, 0, sizeof(xrun_times));
            epoch = current;
            if (!run) break;
            if (!want) { idle_pause(); continue; }
        }
        if (failed_epoch && failed_epoch == current) { idle_pause(); continue; }
        if (!pcm) {
            if (open_capture(&pcm, ch)) { failed_epoch = current; continue; }
            last_data = monotonic();
            pthread_mutex_lock(&state_lock); opened = 1; pthread_mutex_unlock(&state_lock);
            if (!still_wanted(epoch)) continue;
        }
        got = snd_pcm_readi(pcm, raw, READ_FRAMES);
        if (got == -EAGAIN || got == 0) {
            if (monotonic() - last_data < NO_DATA_SECONDS) { idle_pause(); continue; }
            fprintf(stdout, "[mic] no frames for500ms; capture stopped for this voice session\n");
        } else if (got == -EPIPE && monotonic() - last_data < NO_DATA_SECONDS) {
            double time = monotonic();
            if (time - xrun_times[xrun_cursor] >= 1.0 && still_wanted(epoch)) {
                xrun_times[xrun_cursor] = time; xrun_cursor = (xrun_cursor + 1) % XRUN_LIMIT;
                pthread_mutex_lock(&state_lock); ++xruns; clear_queue(); pthread_mutex_unlock(&state_lock);
                used = 0; previous_input = previous_output = 0; filter_ready = 0;
                /* Target prepare only zeros/reset runtime bookkeeping. It is not
                 * hw_params/free; no codec reinitialization or recover loop. */
                if (snd_pcm_prepare(pcm) == 0) { idle_pause(); continue; }
            }
            fprintf(stdout, "[mic] xrun recovery budget/prepare failed; capture stopped\n");
        } else if (got > 0 && got <= READ_FRAMES) {
            unsigned i;
            unsigned left_pk = 0, right_pk = 0;
            int64_t sum = 0;
            uint64_t squares = 0, right_squares = 0;
            last_data = monotonic();
            if (!still_wanted(epoch)) continue;
            for (i = 0; i < (unsigned)got; ++i) {
                int left = raw[i * ch], right = ch == 2 ? raw[i * ch + 1] : 0;
                unsigned a = (unsigned)(left < 0 ? -left : left);
                unsigned b = (unsigned)(right < 0 ? -right : right);
                float value;
                if (!filter_ready) { previous_input = (float)left; previous_output = 0; filter_ready = 1; }
                value = (float)left - previous_input + 0.97f * previous_output;
                if (a > left_pk) left_pk = a;
                if (b > right_pk) right_pk = b;
                sum += left; squares += (uint64_t)((int64_t)left * left);
                right_squares += (uint64_t)((int64_t)right * right);
                previous_input = (float)left; previous_output = value;
                filtered[used++] = value;
                if (used == PACKET_FRAMES && mic_capture_tap) {
                    int16_t tapped[PACKET_FRAMES];
                    unsigned k;
                    long avail = (long)snd_pcm_avail_update(pcm);
                    if (avail < 0) avail = 0;
                    for (k = 0; k < PACKET_FRAMES; ++k)
                        tapped[k] = (int16_t)(filtered[k] > 32767.0f ? 32767.0f :
                                              filtered[k] < -32768.0f ? -32768.0f : filtered[k]);
                    if (mic_capture_tap(tapped, PACKET_FRAMES, avail + (long)got - (long)i - 1))
                        for (k = 0; k < PACKET_FRAMES; ++k) filtered[k] = tapped[k];
                }
                if (used == PACKET_FRAMES) {
                    packet.epoch = epoch; packet.time = monotonic();
                    finish_packet(&packet, filtered, gain); enqueue(&packet); used = 0;
                }
            }
            pthread_mutex_lock(&state_lock);
            frames += (unsigned long)got; bytes += (unsigned long)got * 2;
            raw_sum += sum; raw_squares += squares; raw_right_squares += right_squares;
            if (left_pk > peak) peak = left_pk;
            if (right_pk > right_peak) right_peak = right_pk;
            pthread_mutex_unlock(&state_lock);
            continue;
        } else fprintf(stdout, "[mic] read failed rc=%ld; no blocking recover\n", (long)got);
        snd_pcm_drop(pcm); snd_pcm_close(pcm); pcm = NULL; used = 0;
        pthread_mutex_lock(&state_lock); opened = 0; clear_queue(); pthread_mutex_unlock(&state_lock);
        failed_epoch = current;
    }
    return NULL;
}
int mic_start(const char *dev, cpc_session *s) {
    int rc;
    if (!dev || strlen(dev) >= sizeof(device)) return -1;
    pthread_mutex_lock(&state_lock);
    if (started) { pthread_mutex_unlock(&state_lock); return 0; }
    strcpy(device, dev); session = s; running = 1; active = opened = 0; ++generation;
    frames = bytes = sent = dropped = send_errors = xruns = 0;
    raw_sum = 0; raw_squares = raw_right_squares = 0; peak = right_peak = output_peak = 0;
    clear_queue();
    rc = pthread_create(&send_worker, NULL, send_thread, NULL);
    if (rc) { running = 0; pthread_mutex_unlock(&state_lock); return -1; }
    rc = pthread_create(&capture_worker, NULL, capture_thread, NULL);
    if (rc) { running = 0; pthread_cond_broadcast(&ready); }
    else started = 1;
    pthread_mutex_unlock(&state_lock);
    if (rc) pthread_join(send_worker, NULL);
    return rc ? -1 : 0;
}
void mic_stop(void) {
    int join;
    pthread_mutex_lock(&state_lock);
    running = active = 0; ++generation; clear_queue(); join = started;
    pthread_cond_broadcast(&ready); pthread_mutex_unlock(&state_lock);
    if (join) { pthread_join(capture_worker, NULL); pthread_join(send_worker, NULL); }
    pthread_mutex_lock(&state_lock);
    if (join) log_stats();
    started = opened = 0; session = NULL;
    pthread_mutex_unlock(&state_lock);
}
void mic_set_session(cpc_session *s) {
    pthread_mutex_lock(&state_lock); active = 0; ++generation; clear_queue(); pthread_mutex_unlock(&state_lock);
    pthread_mutex_lock(&send_lock);
    pthread_mutex_lock(&state_lock); session = s; pthread_mutex_unlock(&state_lock);
    pthread_mutex_unlock(&send_lock);
}
void mic_set_active(int on) {
    pthread_mutex_lock(&state_lock);
    if (active != !!on) {
        if (!on) log_stats();
        active = !!on; ++generation; clear_queue();
    }
    pthread_mutex_unlock(&state_lock);
}
void mic_set_format(unsigned rate, unsigned ch) {
    pthread_mutex_lock(&state_lock);
    if (!started && rate == MIC_RATE && (ch == 1 || ch == 2)) channels = ch;
    pthread_mutex_unlock(&state_lock);
}
void mic_set_gain(float value) {
    pthread_mutex_lock(&state_lock);
    if (isfinite(value) && value >= 0 && value <= 128) requested_gain = value;
    pthread_mutex_unlock(&state_lock);
}
#define GETTER(type, name, value) type name(void) { type v; pthread_mutex_lock(&state_lock); v = value; pthread_mutex_unlock(&state_lock); return v; }
GETTER(int, mic_is_active, active)
GETTER(int, mic_opened, opened)
GETTER(unsigned long, mic_frames, frames)
GETTER(unsigned long, mic_bytes, bytes)
GETTER(unsigned long, mic_sent, sent)
GETTER(unsigned, mic_peak, peak)
