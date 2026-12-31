/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* canvas.c - see canvas.h. */
#include <math.h>
#include "canvas.h"

static inline void blend(uint32_t *d, uint32_t s, int a)
{
    uint32_t p, rb, g;
    if (a <= 0) return;
    if (a >= 255) { *d = s; return; }
    p = *d;
    rb = (((s & 0xff00ff) * (uint32_t)a + (p & 0xff00ff) * (uint32_t)(255 - a) + 0x800080) >> 8) & 0xff00ff;
    g = (((s & 0x00ff00) * (uint32_t)a + (p & 0x00ff00) * (uint32_t)(255 - a) + 0x008000) >> 8) & 0x00ff00;
    *d = rb | g;
}

static uint32_t mix(uint32_t a, uint32_t b, int i, int n)
{
    int r, g, bl;
    if (n <= 1) return a;
    r = (int)((a >> 16) & 255) + ((int)((b >> 16) & 255) - (int)((a >> 16) & 255)) * i / (n - 1);
    g = (int)((a >> 8) & 255) + ((int)((b >> 8) & 255) - (int)((a >> 8) & 255)) * i / (n - 1);
    bl = (int)(a & 255) + ((int)(b & 255) - (int)(a & 255)) * i / (n - 1);
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

static int clip(const cv *c, int *x0, int *y0, int *x1, int *y1)
{
    if (*x0 < 0) *x0 = 0;
    if (*y0 < 0) *y0 = 0;
    if (*x1 > c->w) *x1 = c->w;
    if (*y1 > c->h) *y1 = c->h;
    return *x0 < *x1 && *y0 < *y1;
}

void cv_rect(cv *c, int x, int y, int w, int h, uint32_t rgb, int alpha)
{
    int x0 = x, y0 = y, x1 = x + w, y1 = y + h, i, j;
    if (!clip(c, &x0, &y0, &x1, &y1)) return;
    for (j = y0; j < y1; j++) {
        uint32_t *row = c->px + j * c->w;
        for (i = x0; i < x1; i++) blend(row + i, rgb, alpha);
    }
}

void cv_vgrad(cv *c, int x, int y, int w, int h, uint32_t top, uint32_t bottom)
{
    int j;
    for (j = 0; j < h; j++) cv_rect(c, x, y + j, w, 1, mix(top, bottom, j, h), 255);
}

/* Signed distance from a pixel centre to the rounded rectangle (negative inside). */
static float sdf(float px, float py, int x, int y, int w, int h, int r)
{
    float hx = w / 2.0f, hy = h / 2.0f;
    float qx = fabsf(px - (x + hx)) - (hx - r), qy = fabsf(py - (y + hy)) - (hy - r);
    float ax = qx > 0 ? qx : 0, ay = qy > 0 ? qy : 0;
    float inside = qx > qy ? qx : qy;
    return sqrtf(ax * ax + ay * ay) + (inside < 0 ? inside : 0) - r;
}

static int cover(float d)
{
    if (d <= -0.5f) return 255;
    if (d >= 0.5f) return 0;
    return (int)((0.5f - d) * 255.0f);
}

void cv_round(cv *c, int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom, int alpha)
{
    int x0 = x, y0 = y, x1 = x + w, y1 = y + h, i, j;
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (!clip(c, &x0, &y0, &x1, &y1)) return;
    for (j = y0; j < y1; j++) {
        uint32_t *row = c->px + j * c->w;
        uint32_t col = mix(top, bottom, j - y, h);
        int corner = j < y + r || j >= y + h - r;
        for (i = x0; i < x1; i++) {
            int a = alpha;
            if (corner && (i < x + r || i >= x + w - r))
                a = alpha * cover(sdf(i + 0.5f, j + 0.5f, x, y, w, h, r)) / 255;
            blend(row + i, col, a);
        }
    }
}

void cv_ring(cv *c, int x, int y, int w, int h, int r, int t, uint32_t rgb, int alpha)
{
    int x0 = x, y0 = y, x1 = x + w, y1 = y + h, i, j, edge;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    edge = (r > t ? r : t) + 1;
    if (!clip(c, &x0, &y0, &x1, &y1)) return;
    for (j = y0; j < y1; j++) {
        uint32_t *row = c->px + j * c->w;
        int band = j < y + edge || j >= y + h - edge;
        for (i = x0; i < x1; i++) {
            float d;
            int a;
            if (!band && i >= x + edge && i < x + w - edge) { i = x + w - edge - 1; continue; }
            d = sdf(i + 0.5f, j + 0.5f, x, y, w, h, r);
            a = cover(d) - cover(d + t);
            if (a > 0) blend(row + i, rgb, alpha * a / 255);
        }
    }
}

void cv_glow(cv *c, int x, int y, int w, int h, int r, int spread, uint32_t rgb, int alpha)
{
    int x0 = x - spread, y0 = y - spread, x1 = x + w + spread, y1 = y + h + spread, i, j;
    if (spread <= 0 || !clip(c, &x0, &y0, &x1, &y1)) return;
    for (j = y0; j < y1; j++) {
        uint32_t *row = c->px + j * c->w;
        int inner = j >= y + r && j < y + h - r;
        for (i = x0; i < x1; i++) {
            float d, f;
            if (inner && i >= x && i < x + w) { i = x + w - 1; continue; }
            d = sdf(i + 0.5f, j + 0.5f, x, y, w, h, r);
            if (d <= 0 || d >= spread) continue;
            f = 1.0f - d / spread;
            blend(row + i, rgb, (int)(alpha * f * f));
        }
    }
}

void cv_light(cv *c, int cx, int cy, int radius, uint32_t rgb, int alpha)
{
    int x0 = cx - radius, y0 = cy - radius, x1 = cx + radius, y1 = cy + radius, i, j;
    float inv;
    if (radius <= 0 || !clip(c, &x0, &y0, &x1, &y1)) return;
    inv = 1.0f / ((float)radius * radius);
    for (j = y0; j < y1; j++) {
        uint32_t *row = c->px + j * c->w;
        for (i = x0; i < x1; i++) {
            float f = 1.0f - ((float)(i - cx) * (i - cx) + (float)(j - cy) * (j - cy)) * inv;
            if (f > 0) blend(row + i, rgb, (int)(alpha * f * f + ((i ^ j) & 1) * 0.5f));
        }
    }
}

void cv_mask(cv *c, int x, int y, const unsigned char *a, int w, int h, uint32_t rgb, int alpha)
{
    int x0 = x, y0 = y, x1 = x + w, y1 = y + h, i, j;
    if (!a || !clip(c, &x0, &y0, &x1, &y1)) return;
    for (j = y0; j < y1; j++) {
        uint32_t *row = c->px + j * c->w;
        const unsigned char *m = a + (j - y) * w - x;
        for (i = x0; i < x1; i++)
            if (m[i]) blend(row + i, rgb, m[i] * alpha / 255);
    }
}

void cv_image(cv *c, int x, int y, int w, int h, const cv_art *art, int alpha)
{
    int x0 = x, y0 = y, x1 = x + w, y1 = y + h, i, j;
    if (!art || w <= 0 || h <= 0 || !clip(c, &x0, &y0, &x1, &y1)) return;
    for (j = y0; j < y1; j++) {
        uint32_t *row = c->px + j * c->w;
        int sy0 = (j - y) * art->h / h, sy1 = (j - y + 1) * art->h / h;
        if (sy1 <= sy0) sy1 = sy0 + 1;
        for (i = x0; i < x1; i++) {
            int sx0 = (i - x) * art->w / w, sx1 = (i - x + 1) * art->w / w, u, v;
            unsigned r = 0, g = 0, b = 0, a = 0, n = 0;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            for (v = sy0; v < sy1; v++)
                for (u = sx0; u < sx1; u++) {
                    const unsigned char *s = art->rgba + 4 * (v * art->w + u);
                    r += s[0] * s[3]; g += s[1] * s[3]; b += s[2] * s[3]; a += s[3]; n++;
                }
            if (!a) continue;
            blend(row + i, ((r / a) << 16) | ((g / a) << 8) | (b / a), (int)(a / n) * alpha / 255);
        }
    }
}
