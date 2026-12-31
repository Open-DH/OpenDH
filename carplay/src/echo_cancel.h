/*
 * echo_cancel.h - optional call-only acoustic echo cancellation for the CarPlay uplink,
 * using the SpeexDSP library the factory image already ships (libspeexdsp.so.1, loaded at
 * run time; nothing is linked or redistributed).
 *
 * OFF unless the owner creates the enable file. With it off, or with the library or the
 * reference missing, the microphone samples are passed through byte for byte.
 *
 * Reference: the 16 kHz mono samples actually written to the loudspeaker PCM, placed on the
 * CLOCK_MONOTONIC timeline from snd_pcm_delay(). Capture frames are placed on the same
 * timeline from snd_pcm_avail(). The two sound devices have their own clocks, so each side
 * tracks its rate against the monotonic clock and the reference is resampled to match.
 * Writers never block: a packet arriving while the other playback thread is writing is
 * dropped from the reference.
 */
#ifndef ECHO_CANCEL_H
#define ECHO_CANCEL_H

#include <stdint.h>

#define EC_RATE   16000
#define EC_FRAME  320          /* 20 ms, the microphone read size */
#define EC_TAIL   4096         /* 256 ms adaptive filter */
#ifndef EC_LEAD
#define EC_LEAD   640          /* reference leads the capture timeline by 40 ms. More lead
                                * tolerates a driver that overstates its delay (lead + 6 ms)
                                * but needs that much playback already written. */
#endif
#define EC_SLOW   (EC_FRAME / 2)   /* a 20 ms frame that takes 10 ms to cancel is slow */
#define EC_TRIP   10           /* this many slow frames close together: bypass the call */

typedef struct {
    unsigned long frames;      /* frames cancelled */
    unsigned long bypassed;    /* frames passed through while a call was active */
    unsigned long no_ref;      /* of those, because there was no recent reference */
    unsigned long resyncs;     /* timeline jumps (route change, xrun, new call) */
    int ref_ppm, mic_ppm;      /* estimated playback and capture clock offsets */
    unsigned long resets;      /* filter resets */
    /* The last (or current) call: how much of the reference was not there when needed, and
     * the playback delay the driver reported after each write (ms of audio queued). */
    unsigned long missing, wanted;            /* reference samples */
    int queued_min_ms, queued_avg_ms, queued_max_ms;
    unsigned long trips;       /* calls bypassed because cancelling was too slow */
} ec_stats;

/* Load the library if `enable_path` exists (NULL = always try). 0 = armed. */
int  ec_start(const char *enable_path, const char *libname);
void ec_stop(void);
int  ec_armed(void);

/* Session thread: a phone call started (1) or ended (0). */
int ec_call(int active); /* 1 only for a transition. All stats are per call. */

/* Playback thread, after snd_pcm_writei(): `n` samples were just accepted and `delay`
 * samples (snd_pcm_delay, including these n) are queued ahead of the speaker.
 * channels 1 or 2; rate 16000 or 48000 (other rates are ignored). */
void ec_reference(const int16_t *pcm, unsigned n, unsigned channels, unsigned rate, long delay);

/* The same for the main output. Ignored while the voice output is supplying the
 * reference: in car-microphone mode the main output is muted during a call. */
void ec_reference_main(const int16_t *pcm, unsigned n, unsigned channels, unsigned rate, long delay);

/* Capture thread: `n` samples just read, `avail` still unread in the capture buffer.
 * Edits mic[] in place only when armed, in a call and a reference is present.
 * Returns 1 if it did, 0 if mic[] is untouched. */
int ec_capture(int16_t *mic, unsigned n, long avail);

void ec_get_stats(ec_stats *out);

/* Test seams: replace the monotonic clock (samples at EC_RATE), and the one that times
 * the canceller. */
extern int64_t (*ec_clock)(void);
extern int64_t (*ec_cost_clock)(void);

#endif
