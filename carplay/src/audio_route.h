/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * audio_route.h — select the factory amplifier's audio input for CarPlay.
 *
 * The Genesis amplifier does NOT follow ALSA. Its input is chosen by the MICOM,
 * requested over the session bus:
 *
 *   dest      com.lge.car.micom
 *   path      /
 *   interface com.lge.car.micom.audioif
 *   member    ProcessAudioControlMessage
 *   signature iii  ->  (0x0110 main-channel control, channel, muteMode)
 *
 * channel 0x41 = front iPod SPDIF — the input fed by ALSA hw:0,1, which is what
 * our CarPlay PCM is mixed into.  The MICOM acknowledges by emitting
 * LgeDBus_AudioMainCHCtrl (array of bytes: channel, muteMode) on
 * com.lge.car.micom /SysInfo / com.lge.car.micom.sysinfo.
 *
 * Audible on the development car (USA, 2015 Premium DIS). Other regions are untested:
 * see docs/AUDIO.md.
 *
 * This module shells out to the HU's own `dbus-send` / `dbus-monitor`, because the
 * target rootfs ships no libdbus development headers.
 */
#ifndef GENESIS_AUDIO_ROUTE_H
#define GENESIS_AUDIO_ROUTE_H

#define AUDIO_ROUTE_IPOD_SPDIF 0x41   /* front iPod SPDIF (feeds hw:0,1) */

/* Start the channel-signal monitor. Returns 0 on success. */
int  audio_route_init(void);

/*
 * Ask the MICOM to select `channel` and wait up to `timeout_ms` for the
 * acknowledgement signal to report it. Returns 0 if acknowledged, -1 otherwise.
 * Remember the previously observed channel as the restore target.
 */
int  audio_route_acquire(int channel, int timeout_ms);

/* Restore the previously observed channel (no-op if none was observed). */
int  audio_route_release(void);

void audio_route_shutdown(void);

/* Last channel value seen on the MICOM signal, or -1 if none seen yet. */
int  audio_route_current(void);

/* What we will restore to, or -1. */
int  audio_route_baseline(void);

/* --native-source: coherent last factory-channel observation. */
void audio_route_factory_observation(int *channel, unsigned long *seq);
/* Relinquish bookkeeping WITHOUT writing the amp after a factory takeover. */
void audio_route_forget(void);
int audio_route_monitor_alive(void);
/* Report each LgeDBus_AudioMixCHCtrl [channel, on] reply seen on the bus. */
void audio_route_set_mix_hook(void (*hook)(int channel, int on));

#endif /* GENESIS_AUDIO_ROUTE_H */
