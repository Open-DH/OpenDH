/* echo_cancel.c - see echo_cancel.h. */
#define _POSIX_C_SOURCE 200809L
#include "echo_cancel.h"

#include <dlfcn.h>
#include <stdio.h>
#include <pthread.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* SpeexDSP public API (speex/speex_echo.h), declared here: the image ships no headers. */
typedef struct SpeexEchoState_ SpeexEchoState;
#define SPEEX_ECHO_SET_SAMPLING_RATE 24
#define SPEEX_ECHO_GET_SAMPLING_RATE 25

#define RING 65536u                 /* ~4 s of reference; power of two */
#define FIT_FIRST 50                /* clock fit: start as if 50 updates (~1.5 s) were seen */
#define FIT_LAST  2000              /* and keep remembering about a minute */
#define RATE_MAX  0.001             /* 1000 ppm */
#define ERR_JUMP  1600              /* 100 ms: a gap or route change, jump */
#define REF_HOLD  (EC_RATE / 2)     /* no reference for 500 ms: pass the mic through */

static void *lib;
static SpeexEchoState *(*p_init)(int, int);
static void (*p_destroy)(SpeexEchoState *);
static void (*p_reset)(SpeexEchoState *);
static void (*p_cancel)(SpeexEchoState *, const int16_t *, const int16_t *, int16_t *);
static int  (*p_ctl)(SpeexEchoState *, int, void *);
static SpeexEchoState *state;

static int16_t  ring[RING];
static int64_t  tag[RING];          /* timeline position + 1 held by each slot; 0 = empty */
static int64_t  ref_last;           /* newest reference position written */
typedef struct { double pos, rate; int live, k; } clk;
static clk      wclk, cclk;
static double   wslot_t;            /* timeline position and value of the last reference sample */
static int      wslot_v;
static volatile int call_on, need_reset;
static volatile int64_t voice_at;   /* when the voice output last supplied a reference */
static ec_stats st;
static int slow_score, tripped;    /* capture thread only */
/* Session changes wait for a frame boundary. Neither audio callback waits. */
static pthread_mutex_t session = PTHREAD_MUTEX_INITIALIZER;
static unsigned long queued_n, queued_sum, queued_min, queued_max;   /* ms, per call */

static int64_t mono_samples(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * EC_RATE + t.tv_nsec / (1000000000L / EC_RATE);
}
int64_t (*ec_clock)(void) = mono_samples;
int64_t (*ec_cost_clock)(void) = mono_samples;

int ec_armed(void) { return state != NULL; }

int ec_start(const char *enable_path, const char *libname)
{
    int rate = EC_RATE, got = 0;
    if (state) return 0;
    if (enable_path && access(enable_path, F_OK) != 0) return -1;
    lib = dlopen(libname ? libname : "libspeexdsp.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        fprintf(stdout, "[echo] %s - cancellation unavailable, microphone unchanged\n", dlerror());
        return -1;
    }
    *(void **)&p_init    = dlsym(lib, "speex_echo_state_init");
    *(void **)&p_destroy = dlsym(lib, "speex_echo_state_destroy");
    *(void **)&p_reset   = dlsym(lib, "speex_echo_state_reset");
    *(void **)&p_cancel  = dlsym(lib, "speex_echo_cancellation");
    *(void **)&p_ctl     = dlsym(lib, "speex_echo_ctl");
    if (!p_init || !p_destroy || !p_reset || !p_cancel || !p_ctl) goto bad;
    state = p_init(EC_FRAME, EC_TAIL);
    if (!state) goto bad;
    if (p_ctl(state, SPEEX_ECHO_SET_SAMPLING_RATE, &rate) != 0 ||
        p_ctl(state, SPEEX_ECHO_GET_SAMPLING_RATE, &got) != 0 || got != EC_RATE) {
        p_destroy(state);
        state = NULL;
        goto bad;
    }
    fprintf(stdout, "[echo] call-only cancellation armed (%d ms tail)\n", EC_TAIL * 1000 / EC_RATE);
    return 0;
bad:
    fprintf(stdout, "[echo] unexpected SpeexDSP ABI - cancellation unavailable, microphone unchanged\n");
    dlclose(lib);
    lib = NULL;
    return -1;
}

void ec_stop(void)
{
    if (state) { p_destroy(state); state = NULL; }
    if (lib) { dlclose(lib); lib = NULL; }
    call_on = 0;
    memset(&wclk, 0, sizeof(wclk));
    memset(&cclk, 0, sizeof(cclk));
    wslot_t = 0;
    wslot_v = 0;
    ref_last = 0;
    voice_at = 0;
    slow_score = tripped = 0;
    need_reset = 0;
    memset(tag, 0, sizeof(tag));
    memset(&st, 0, sizeof(st));
}

int ec_call(int active)
{
    int changed;
    pthread_mutex_lock(&session);
    active = !!active;
    changed = active != call_on;
    if (active && !call_on) {                   /* a new call starts from a clean filter */
        need_reset = 1;
        memset(&st, 0, sizeof(st));
        memset(&wclk, 0, sizeof(wclk));
        memset(&cclk, 0, sizeof(cclk));
        memset(tag, 0, sizeof(tag));
        ref_last = voice_at = 0;
        slow_score = tripped = wslot_v = 0;
        wslot_t = 0;
        queued_n = queued_sum = queued_min = queued_max = 0;
    }
    call_on = active;
    pthread_mutex_unlock(&session);
    return changed;
}

/* Follow the measured position of a sound device on the monotonic timeline: a running
 * straight-line fit, so ALSA's delay jitter is averaged out (the filter cannot follow a
 * reference that wobbles) and a steady clock offset is learned as a rate.
 * Returns the position of the next sample; only a real discontinuity jumps. */
static double track(clk *c, double measured, unsigned n)
{
    double e = measured - c->pos, pos;
    if (!c->live || e > ERR_JUMP || e < -ERR_JUMP) {
        if (c->live) st.resyncs++;
        c->pos = measured;
        if (!c->live) { c->rate = 1.0; c->k = FIT_FIRST; }
        c->live = 1;
        e = 0;
    }
    if (c->k < FIT_LAST) c->k++;
    pos = c->pos + e * 2.0 * (2 * c->k - 1) / ((double)c->k * (c->k + 1));
    c->rate += e * 6.0 / ((double)c->k * (c->k + 1) * n);
    if (c->rate > 1 + RATE_MAX) c->rate = 1 + RATE_MAX;
    if (c->rate < 1 - RATE_MAX) c->rate = 1 - RATE_MAX;
    c->pos = pos + n * c->rate;
    return pos;
}

static void reference(const int16_t *pcm, unsigned n, unsigned channels, unsigned rate, long delay);

void ec_reference(const int16_t *pcm, unsigned n, unsigned channels, unsigned rate, long delay)
{
    if (pthread_mutex_trylock(&session)) return;
    if (state && call_on) {
        voice_at = ec_clock();
        reference(pcm, n, channels, rate, delay);
    }
    pthread_mutex_unlock(&session);
}

void ec_reference_main(const int16_t *pcm, unsigned n, unsigned channels, unsigned rate, long delay)
{
    if (pthread_mutex_trylock(&session)) return;
    if (state && call_on && (!voice_at || ec_clock() - voice_at >= REF_HOLD))
        reference(pcm, n, channels, rate, delay);
    pthread_mutex_unlock(&session);
}

static void reference(const int16_t *pcm, unsigned n, unsigned channels, unsigned rate, long delay)
{
    unsigned step, i, c, k, out;
    double pos, measured;
    if (!state || !call_on || (channels != 1 && channels != 2) || (rate != 16000 && rate != 48000)) return;
    step = rate / EC_RATE;
    out = n / step;
    if (!out) return;
    {
        unsigned long ms = delay > 0 ? (unsigned long)delay * 1000 / rate : 0;
        if (!queued_n || ms < queued_min) queued_min = ms;
        if (ms > queued_max) queued_max = ms;
        queued_sum += ms;
        queued_n++;
    }
    if (delay < (long)n) delay = (long)n;
    measured = (double)ec_clock() + (double)(delay - (long)n) / step;    /* when pcm[0] is heard */
    pos = track(&wclk, measured, out);
    for (i = 0; i < out; i++) {
        double t = pos + i * wclk.rate;
        int64_t slot_time;
        int sum = 0, v;
        for (k = 0; k < step; k++)
            for (c = 0; c < channels; c++) sum += pcm[(i * step + k) * channels + c];
        v = sum / (int)(step * channels);
        if (t <= wslot_t) continue;
        if (t - wslot_t > 4) { wslot_t = t - 1; wslot_v = v; }           /* after a gap */
        for (slot_time = (int64_t)wslot_t + 1; slot_time <= (int64_t)t; slot_time++) {
            double f = (slot_time - wslot_t) / (t - wslot_t);
            unsigned slot = (unsigned)(slot_time & (RING - 1));
            ring[slot] = (int16_t)(wslot_v + f * (v - wslot_v));
            __sync_synchronize();
            tag[slot] = slot_time + 1;
        }
        wslot_t = t;
        wslot_v = v;
    }
    ref_last = (int64_t)wslot_t;
}

static int ref_at(int64_t t, unsigned long *missing)
{
    unsigned slot = (unsigned)(t & (RING - 1));
    if (tag[slot] == t + 1) return ring[slot];
    if (missing) (*missing)++;
    return 0;
}

static int capture(int16_t *mic, unsigned n, long avail)
{
    int16_t ref[EC_FRAME], clean[EC_FRAME];
    double pos;
    int64_t began;
    unsigned i;
    if (!state || !call_on) { cclk.live = 0; return 0; }
    if (n != EC_FRAME) { st.bypassed++; cclk.live = 0; return 0; }
    if (need_reset) {
        need_reset = 0;
        p_reset(state);
        st.resets++;
        cclk.live = 0;
        slow_score = tripped = 0;
    }
    if (tripped) { st.bypassed++; return 0; }
    if (avail < 0) avail = 0;
    pos = track(&cclk, (double)ec_clock() - avail - (double)n, n);
    if (!ref_last || pos - ref_last > REF_HOLD) { st.bypassed++; st.no_ref++; return 0; }
    for (i = 0; i < EC_FRAME; i++) {
        double t = pos + EC_LEAD + i * cclk.rate;
        int64_t a = (int64_t)t;
        int v0 = ref_at(a, &st.missing), v1 = ref_at(a + 1, NULL);
        ref[i] = (int16_t)(v0 + (t - a) * (v1 - v0));
    }
    st.wanted += EC_FRAME;
    began = ec_cost_clock();
    p_cancel(state, mic, ref, clean);
    /* Falling behind would overrun the capture device and end the mic for the call. */
    if (ec_cost_clock() - began > EC_SLOW) slow_score += EC_TRIP;
    else if (slow_score > 0) slow_score--;
    if (slow_score > EC_TRIP * (EC_TRIP - 1)) {
        tripped = 1;
        st.trips++;
        fprintf(stdout, "[echo] cancelling is too slow - off for the rest of this call\n");
        fflush(stdout);
    }
    memcpy(mic, clean, sizeof(clean));
    st.frames++;
    return 1;
}

int ec_capture(int16_t *mic, unsigned n, long avail)
{
    int result;
    if (pthread_mutex_trylock(&session)) return 0;
    result = capture(mic, n, avail);
    pthread_mutex_unlock(&session);
    return result;
}

void ec_get_stats(ec_stats *out)
{
    pthread_mutex_lock(&session);
    *out = st;
    out->queued_min_ms = (int)queued_min;
    out->queued_avg_ms = queued_n ? (int)(queued_sum / queued_n) : 0;
    out->queued_max_ms = (int)queued_max;
    out->ref_ppm = wclk.live ? (int)((1.0 - wclk.rate) * 1e6) : 0;
    out->mic_ppm = cclk.live ? (int)((1.0 - cclk.rate) * 1e6) : 0;
    pthread_mutex_unlock(&session);
}
