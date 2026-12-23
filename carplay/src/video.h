/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* video.h — Genesis CarPlay video sink (factory GStreamer 0.10 HW decode). */
#ifndef GENESIS_VIDEO_H
#define GENESIS_VIDEO_H

#include <X11/Xlib.h>
#include <stdio.h>

/*
 * Called (on the session thread, which is the main thread) the first time a
 * decodable stream boundary is seen. It returns the prepared window XID. Visibility is owned by
 * the frontend UI loop after video becomes ready. Returning 0 means "cannot show video".
 */
typedef Window (*video_window_fn)(void *user);

/* Arm the video path. Nothing is displayed until a clean stream (SPS) arrives,
 * so the factory UI remains visible while waiting for the phone. */
int  video_start(video_window_fn window_fn, void *user);

/* Queue one H.264 access unit (Annex-B). Never blocks; drops if the queue is full. */
void video_push(const unsigned char *h264, unsigned int len);

void video_stop(void);
void video_pause(void);
void video_resume(void);
int  video_paused(void);
double video_last_frame_age(void);
unsigned long video_dropped_paused(void);
/* Re-acquire from the next SPS (used when the CPC200 stream restarts). */
void video_reset_stream(void);

/* stats */
unsigned long video_frames(void);
unsigned long video_bytes(void);
unsigned long video_dropped(void);
unsigned long video_skipped(void);
/* NAL type histogram (5=IDR, 7=SPS, 8=PPS, 1=non-IDR slice) */
unsigned long video_nal_count(int type);
Window        video_window(void);
int           video_alive(void);
int  video_boundary_wait(void);
/* 1 once the gst pipeline reports PLAYING (i.e. it has codec data and is rendering) */
int           video_playing(void);
/* On-disk fault snapshots: lifecycle internals and recent pipe failures. */
unsigned long video_pipe_write_failures(void);
void          video_snapshot(FILE *out);
void          video_bound_log(void); /* interval cap preserves pipeline state prefix */

#endif /* GENESIS_VIDEO_H */
