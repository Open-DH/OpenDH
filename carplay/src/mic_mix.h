/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * mic_mix.h — share the factory MICOM mixing channel with the factory while CarPlay voice
 * needs the car microphone.
 *
 * Measured in the car (USA unit): with the factory's own
 * ProcessAudioControlMessage(0x0112, 1, 1) the hw:1,0,3 left lane carries the car
 * mic; with (0x0112, 1, 0) it is static. Factory voice recognition opens a
 * mixing channel for each voice session and close it afterwards; this does the same.
 *
 * The only write is that one factory message, sent with the HU's own dbus-send on
 * the session bus. A worker thread does the sending, so callers never block. Each
 * transition needs the MICOM acknowledgement LgeDBus_AudioMixCHCtrl [ch, on], which
 * audio_route's existing monitor reports through mic_mix_on_ack().
 *
 * The MICOM keeps one voice channel at a time and tells nobody when a request
 * for another one drops ours, so every acknowledgement on the bus is used to follow who
 * holds the microphone. docs/AUDIO.md has the rules and the evidence for them.
 */
#ifndef GENESIS_MIC_MIX_H
#define GENESIS_MIC_MIX_H

/* Channel to open (1 = the factory's voice recognition, measured in the car). <0 disables. */
void mic_mix_configure(int channel);
/* Start the worker. If a previous run left the channel open (marker file), close it. */
int  mic_mix_start(int (*ack_source_alive)(void));
/* Non-blocking; the latest request wins. */
void mic_mix_want(int on);
/* Close the channel if it is ours (bounded), then stop the worker. */
void mic_mix_stop(void);
/* MICOM acknowledgement seen on the bus (any sender: ours or the factory's). */
void mic_mix_on_ack(int channel, int on);

int  mic_mix_channel(void);
int  mic_mix_applied(void);          /* 0 off, 1 on, -1 unknown */
int  mic_mix_factory_owner(void);    /* factory channel that has the voice path, -1 none */
/* 1 when closing this channel leaves the main (music) input muted, so the main source has
 * to be selected again. Navigation channels never mute it. */
int  mic_mix_close_mutes_main(int channel);
unsigned long mic_mix_sends(void);
unsigned long mic_mix_acks(void);
unsigned long mic_mix_failures(void);
unsigned long mic_mix_reopens(void);

#endif /* GENESIS_MIC_MIX_H */
