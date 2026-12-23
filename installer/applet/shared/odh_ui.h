/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * odh_ui.h - App Kit UI layer for new apps (M6): kit names for the GL types, the
 * OpenDH design tokens, the front-area layout and a frame pacer.
 *
 * Header-only. Include it instead of odh_gl.h in a new app:
 *
 *   odh_gl gl;                                    // ADGl
 *   if (adgl_init(&gl, dpy, scr, win, ODH_UI_W, ODH_UI_H) == 0) ... GPU path ...
 *   odh_frame fr; odh_frame_init(&fr, "hello", stdout, 30);
 *   for (;;) { ...draw...; adgl_swap(&gl); odh_frame_tick(&fr); }
 *
 * Tokens are the AO Drive design tokens:
 * charcoal/graphite base, amber primary, blue secondary. They are copies, kept equal
 * by the App Kit tests, so AO Drive's binary does not depend on this header.
 */
#ifndef ODH_UI_H_INCLUDED
#define ODH_UI_H_INCLUDED

#include <stdio.h>
#include <time.h>
#include "odh_gl.h"
#include "odh_platform.h"

typedef ADGl     odh_gl;
typedef ADTex    odh_tex;
typedef ADTarget odh_target;
typedef ADRGB    odh_rgb;

/* ---- layout (panel pixels). The OSD strip covers y < ODH_UI_OSD_H; put nothing
 *      that matters there. */
#define ODH_UI_W       ODH_DISPLAY_PANEL_W
#define ODH_UI_H       ODH_DISPLAY_PANEL_H
#define ODH_UI_OSD_H   ODH_DISPLAY_OSD_H
#define ODH_UI_TITLE_H 96
#define ODH_UI_MARGIN  44
#define ODH_UI_FOOT_H  68
#define ODH_UI_GAP     22
#define ODH_UI_RADIUS  20

/* ---- palette (OpenDH brand; equal to AD_CLR_* in ad.h) */
#define ODH_RGB(r, g, b) ((odh_rgb){(r), (g), (b)})
#define ODH_UI_BG          ODH_RGB(0x0B, 0x0F, 0x14)
#define ODH_UI_BG_HI       ODH_RGB(0x14, 0x1A, 0x22)
#define ODH_UI_CARD        ODH_RGB(0x1F, 0x26, 0x2F)
#define ODH_UI_CARD_HI     ODH_RGB(0x28, 0x31, 0x3C)
#define ODH_UI_BORDER      ODH_RGB(0x33, 0x3D, 0x49)
#define ODH_UI_ACCENT      ODH_RGB(0xEB, 0x82, 0x03)
#define ODH_UI_ACCENT_HI   ODH_RGB(0xFD, 0xA8, 0x1C)
#define ODH_UI_SECONDARY   ODH_RGB(0x33, 0xA4, 0xF6)
#define ODH_UI_TEXT        ODH_RGB(0xF2, 0xF4, 0xF6)
#define ODH_UI_TEXT_DIM    ODH_RGB(0x9A, 0xA4, 0xAF)
#define ODH_UI_TEXT_FAINT  ODH_RGB(0x63, 0x6D, 0x78)

/* Factory fonts (fontconfig families on the HU). */
#define ODH_UI_FONT_BOLD    "NewHDB"
#define ODH_UI_FONT_REGULAR "NewHDR"

static inline float odh_ui_f(unsigned char c) { return c / 255.0f; }
/* 0xRRGGBB for Xlib fallback drawing on the 24-bit root visual. */
static inline unsigned long odh_ui_pixel(odh_rgb c)
{
    return ((unsigned long)c.r << 16) | ((unsigned long)c.g << 8) | c.b;
}

/* ---- frame pacer: sleeps to a target rate when the swap does not block (no vsync,
 *      offscreen, Xlib fallback) and logs fps/jank every 10 s like the screensavers.
 *      With swap interval 1 on the SGX535 the swap already paces; the sleep is then 0. */
typedef struct {
    const char *name;
    FILE *log;
    double period, next, window_start, worst, last;
    int frames, jank;
} odh_frame;

static inline double odh_ui_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static inline void odh_frame_init(odh_frame *f, const char *name, FILE *log, int fps)
{
    f->name = name;
    f->log = log;
    f->period = fps > 0 ? 1.0 / fps : 0.0;
    f->last = f->window_start = f->next = odh_ui_now();
    f->worst = 0;
    f->frames = f->jank = 0;
}

/* Call once per presented frame. Returns the frame time in seconds. */
static inline double odh_frame_tick(odh_frame *f)
{
    double now = odh_ui_now(), dt = now - f->last;
    if (f->period > 0) {
        f->next += f->period;
        if (f->next > now) {
            double s = f->next - now;
            struct timespec ts;
            ts.tv_sec = (time_t)s;
            ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
            nanosleep(&ts, NULL);
            now = odh_ui_now();
        } else if (now - f->next > 4 * f->period) {
            f->next = now;                          /* fell far behind: do not sprint */
        }
        dt = now - f->last;
    }
    f->last = now;
    f->frames++;
    if (dt > f->worst) f->worst = dt;
    if (f->period > 0 && dt > 1.5 * f->period) f->jank++;
    if (now - f->window_start >= 10.0) {
        if (f->log)
            fprintf(f->log, "[odh] %s fps=%.1f jank=%d worst=%.1fms\n", f->name,
                    f->frames / (now - f->window_start), f->jank, f->worst * 1000.0);
        if (f->log) fflush(f->log);
        f->window_start = now;
        f->frames = f->jank = 0;
        f->worst = 0;
    }
    return dt;
}

#endif
