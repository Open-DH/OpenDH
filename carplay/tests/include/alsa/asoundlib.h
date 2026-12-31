/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Test-only stand-in for <alsa/asoundlib.h>. See ../README.md. */
#ifndef TEST_ASOUNDLIB_H
#define TEST_ASOUNDLIB_H
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct test_snd_pcm snd_pcm_t;
typedef struct test_snd_pcm_hw_params snd_pcm_hw_params_t;
typedef unsigned long snd_pcm_uframes_t;
typedef long snd_pcm_sframes_t;
typedef enum { SND_PCM_STREAM_PLAYBACK = 0, SND_PCM_STREAM_CAPTURE } snd_pcm_stream_t;
typedef enum { SND_PCM_ACCESS_RW_INTERLEAVED = 3 } snd_pcm_access_t;
typedef enum { SND_PCM_FORMAT_S16_LE = 2 } snd_pcm_format_t;
#define SND_PCM_NONBLOCK 1

const char *snd_strerror(int err);
int snd_pcm_open(snd_pcm_t **pcm, const char *name, snd_pcm_stream_t stream, int mode);
int snd_pcm_close(snd_pcm_t *pcm);
int snd_pcm_prepare(snd_pcm_t *pcm);
int snd_pcm_drop(snd_pcm_t *pcm);
int snd_pcm_drain(snd_pcm_t *pcm);
int snd_pcm_delay(snd_pcm_t *pcm, snd_pcm_sframes_t *frames);
snd_pcm_sframes_t snd_pcm_avail_update(snd_pcm_t *pcm);
int snd_pcm_recover(snd_pcm_t *pcm, int err, int silent);
snd_pcm_sframes_t snd_pcm_readi(snd_pcm_t *pcm, void *buf, snd_pcm_uframes_t frames);
snd_pcm_sframes_t snd_pcm_writei(snd_pcm_t *pcm, const void *buf, snd_pcm_uframes_t frames);
int snd_pcm_set_params(snd_pcm_t *pcm, snd_pcm_format_t format, snd_pcm_access_t access,
                       unsigned int channels, unsigned int rate, int soft_resample,
                       unsigned int latency);

size_t snd_pcm_hw_params_sizeof(void);
#define snd_pcm_hw_params_alloca(p) \
    do { *(p) = (snd_pcm_hw_params_t *)alloca(snd_pcm_hw_params_sizeof()); \
         memset(*(p), 0, snd_pcm_hw_params_sizeof()); } while (0)
int snd_pcm_hw_params_malloc(snd_pcm_hw_params_t **p);
void snd_pcm_hw_params_free(snd_pcm_hw_params_t *p);
int snd_pcm_hw_params_any(snd_pcm_t *pcm, snd_pcm_hw_params_t *p);
int snd_pcm_hw_params_current(snd_pcm_t *pcm, snd_pcm_hw_params_t *p);
int snd_pcm_hw_params(snd_pcm_t *pcm, snd_pcm_hw_params_t *p);
int snd_pcm_hw_params_set_access(snd_pcm_t *pcm, snd_pcm_hw_params_t *p, snd_pcm_access_t v);
int snd_pcm_hw_params_set_format(snd_pcm_t *pcm, snd_pcm_hw_params_t *p, snd_pcm_format_t v);
int snd_pcm_hw_params_set_channels(snd_pcm_t *pcm, snd_pcm_hw_params_t *p, unsigned int v);
int snd_pcm_hw_params_set_rate_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *p, unsigned int *v, int *dir);
int snd_pcm_hw_params_set_period_size_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *p,
                                           snd_pcm_uframes_t *v, int *dir);
int snd_pcm_hw_params_get_access(const snd_pcm_hw_params_t *p, snd_pcm_access_t *v);
int snd_pcm_hw_params_get_format(const snd_pcm_hw_params_t *p, snd_pcm_format_t *v);
int snd_pcm_hw_params_get_channels(const snd_pcm_hw_params_t *p, unsigned int *v);
int snd_pcm_hw_params_get_channels_min(const snd_pcm_hw_params_t *p, unsigned int *v);
int snd_pcm_hw_params_get_channels_max(const snd_pcm_hw_params_t *p, unsigned int *v);
int snd_pcm_hw_params_get_rate(const snd_pcm_hw_params_t *p, unsigned int *v, int *dir);
int snd_pcm_hw_params_get_rate_min(const snd_pcm_hw_params_t *p, unsigned int *v, int *dir);
int snd_pcm_hw_params_get_rate_max(const snd_pcm_hw_params_t *p, unsigned int *v, int *dir);
int snd_pcm_hw_params_get_period_size(const snd_pcm_hw_params_t *p, snd_pcm_uframes_t *v, int *dir);
int snd_pcm_hw_params_get_buffer_size(const snd_pcm_hw_params_t *p, snd_pcm_uframes_t *v);
#endif
