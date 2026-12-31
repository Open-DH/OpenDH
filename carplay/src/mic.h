/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
#ifndef GENESIS_MIC_H
#define GENESIS_MIC_H
#include <stdint.h>

typedef struct cpc_session cpc_session;
/* Arm two lifetime workers. ALSA opens only on voice demand. Capture never
 * waits for USB. Mono output is DC filtered, explicitly amplified and limited.
 * Standard PCM prepare may recover at most three overruns in a rolling second;
 * no blocking recover/resume, GPIO/MICOM or codec register API is used.
 * Kernel-stuck setup/free and the existing USB timeout remain platform limits. */
/* Set before mic_start() to edit each 20 ms packet (16 kHz mono) before gain.
 * Returns 1 if it changed pcm[]. `avail` = frames captured after this packet. */
extern int (*mic_capture_tap)(int16_t *pcm, unsigned n, long avail);
int mic_start(const char *device, cpc_session *s);
void mic_stop(void);
void mic_set_session(cpc_session *s); /* quiesce sender before session destruction */
void mic_set_active(int on);
int mic_is_active(void);
int mic_opened(void);
void mic_set_gain(float gain); /* 0..128; explicit CLI, default 1 */
void mic_set_format(unsigned rate, unsigned ch); /* only 16k, 1/2ch, before start */
unsigned long mic_frames(void);
unsigned long mic_bytes(void); /* mono PCM bytes captured, not raw stereo bytes */
unsigned long mic_sent(void);
unsigned mic_peak(void); /* RAW selected-lane peak, before gain; never hides low input */
#endif
