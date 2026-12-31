/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ad_gfx.c - the drawing core: a double-buffered Pixmap, the palette, Xft text and
 * rounded rectangles, with runtime panel geometry and dirty-rectangle presentation.
 */
#include "ad.h"

/* NOTE: the palette table is deliberately a BLOCK-scope array: its entries are
 * C99 compound literals, which the MeeGo gcc 4.7.2 (correctly) rejects in a
 * static initializer.  Keep it inside ad_gfx_init(). */

static XftFont *font_open(ADGfx *g, const char *family, int size, int bold)
{
    char pat[160];
    int i, slot = -1;

    for (i = 0; i < 8; i++) {
        if (g->fcache[i].f && g->fcache[i].fam == family &&
            g->fcache[i].size == size && g->fcache[i].bold == bold)
            return g->fcache[i].f;
        if (!g->fcache[i].f && slot < 0) slot = i;
    }
    if (slot < 0) slot = 0;   /* evict the oldest */

    snprintf(pat, sizeof(pat), "%s:size=%d%s", family, size,
             bold ? ":weight=bold" : "");
    XftFont *f = XftFontOpenName(g->dpy, g->screen, pat);
    if (!f && bold)
        f = XftFontOpenName(g->dpy, g->screen, family);
    if (!f) {
        /* last resort: a family that is always present in the factory image */
        f = XftFontOpenName(g->dpy, g->screen, "Droid Sans");
    }
    if (!f) return NULL;
    if (g->fcache[slot].f)
        XftFontClose(g->dpy, g->fcache[slot].f);
    g->fcache[slot].f = f;
    g->fcache[slot].fam = family;
    g->fcache[slot].size = size;
    g->fcache[slot].bold = bold;
    return f;
}

static unsigned long alloc_rgb(ADGfx *g, ADRGB c)
{
    XColor xc;
    xc.red = (unsigned short)(c.r * 257);
    xc.green = (unsigned short)(c.g * 257);
    xc.blue = (unsigned short)(c.b * 257);
    xc.flags = DoRed | DoGreen | DoBlue;
    if (!XAllocColor(g->dpy, g->cmap, &xc)) return 0;
    return xc.pixel;
}

int ad_gfx_init(ADGfx *g, int panel_w, int panel_h)
{
    int i;
    const ADRGB PALETTE_TMP[AD_PX_COUNT] = {
        AD_CLR_BG, AD_CLR_BG_HI, AD_CLR_CARD, AD_CLR_CARD_HI, AD_CLR_CARD_LO,
        AD_CLR_BORDER, AD_CLR_ACCENT, AD_CLR_ACCENT_HI, AD_CLR_ACCENT_DIM,
        AD_CLR_AMBER, AD_CLR_TEXT, AD_CLR_TEXT_DIM, AD_CLR_TEXT_FAINT,
        AD_CLR_TILE_ACC
    };

    memset(g, 0, sizeof(*g));
    g->dpy = XOpenDisplay(NULL);
    if (!g->dpy) {
        fprintf(stderr, "[ad] cannot open display %s\n",
                getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)");
        return -1;
    }
    /* Never hand the X connection to an applet: the child must open its own.
     * (Without this the applet would keep our display socket alive and X
     * would keep the dashboard's resources after it exits.) */
    fcntl(ConnectionNumber(g->dpy), F_SETFD, FD_CLOEXEC);

    g->screen = DefaultScreen(g->dpy);
    g->depth = DefaultDepth(g->dpy, g->screen);
    g->vis = DefaultVisual(g->dpy, g->screen);
    g->cmap = DefaultColormap(g->dpy, g->screen);

    g->root_w = DisplayWidth(g->dpy, g->screen);
    g->root_h = DisplayHeight(g->dpy, g->screen);
    if (panel_w <= 0 || panel_w > g->root_w) panel_w = g->root_w;
    if (panel_h <= 0 || panel_h > g->root_h) panel_h = g->root_h;
    g->panel_w = panel_w;
    g->panel_h = panel_h;
    /* The real panel is the TOP of the root; keep the window at +0+0 so the
     * factory's below-panel parking area is never drawn into. */
    g->win_x = 0;
    g->win_y = 0;

    for (i = 0; i < AD_PX_COUNT; i++)
        g->px[i] = alloc_rgb(g, PALETTE_TMP[i]);

    {
        XSetWindowAttributes at;
        memset(&at, 0, sizeof(at));
        at.override_redirect = True;
        at.background_pixel = g->px[AD_PX_BG];
        at.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask |
                        PointerMotionMask | KeyPressMask | KeyReleaseMask |
                        StructureNotifyMask | VisibilityChangeMask;
        g->win = XCreateWindow(g->dpy, RootWindow(g->dpy, g->screen),
                               g->win_x, g->win_y,
                               (unsigned int)g->panel_w, (unsigned int)g->panel_h,
                               0, g->depth, InputOutput, g->vis,
                               CWOverrideRedirect | CWBackPixel | CWEventMask, &at);
        if (!g->win) { fprintf(stderr, "[ad] XCreateWindow failed\n"); return -1; }
        XStoreName(g->dpy, g->win, "APPS");
        XMapRaised(g->dpy, g->win);
        /* Keep factory focus: forwarded XTEST keys must reach factory consumers. */
    }

    g->back = XCreatePixmap(g->dpy, g->win, (unsigned)g->panel_w,
                            (unsigned)g->panel_h, (unsigned)g->depth);
    g->bg = XCreatePixmap(g->dpy, g->win, (unsigned)g->panel_w,
                          (unsigned)g->panel_h, (unsigned)g->depth);
    g->gc = XCreateGC(g->dpy, g->back, 0, NULL);
    g->xft = XftDrawCreate(g->dpy, g->back, g->vis, g->cmap);
    if (!g->back || !g->bg || !g->gc || !g->xft) {
        fprintf(stderr, "[ad] cannot create back buffers\n");
        return -1;
    }

    /* pre-render the vertical gradient background once */
    {
        int bands = 48;
        for (i = 0; i < bands; i++) {
            int y0 = i * g->panel_h / bands;
            int y1 = (i + 1) * g->panel_h / bands;
            float t = (float)i / (float)(bands - 1);
            ADRGB c;
            c.r = (unsigned char)(AD_CLR_BG_HI.r + (AD_CLR_BG.r - AD_CLR_BG_HI.r) * t);
            c.g = (unsigned char)(AD_CLR_BG_HI.g + (AD_CLR_BG.g - AD_CLR_BG_HI.g) * t);
            c.b = (unsigned char)(AD_CLR_BG_HI.b + (AD_CLR_BG.b - AD_CLR_BG_HI.b) * t);
            XSetForeground(g->dpy, g->gc, alloc_rgb(g, c));
            XFillRectangle(g->dpy, g->bg, g->gc, 0, y0,
                           (unsigned)g->panel_w, (unsigned)(y1 - y0 + 1));
        }
    }

    XSync(g->dpy, False);
    return 0;
}

void ad_gfx_free(ADGfx *g)
{
    int i;
    if (g->xft) XftDrawDestroy(g->xft);
    for (i = 0; i < 8; i++)
        if (g->fcache[i].f) XftFontClose(g->dpy, g->fcache[i].f);
    if (g->gc) XFreeGC(g->dpy, g->gc);
    if (g->back) XFreePixmap(g->dpy, g->back);
    if (g->bg) XFreePixmap(g->dpy, g->bg);
    if (g->win) XDestroyWindow(g->dpy, g->win);
    if (g->dpy) XCloseDisplay(g->dpy);
    memset(g, 0, sizeof(*g));
}

void ad_gfx_bg_blit(ADGfx *g)
{
    XCopyArea(g->dpy, g->bg, g->back, g->gc, 0, 0,
              (unsigned)g->panel_w, (unsigned)g->panel_h, 0, 0);
}

unsigned long ad_px(ADGfx *g, int idx) { return g->px[idx]; }

unsigned long ad_rgb_pixel(ADGfx *g, ADRGB c) { return alloc_rgb(g, c); }

/* --------------------------------------------------------- dirty presenting */

void ad_dirty_mark(ADGfx *g, ADRect r)
{
    int x0, y0, x1, y1;
    if (r.w <= 0 || r.h <= 0) return;
    if (!g->has_dirty) {
        g->dirty = r;
        g->has_dirty = 1;
        return;
    }
    x0 = g->dirty.x < r.x ? g->dirty.x : r.x;
    y0 = g->dirty.y < r.y ? g->dirty.y : r.y;
    x1 = (g->dirty.x + g->dirty.w) > (r.x + r.w) ? (g->dirty.x + g->dirty.w)
                                                 : (r.x + r.w);
    y1 = (g->dirty.y + g->dirty.h) > (r.y + r.h) ? (g->dirty.y + g->dirty.h)
                                                 : (r.y + r.h);
    g->dirty.x = x0; g->dirty.y = y0; g->dirty.w = x1 - x0; g->dirty.h = y1 - y0;
    g->has_dirty = 1;
}

void ad_dirty_all(ADGfx *g) { g->full_redraw = 1; }

void ad_gfx_present(ADGfx *g)
{
    ADRect r;
    if (g->full_redraw) {
        XCopyArea(g->dpy, g->back, g->win, g->gc, 0, 0,
                  (unsigned)g->panel_w, (unsigned)g->panel_h, 0, 0);
        r.x = 0; r.y = 0; r.w = g->panel_w; r.h = g->panel_h;
        g->full_presents++;
        g->full_redraw = 0;
        g->has_dirty = 0;
    } else if (g->has_dirty) {
        r = g->dirty;
        if (r.x < 0) { r.w += r.x; r.x = 0; }
        if (r.y < 0) { r.h += r.y; r.y = 0; }
        if (r.x + r.w > g->panel_w) r.w = g->panel_w - r.x;
        if (r.y + r.h > g->panel_h) r.h = g->panel_h - r.y;
        if (r.w <= 0 || r.h <= 0) { g->has_dirty = 0; return; }
        XCopyArea(g->dpy, g->back, g->win, g->gc, r.x, r.y,
                  (unsigned)r.w, (unsigned)r.h, r.x, r.y);
        g->has_dirty = 0;
    } else {
        return;   /* nothing changed -> NO present at all */
    }
    g->last_present = r;
    g->presents++;
    g->pixels_presented += (long long)r.w * r.h;
    XFlush(g->dpy);
}

void ad_gfx_present_full(ADGfx *g) { g->full_redraw = 1; ad_gfx_present(g); }

/* ---------------------------------------------------------------- primitives */

void ad_fill(ADGfx *g, ADRect r, int px)
{
    XSetForeground(g->dpy, g->gc, g->px[px]);
    XFillRectangle(g->dpy, g->back, g->gc, r.x, r.y,
                   (unsigned)r.w, (unsigned)r.h);
}

void ad_rect(ADGfx *g, ADRect r, int px, int width)
{
    XSetForeground(g->dpy, g->gc, g->px[px]);
    XSetLineAttributes(g->dpy, g->gc, (unsigned)width, LineSolid, CapButt, JoinMiter);
    XDrawRectangle(g->dpy, g->back, g->gc, r.x, r.y,
                   (unsigned)r.w, (unsigned)r.h);
    XSetLineAttributes(g->dpy, g->gc, 1, LineSolid, CapButt, JoinMiter);
}

void ad_rrect_fill(ADGfx *g, ADRect r, int radius, int px)
{
    int rad = radius * 2;
    if (rad > r.w) rad = r.w;
    if (rad > r.h) rad = r.h;
    XSetForeground(g->dpy, g->gc, g->px[px]);
    XFillRectangle(g->dpy, g->back, g->gc, r.x + radius, r.y,
                   (unsigned)(r.w - rad), (unsigned)r.h);
    XFillRectangle(g->dpy, g->back, g->gc, r.x, r.y + radius,
                   (unsigned)r.w, (unsigned)(r.h - rad));
    XFillArc(g->dpy, g->back, g->gc, r.x, r.y, (unsigned)rad, (unsigned)rad, 0, 360 * 64);
    XFillArc(g->dpy, g->back, g->gc, r.x + r.w - rad, r.y,
             (unsigned)rad, (unsigned)rad, 0, 360 * 64);
    XFillArc(g->dpy, g->back, g->gc, r.x, r.y + r.h - rad,
             (unsigned)rad, (unsigned)rad, 0, 360 * 64);
    XFillArc(g->dpy, g->back, g->gc, r.x + r.w - rad, r.y + r.h - rad,
             (unsigned)rad, (unsigned)rad, 0, 360 * 64);
}

void ad_rrect_outline(ADGfx *g, ADRect r, int radius, int px, int width)
{
    int rad = radius * 2;
    if (rad > r.w) rad = r.w;
    if (rad > r.h) rad = r.h;
    XSetForeground(g->dpy, g->gc, g->px[px]);
    XSetLineAttributes(g->dpy, g->gc, (unsigned)width, LineSolid, CapButt, JoinMiter);
    XDrawArc(g->dpy, g->back, g->gc, r.x, r.y, (unsigned)rad, (unsigned)rad, 0, 360 * 64);
    XDrawArc(g->dpy, g->back, g->gc, r.x + r.w - rad, r.y,
             (unsigned)rad, (unsigned)rad, 0, 360 * 64);
    XDrawArc(g->dpy, g->back, g->gc, r.x, r.y + r.h - rad,
             (unsigned)rad, (unsigned)rad, 0, 360 * 64);
    XDrawArc(g->dpy, g->back, g->gc, r.x + r.w - rad, r.y + r.h - rad,
             (unsigned)rad, (unsigned)rad, 0, 360 * 64);
    XDrawLine(g->dpy, g->back, g->gc, r.x + radius, r.y, r.x + r.w - radius, r.y);
    XDrawLine(g->dpy, g->back, g->gc, r.x + radius, r.y + r.h,
              r.x + r.w - radius, r.y + r.h);
    XDrawLine(g->dpy, g->back, g->gc, r.x, r.y + radius, r.x, r.y + r.h - radius);
    XDrawLine(g->dpy, g->back, g->gc, r.x + r.w, r.y + radius,
              r.x + r.w, r.y + r.h - radius);
    XSetLineAttributes(g->dpy, g->gc, 1, LineSolid, CapButt, JoinMiter);
}

void ad_hline(ADGfx *g, int x0, int x1, int y, int px, int w)
{
    XSetForeground(g->dpy, g->gc, g->px[px]);
    XSetLineAttributes(g->dpy, g->gc, (unsigned)w, LineSolid, CapButt, JoinMiter);
    XDrawLine(g->dpy, g->back, g->gc, x0, y, x1, y);
    XSetLineAttributes(g->dpy, g->gc, 1, LineSolid, CapButt, JoinMiter);
}

void ad_vline(ADGfx *g, int x, int y0, int y1, int px, int w)
{
    XSetForeground(g->dpy, g->gc, g->px[px]);
    XSetLineAttributes(g->dpy, g->gc, (unsigned)w, LineSolid, CapButt, JoinMiter);
    XDrawLine(g->dpy, g->back, g->gc, x, y0, x, y1);
    XSetLineAttributes(g->dpy, g->gc, 1, LineSolid, CapButt, JoinMiter);
}

/* ------------------------------------------------------------------- Xft text */

static XftColor make_color(ADGfx *g, ADRGB c, int alpha)
{
    XftColor xc;
    XRenderColor rc;
    rc.red = (unsigned short)(c.r * 257);
    rc.green = (unsigned short)(c.g * 257);
    rc.blue = (unsigned short)(c.b * 257);
    rc.alpha = (unsigned short)(alpha * 257);
    memset(&xc, 0, sizeof(xc));
    XftColorAllocValue(g->dpy, g->vis, g->cmap, &rc, &xc);
    return xc;
}

int ad_text_w(ADGfx *g, const char *s, const char *family, int size, int bold)
{
    XftFont *f = font_open(g, family, size, bold);
    XGlyphInfo gi;
    if (!f) return 0;
    XftTextExtents8(g->dpy, f, (const FcChar8 *)s, (int)strlen(s), &gi);
    return gi.xOff;
}

static void ad_text_alpha(ADGfx *g, int x, int y, const char *s, const char *family,
                          int size, int bold, ADRGB c, int alpha, int anchor)
{
    XftFont *f = font_open(g, family, size, bold);
    XftColor xc;
    int w = 0, tx;
    if (!f) return;
    if (anchor != AD_ANCHOR_L) {
        XGlyphInfo gi;
        XftTextExtents8(g->dpy, f, (const FcChar8 *)s, (int)strlen(s), &gi);
        w = gi.xOff;
    }
    tx = x - (anchor == AD_ANCHOR_C ? w / 2 : (anchor == AD_ANCHOR_R ? w : 0));
    xc = make_color(g, c, alpha);
    XftDrawString8(g->xft, &xc, f, tx, y, (const FcChar8 *)s, (int)strlen(s));
    XftColorFree(g->dpy, g->vis, g->cmap, &xc);
}

void ad_text(ADGfx *g, int x, int y, const char *s, const char *family,
             int size, int bold, ADRGB c, int anchor)
{
    ad_text_alpha(g, x, y, s, family, size, bold, c, 255, anchor);
}
