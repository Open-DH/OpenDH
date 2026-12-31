/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* look.c - see look.h. The shapes and colours follow manager/src/ui.c. */
#include <string.h>
#include <X11/Xutil.h>
#include "look.h"
#include "assets.h"

static uint32_t frame[LOOK_W * LOOK_H];
static uint32_t back_cache[LOOK_W * LOOK_H];
static int back_ready;

int look_open(look *l, Display *dpy, Window win)
{
    int screen = DefaultScreen(dpy);
    memset(l, 0, sizeof(*l));
    l->dpy = dpy;
    l->win = win;
    l->c.px = frame;
    l->c.w = LOOK_W;
    l->c.h = LOOK_H;
    l->gc = XCreateGC(dpy, win, 0, NULL);
    l->img = XCreateImage(dpy, DefaultVisual(dpy, screen), (unsigned)DefaultDepth(dpy, screen),
                          ZPixmap, 0, (char *)frame, LOOK_W, LOOK_H, 32, LOOK_W * 4);
    return l->img && text_init(dpy, screen) == 0 ? 0 : -1;
}

void look_close(look *l)
{
    text_free();
    if (l->img) {
        l->img->data = NULL;            /* the frame is static */
        XDestroyImage(l->img);
    }
    XFreeGC(l->dpy, l->gc);
}

void look_present(look *l)
{
    XPutImage(l->dpy, l->win, l->gc, l->img, 0, 0, 0, 0, LOOK_W, LOOK_H);
    XFlush(l->dpy);
}

void look_background(look *l)
{
    /* The same every frame, and the largest thing drawn: render it once. */
    if (!back_ready) {
        cv_vgrad(&l->c, 0, 0, LOOK_W, LOOK_H, 0x151B23, 0x080B10);
        cv_light(&l->c, 80, -40, 620, C_AMBER, 30);
        cv_light(&l->c, 1180, 760, 620, 0x3A4654, 70);
        memcpy(back_cache, frame, sizeof(back_cache));
        back_ready = 1;
        return;
    }
    memcpy(frame, back_cache, sizeof(back_cache));
}

void look_art(look *l, const char *name, int x, int y, int size, int alpha)
{
    int i;
    for (i = 0; i < ART_COUNT; i++)
        if (!strcmp(ART[i].name, name)) {
            cv_image(&l->c, x, y, size, size, &ART[i], alpha);
            return;
        }
}

void look_card(look *l, int x, int y, int w, int h, int r)
{
    cv_glow(&l->c, x, y + 8, w, h, r, 14, 0x000000, 110);
    cv_round(&l->c, x, y, w, h, r, C_CARD, C_CARD_LO, 255);
    cv_ring(&l->c, x, y, w, h, r, 1, C_SNOW, 26);
}

void look_focus(look *l, int x, int y, int w, int h, int r)
{
    cv_glow(&l->c, x, y, w, h, r, 16, C_AMBER, 150);
    cv_ring(&l->c, x, y, w, h, r, 3, C_AMBER_HI, 255);
}

void look_button(look *l, int x, int y, int w, int h, const char *label, int style, int focused)
{
    int r = 18;
    uint32_t fg = C_SNOW;
    if (style == LOOK_PRIMARY) {
        cv_round(&l->c, x, y, w, h, r, C_AMBER_TOP, C_AMBER, 255);
        fg = C_CHARCOAL;
    } else if (style == LOOK_DANGER) {
        cv_round(&l->c, x, y, w, h, r, 0x381B1B, 0x381B1B, 255);   /* QEMU waits for this fill */
        cv_ring(&l->c, x, y, w, h, r, 2, C_BAD, 220);
    } else {
        cv_round(&l->c, x, y, w, h, r, 0x2D3642, 0x222A34, 255);
        cv_ring(&l->c, x, y, w, h, r, 1, C_SNOW, 34);
        if (style == LOOK_OFF) fg = C_FAINT;
    }
    if (focused) {
        cv_glow(&l->c, x, y, w, h, r, 16, C_AMBER, 170);
        if (style == LOOK_PRIMARY) cv_ring(&l->c, x, y, w, h, r, 4, C_SNOW, 255);
        else cv_ring(&l->c, x, y, w, h, r, 3, C_AMBER_HI, 255);
    }
    text_center(&l->c, x + w / 2, y + h / 2 + 10,
                text_width(T_BUTTON, label) > w - 16 ? T_BODY_B : T_BUTTON, label, fg, w - 16);
}

void look_back(look *l, int focused)
{
    look_button(l, 32, 28, 96, 76, "", LOOK_PLAIN, focused);
    look_art(l, "back", 56, 42, 48, 255);
}

int look_chip(look *l, int right, int y, const char *label, uint32_t colour)
{
    int w = text_width(T_SMALL_B, label) + 40, x = right - w;
    cv_round(&l->c, x, y, w, 36, 18, C_GRAPHITE, C_GRAPHITE, 235);
    cv_round(&l->c, x + 14, y + 14, 8, 8, 4, colour, colour, 255);
    text_draw(&l->c, x + 28, y + 25, T_SMALL_B, label, C_SILVER);
    return w;
}

void look_banner(look *l, int y, const char *text, int bad)
{
    cv_round(&l->c, 40, y, 1200, 56, 16, bad ? 0x3A1C1B : 0x3A2806, bad ? 0x321817 : 0x32220A, 255);
    look_art(l, "warning", 58, y + 10, 36, 255);
    text_fit(&l->c, 108, y + 37, T_BODY_B, text, bad ? C_BAD : C_AMBER_HI, 1110);
}
