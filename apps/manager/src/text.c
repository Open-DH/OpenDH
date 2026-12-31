/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* text.c - see text.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <X11/Xutil.h>
#include <X11/Xft/Xft.h>
#include "model.h"
#include "text.h"

/* Exported by libXft; missing from the declaration-only header. */
void XftDrawStringUtf8(XftDraw *d, const XftColor *c, XftFont *f, int x, int y,
                       const FcChar8 *s, int len);
void XftTextExtentsUtf8(Display *d, XftFont *f, const FcChar8 *s, int len, XGlyphInfo *e);

static const struct { const char *family; int px; } STYLE[T_STYLES] = {
    { "NewHDB", 46 }, { "NewHDB", 40 }, { "NewHDB", 32 }, { "NewHDB", 28 },
    { "NewHDR", 26 }, { "NewHDB", 26 }, { "NewHDR", 22 }, { "NewHDB", 20 },
};

#define CACHE 192
typedef struct {
    text_style style;
    char str[200];
    unsigned char *a;
    int w, h, ox, adv;
    unsigned long used;
} mask;

static Display *DPY;
static int SCREEN;
static XftFont *FONT[T_STYLES];
static mask cache[CACHE];
static unsigned long tick;

int text_init(Display *dpy, int screen)
{
    int i;
    DPY = dpy;
    SCREEN = screen;
    for (i = 0; i < T_STYLES; i++) {
        char pat[160];
        snprintf(pat, sizeof(pat),
                 "%s:pixelsize=%d:antialias=true:rgba=none:hinting=true:hintstyle=hintslight",
                 STYLE[i].family, STYLE[i].px);
        FONT[i] = XftFontOpenName(dpy, screen, pat);
        if (!FONT[i]) return -1;
    }
    return 0;
}

void text_free(void)
{
    int i;
    for (i = 0; i < CACHE; i++) free(cache[i].a);
    for (i = 0; i < T_STYLES; i++)
        if (FONT[i]) XftFontClose(DPY, FONT[i]);
    memset(cache, 0, sizeof(cache));
}

int text_width(text_style s, const char *str)
{
    XGlyphInfo gi;
    if (!str || !str[0]) return 0;
    XftTextExtentsUtf8(DPY, FONT[s], (const FcChar8 *)str, (int)strlen(str), &gi);
    return gi.xOff;
}

static const mask *render(text_style s, const char *str)
{
    XGlyphInfo gi;
    XftColor col;
    XRenderColor white = { 0xffff, 0xffff, 0xffff, 0xffff };
    Visual *vis = DefaultVisual(DPY, SCREEN);
    Colormap cmap = DefaultColormap(DPY, SCREEN);
    Pixmap pm;
    XftDraw *d;
    XImage *img;
    GC gc;
    mask *m = &cache[0];
    int i, x, y, w, h, len = (int)strlen(str);

    for (i = 0; i < CACHE; i++) {
        if (cache[i].a && cache[i].style == s && !strcmp(cache[i].str, str)) {
            cache[i].used = ++tick;
            return &cache[i];
        }
        if (cache[i].used < m->used) m = &cache[i];
    }
    XftTextExtentsUtf8(DPY, FONT[s], (const FcChar8 *)str, len, &gi);
    w = (gi.width > gi.xOff ? gi.width : gi.xOff) + 8;
    h = FONT[s]->ascent + FONT[s]->descent + 4;
    free(m->a);
    m->a = NULL;
    pm = XCreatePixmap(DPY, RootWindow(DPY, SCREEN), (unsigned)w, (unsigned)h,
                       (unsigned)DefaultDepth(DPY, SCREEN));
    gc = XCreateGC(DPY, pm, 0, NULL);
    XSetForeground(DPY, gc, BlackPixel(DPY, SCREEN));
    XFillRectangle(DPY, pm, gc, 0, 0, (unsigned)w, (unsigned)h);
    d = XftDrawCreate(DPY, pm, vis, cmap);
    XftColorAllocValue(DPY, vis, cmap, &white, &col);
    m->ox = 3 + (gi.x > 0 ? gi.x : 0);
    XftDrawStringUtf8(d, &col, FONT[s], m->ox, 2 + FONT[s]->ascent, (const FcChar8 *)str, len);
    img = XGetImage(DPY, pm, 0, 0, (unsigned)w, (unsigned)h, AllPlanes, ZPixmap);
    if (img && (m->a = malloc((size_t)w * h)) != NULL) {
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
                m->a[y * w + x] = (unsigned char)(XGetPixel(img, x, y) >> 8);
    }
    if (img) XDestroyImage(img);
    XftColorFree(DPY, vis, cmap, &col);
    XftDrawDestroy(d);
    XFreeGC(DPY, gc);
    XFreePixmap(DPY, pm);
    m->style = s;
    mg_copy(m->str, sizeof(m->str), str);
    m->w = w;
    m->h = h;
    m->adv = gi.xOff;
    m->used = ++tick;
    return m;
}

int text_draw(cv *c, int x, int y, text_style s, const char *str, uint32_t rgb)
{
    const mask *m;
    char cut[200];
    if (!str || !str[0]) return 0;
    mg_copy(cut, sizeof(cut), str);        /* cache keys are bounded */
    m = render(s, cut);
    cv_mask(c, x - m->ox, y - FONT[s]->ascent - 2, m->a, m->w, m->h, rgb, 255);
    return m->adv;
}

/* Longest prefix of str (whole UTF-8 characters) that fits with "…". */
static void ellipsise(text_style s, const char *str, int maxw, char *out, size_t n)
{
    size_t len = strlen(str);
    mg_copy(out, n, str);
    if (text_width(s, out) <= maxw && len < n) return;
    if (len > n - 4) len = n - 4;
    while (len > 0) {
        len--;
        while (len && ((unsigned char)str[len] & 0xC0) == 0x80) len--;
        while (len && str[len - 1] == ' ') len--;
        memcpy(out, str, len);
        strcpy(out + len, "\xE2\x80\xA6");
        if (text_width(s, out) <= maxw) return;
    }
}

int text_fit(cv *c, int x, int y, text_style s, const char *str, uint32_t rgb, int maxw)
{
    char buf[200];
    if (!str || !str[0]) return 0;
    ellipsise(s, str, maxw, buf, sizeof(buf));
    return text_draw(c, x, y, s, buf, rgb);
}

void text_center(cv *c, int cx, int y, text_style s, const char *str, uint32_t rgb, int maxw)
{
    char buf[200];
    if (!str || !str[0]) return;
    ellipsise(s, str, maxw, buf, sizeof(buf));
    text_draw(c, cx - text_width(s, buf) / 2, y, s, buf, rgb);
}

int text_wrap(cv *c, int x, int y, text_style s, const char *str, uint32_t rgb,
              int maxw, int line_h, int max_lines, int centre)
{
    const char *p = str ? str : "";
    int lines = 0;
    while (*p && lines < max_lines) {
        char line[200];
        size_t len = 0, fit = 0;
        while (*p == ' ') p++;
        if (!*p) break;
        while (p[len] && len < sizeof(line) - 1) {
            size_t end = len;
            while (p[end] == ' ') end++;
            while (p[end] && p[end] != ' ') end++;
            if (end >= sizeof(line) - 1) break;
            memcpy(line, p, end);
            line[end] = 0;
            if (text_width(s, line) > maxw) break;
            len = fit = end;
        }
        if (!fit || (lines == max_lines - 1 && p[fit])) {
            /* one word wider than the box, or text left over on the last line */
            if (centre) text_center(c, x, y, s, p, rgb, maxw);
            else text_fit(c, x, y, s, p, rgb, maxw);
            if (lines == max_lines - 1) return lines + 1;
            while (*p && *p != ' ') p++;
        } else {
            memcpy(line, p, fit);
            line[fit] = 0;
            if (centre) text_center(c, x, y, s, line, rgb, maxw);
            else text_draw(c, x, y, s, line, rgb);
            p += fit;
        }
        y += line_h;
        lines++;
    }
    return lines;
}
