/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * voice_out.h — play the CarPlay voice downlink (Siri, calls: 16 kHz mono) on the factory
 * voice/TTS output while a MICOM mixing channel is open.
 *
 * Measured in the car: with mixing channel 1, 2 or 8 open, CarPlay voice written to the
 * main output (hw:0,1, amp main channel 0x41) is inaudible, and without mixing the same
 * voice is audible. Inferred: the mixing channel carries hw:0,0 and not the main channel,
 * because the sound configuration of a newer factory software version sends every mixed
 * source (voice prompts, navigation speech) to hw:0,0.
 * This module opens plughw:0,0 only while wanted and closes it afterwards; callers never
 * block (queue, worker thread).
 */
#ifndef VOICE_OUT_H
#define VOICE_OUT_H
#include <stdint.h>

#ifndef VOICE_OUT_DEVICE
#define VOICE_OUT_DEVICE "plughw:0,0"
#endif

/* Start the worker. Nothing is opened until voice_out_want(1). */
int  voice_out_start(const char *device);
/* Open (1) / drain and close (0) the voice output. Non-blocking. */
void voice_out_want(int on);
/* Queue one 16 kHz mono S16LE packet. 0 = queued for the voice output, -1 = the voice
 * output is not open (the caller plays it on the main output as before). */
int  voice_out_push(const void *pcm, unsigned len);
/* Close and join. */
void voice_out_stop(void);
int  voice_out_is_open(void);
unsigned long voice_out_written(void);   /* frames written to ALSA */
unsigned long voice_out_dropped(void);   /* packets discarded (queue full / closing) */
unsigned long voice_out_xruns(void);
/* Set before voice_out_start() to see what reaches the speaker (echo reference). */
extern void (*voice_written_tap)(const int16_t *pcm, unsigned frames, unsigned channels, unsigned rate, long delay);

#endif
