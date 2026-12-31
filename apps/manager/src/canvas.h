/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * canvas.h - a small software renderer: one opaque 32-bit frame with anti-aliased
 * rounded shapes, gradients, glows, icons and text masks. The Manager redraws only
 * when something changes, so no GPU is needed and QEMU and the car draw the same
 * pixels.
 */
#ifndef ODH_MANAGER_CANVAS_H
#define ODH_MANAGER_CANVAS_H

#include <stdint.h>

typedef struct {
    uint32_t *px;          /* 0x00RRGGBB */
    int w, h;
} cv;

typedef struct { const char *name; int w, h; const unsigned char *rgba; } cv_art;

void cv_rect(cv *c, int x, int y, int w, int h, uint32_t rgb, int alpha);
void cv_vgrad(cv *c, int x, int y, int w, int h, uint32_t top, uint32_t bottom);
/* Rounded rectangle, vertical gradient, alpha 0..255. */
void cv_round(cv *c, int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom, int alpha);
/* Outline of thickness t just inside the rounded rectangle. */
void cv_ring(cv *c, int x, int y, int w, int h, int r, int t, uint32_t rgb, int alpha);
/* Soft halo outside the rounded rectangle. */
void cv_glow(cv *c, int x, int y, int w, int h, int r, int spread, uint32_t rgb, int alpha);
/* Soft radial light centred at (cx,cy). */
void cv_light(cv *c, int cx, int cy, int radius, uint32_t rgb, int alpha);
/* Coverage mask (8-bit) in one colour. */
void cv_mask(cv *c, int x, int y, const unsigned char *a, int w, int h, uint32_t rgb, int alpha);
/* Straight-alpha RGBA artwork scaled (area average) into w x h. */
void cv_image(cv *c, int x, int y, int w, int h, const cv_art *art, int alpha);

#endif
