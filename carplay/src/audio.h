/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* audio.h — Genesis CarPlay media audio sink (factory ALSA). */
#ifndef GENESIS_AUDIO_H
#define GENESIS_AUDIO_H
#include <stdint.h>

/* device e.g. "main_cp"; rate 48000, channels 2 (measured CPC200 media format) */
int  audio_start(const char *device, unsigned rate, unsigned channels);
/* Queue PCM S16LE (interleaved). Never blocks. */
void audio_push(const unsigned char *pcm, unsigned int len);

/* Queue a dongle audio packet, converting from whatever format the adapter chose.
 * decode_type: 2=44.1k stereo, 3=8k mono, 4=48k stereo, 5=16k mono. Media arrives
 * as 4; Siri/call voice arrives as 5, which MUST be converted or it plays at the
 * wrong pitch. Never blocks. */
void audio_push_format(const unsigned char *pcm, unsigned int len,
                       unsigned decode_type, float volume);

/* Before audio_start(): 1 = the two functions below work, 0 (default) = they do nothing. */
void audio_nav_enable(int on);
/* Queue a navigation prompt or notification sound: mixed over the media, not queued behind it. */
void audio_push_nav(const unsigned char *pcm, unsigned int len, unsigned decode_type);
/* The adapter's volume message for the media stream: 0.1 = low, 1.0 (or 0) = normal, reached in
 * `seconds`. Returns to normal by itself when no prompt follows. */
void audio_duck(float volume, float seconds);

void audio_stop(void);

/* Software output gain (1.0 = unity). Used only when the factory amplifier does
 * not itself scale the selected input. */
void          audio_set_gain(float gain);
float         audio_get_gain(void);

unsigned long audio_chunks(void);
unsigned long audio_bytes(void);
unsigned long audio_underruns(void);
unsigned long audio_converted(void);
unsigned long audio_nav_bytes(void);
unsigned long audio_ducks(void);
int           audio_active(void);

extern void (*audio_written_tap)(const int16_t *pcm, unsigned frames, unsigned channels, unsigned rate, long delay);

#endif /* GENESIS_AUDIO_H */
