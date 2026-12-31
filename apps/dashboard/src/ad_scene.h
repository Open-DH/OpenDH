/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ad_scene.h — the animated Apps launcher scene (GPU path).
 *
 * Layout, artwork and motion live here; ao_drive.c keeps the applet launch
 * contract, input and supervision.  The X11 renderer (ad_ui.c) stays as the
 * fallback when EGL cannot start.
 */
#ifndef AO_DRIVE_SCENE_H
#define AO_DRIVE_SCENE_H

#include "ad.h"

typedef struct ADScene ADScene;

ADScene *ad_scene_new(ADGfx *g, int calm);
void ad_scene_free(ADScene *s);

/* (Re)build the per-applet artwork.  Call after the applet scan. */
void ad_scene_bind(ADScene *s, const ADApplet *ap, int n);

/* Motion triggers */
void ad_scene_intro(ADScene *s, long long now_ms);
void ad_scene_press(ADScene *s, int idx, int down);
void ad_scene_launch(ADScene *s, int idx, long long now_ms);
int  ad_scene_launch_done(const ADScene *s, long long now_ms);
void ad_scene_cancel_launch(ADScene *s);

/* Draw one frame.  Returns the number of milliseconds until the scene next
 * needs a frame (0 = as soon as possible, -1 = idle until something changes). */
int  ad_scene_frame(ADScene *s, const ADUi *ui, const ADApplet *ap, int n,
                    long long now_ms);
int  ad_scene_shot(ADScene *s, const char *path);
long long ad_scene_frames(const ADScene *s);

/* Card rectangles in panel coordinates (shared with touch hit-testing). */
int  ad_scene_layout(int n, ADRect *tiles, int *cols);

#endif
