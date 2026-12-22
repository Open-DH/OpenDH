/*
 * audio.c — Genesis CarPlay media audio sink.
 *
 * CPC200 media audio is S16LE / 48 kHz / stereo (measured). It is routed to the
 * factory CarPlay media PCM (`main_cp`, from /etc/asound.conf) via ALSA.
 *
 * A bounded ring buffer + player thread decouple the USB/session thread from
 * ALSA, and underruns are recovered with snd_pcm_recover().
 */
#define _POSIX_C_SOURCE 200809L

#include "audio.h"
#include "ringbuf.h"

#include <alsa/asoundlib.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define AUDIO_QUEUE_BYTES (512u * 1024u)   /* ~1.3 s @ 48k stereo S16LE */
#define WRITE_CHUNK       8192

static ringbuf_t       g_rb;
static int             g_rb_ready = 0;
static pthread_t       g_thread;
static int             g_thread_started = 0;
static snd_pcm_t      *g_pcm = NULL;
static volatile int    g_running = 0;
static unsigned        g_channels = 2;
static unsigned        g_rate = 48000;
static volatile float  g_gain = 1.0f;       /* software output gain */
static unsigned long   g_chunks = 0, g_bytes = 0, g_underruns = 0, g_converted = 0;

/* Scratch buffer for format conversion (only touched by the session thread). */
static int16_t         g_conv[48000 * 2];

/*
 * Convert a dongle audio packet to the sink's native 48 kHz stereo S16LE.
 *
 * Media (decode_type 4) already matches. Voice for Siri/calls arrives as 16 kHz
 * MONO (decode_type 5); feeding that straight into a 48 kHz stereo PCM would play
 * it three times too slow, so it is upsampled here. Rates that divide 48 kHz
 * exactly (16 k, 8 k, 24 k) use integer replication; anything else falls back to
 * linear interpolation. `volume` is the adapter's own per-packet multiplier.
 */
static unsigned convert_to_sink(const unsigned char *pcm, unsigned len, unsigned decode_type,
                                float volume, int16_t *out, unsigned out_cap_frames)
{
    const int16_t *src = (const int16_t *)pcm;
    unsigned src_rate, src_ch;

    switch (decode_type) {
    case 2: src_rate = 44100; src_ch = 2; break;
    case 3: src_rate =  8000; src_ch = 1; break;
    case 4: src_rate = 48000; src_ch = 2; break;
    case 5: src_rate = 16000; src_ch = 1; break;
    default: src_rate = 48000; src_ch = 2; break;
    }

    unsigned frames = len / (src_ch * 2);
    if (frames == 0) return 0;

    if (volume <= 0.0f) volume = 1.0f;
    float g = g_gain * volume;
    unsigned out_frames = 0;

    if (src_rate == g_rate && src_ch == g_channels) {
        /* already native - fast path still needs the gain applied */
        if (g == 1.0f) {
            if (len > out_cap_frames * g_channels * 2) len = out_cap_frames * g_channels * 2;
            memcpy(out, pcm, len);
            return len;
        }
        if (frames > out_cap_frames) frames = out_cap_frames;
        for (unsigned i = 0; i < frames * g_channels; i++) {
            int v = (int)(src[i] * g);
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            out[i] = (int16_t)v;
        }
        return (unsigned)(frames * g_channels * 2);
    }

    if (g_rate % src_rate == 0) {
        unsigned up = g_rate / src_rate;
        for (unsigned f = 0; f < frames && out_frames < out_cap_frames; f++) {
            for (unsigned r = 0; r < up && out_frames < out_cap_frames; r++, out_frames++) {
                if (src_ch == 1) {
                    int v = (int)(src[f] * g);
                    if (v > 32767) v = 32767; if (v < -32768) v = -32768;
                    out[out_frames * 2 + 0] = (int16_t)v;
                    out[out_frames * 2 + 1] = (int16_t)v;
                } else {
                    int l = (int)(src[f * 2 + 0] * g);
                    int rr = (int)(src[f * 2 + 1] * g);
                    if (l > 32767) l = 32767; if (l < -32768) l = -32768;
                    if (rr > 32767) rr = 32767; if (rr < -32768) rr = -32768;
                    out[out_frames * 2 + 0] = (int16_t)l;
                    out[out_frames * 2 + 1] = (int16_t)rr;
                }
            }
        }
        return (unsigned)(out_frames * 2 * 2);
    }

    /* linear interpolation for odd rates such as 44.1 kHz */
    {
        double step = (double)src_rate / (double)g_rate;
        double pos = 0.0;
        while (out_frames < out_cap_frames) {
            unsigned i = (unsigned)pos;
            if (i + 1 >= frames) break;
            double t = pos - (double)i;
            for (unsigned c = 0; c < g_channels; c++) {
                unsigned sc = (src_ch == 1) ? 0 : (c < src_ch ? c : src_ch - 1);
                double a = src[i * src_ch + sc];
                double b = src[(i + 1) * src_ch + sc];
                int v = (int)((a + (b - a) * t) * g);
                if (v > 32767) v = 32767; if (v < -32768) v = -32768;
                out[out_frames * 2 + c] = (int16_t)v;
            }
            out_frames++;
            pos += step;
        }
        return (unsigned)(out_frames * 2 * 2);
    }
}

void audio_push_format(const unsigned char *pcm, unsigned int len,
                       unsigned decode_type, float volume)
{
    unsigned bytes;
    if (!g_rb_ready || len == 0) return;

    if (decode_type == 4 && volume >= 0.999f && g_gain == 1.0f) {
        audio_push(pcm, len);           /* common case: nothing to do */
        return;
    }
    bytes = convert_to_sink(pcm, len, decode_type, volume, g_conv,
                            (unsigned)(sizeof(g_conv) / (2 * sizeof(int16_t))));
    if (bytes == 0) return;
    g_converted++;
    audio_push((const unsigned char *)g_conv, bytes);
}

void audio_set_gain(float gain)
{
    if (gain < 0.0f) gain = 0.0f;
    if (gain > 1.0f) gain = 1.0f;
    g_gain = gain;
}

float audio_get_gain(void) { return g_gain; }

static void *player_thread(void *arg)
{
    unsigned char buf[WRITE_CHUNK];
    (void)arg;
    while (g_running) {
        size_t n = rb_read(&g_rb, buf, sizeof(buf));
        if (n == 0) break;                       /* stopped + drained */
        n -= (n % (g_channels * 2));             /* whole frames only */
        if (n == 0) continue;

        snd_pcm_sframes_t frames = (snd_pcm_sframes_t)(n / (g_channels * 2));
        snd_pcm_sframes_t written = snd_pcm_writei(g_pcm, buf, frames);
        if (written < 0) {
            int err = (int)written;
            g_underruns++;
            err = snd_pcm_recover(g_pcm, err, 1);   /* silent=1 */
            if (err < 0) {
                fprintf(stdout, "[audio] snd_pcm_recover failed: %s\n", snd_strerror(err));
                break;
            }
            written = snd_pcm_writei(g_pcm, buf, frames);
            if (written < 0) {
                fprintf(stdout, "[audio] writei failed: %s\n", snd_strerror((int)written));
                break;
            }
        }
        g_chunks++;
        g_bytes += n;
    }
    return NULL;
}

int audio_start(const char *device, unsigned rate, unsigned channels)
{
    int err;

    if (g_pcm || !device) return -1;

    err = snd_pcm_open(&g_pcm, device, SND_PCM_STREAM_PLAYBACK, 0);
    if (err < 0) {
        fprintf(stdout, "[audio] open \"%s\": %s\n", device, snd_strerror(err));
        g_pcm = NULL;
        return -1;
    }
    /* 100 ms target latency, soft resample allowed */
    err = snd_pcm_set_params(g_pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                             channels, rate, 1, 100000);
    if (err < 0) {
        fprintf(stdout, "[audio] set_params: %s\n", snd_strerror(err));
        snd_pcm_close(g_pcm); g_pcm = NULL;
        return -1;
    }
    if (rb_init(&g_rb, AUDIO_QUEUE_BYTES) != 0) {
        snd_pcm_close(g_pcm); g_pcm = NULL;
        return -1;
    }
    g_rb_ready = 1;
    g_channels = channels;
    g_rate = rate;
    g_running = 1;
    if (pthread_create(&g_thread, NULL, player_thread, NULL) != 0) {
        g_running = 0; rb_free(&g_rb); g_rb_ready = 0;
        snd_pcm_close(g_pcm); g_pcm = NULL;
        fprintf(stderr, "[audio] player worker creation failed\n");
        return -1;
    }
    g_thread_started = 1;

    fprintf(stdout, "[audio] \"%s\" %u Hz %u ch S16LE, 100ms latency\n", device, rate, channels);
    return 0;
}

void audio_push(const unsigned char *pcm, unsigned int len)
{
    if (!g_rb_ready || len == 0) return;
    rb_write_record(&g_rb, pcm, len);
}

void audio_stop(void)
{
    if (!g_rb_ready) return;
    g_running = 0;
    rb_stop(&g_rb);
    if (g_thread_started) { pthread_join(g_thread, NULL); g_thread_started = 0; }
    if (g_pcm) { snd_pcm_drain(g_pcm); snd_pcm_close(g_pcm); g_pcm = NULL; }
    rb_free(&g_rb);
    g_rb_ready = 0;
}

unsigned long audio_chunks(void)    { return g_chunks; }
unsigned long audio_bytes(void)     { return g_bytes; }
unsigned long audio_underruns(void) { return g_underruns; }
unsigned long audio_converted(void) { return g_converted; }
int           audio_active(void)    { return g_pcm != NULL; }
