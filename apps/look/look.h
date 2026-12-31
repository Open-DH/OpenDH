/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* look.h - Manager's Heritage look for the other first-party apps: the same frame,
 * background, header, cards, buttons and focus ring. Built into each program from
 * source (with manager/src canvas.c and text.c); nothing is loaded from Manager at
 * run time. */
#ifndef ODH_LOOK_H
#define ODH_LOOK_H

#include <X11/Xlib.h>
#include "canvas.h"
#include "text.h"
#include "heritage.h"

#define LOOK_W 1280
#define LOOK_H 720

typedef struct {
    Display *dpy;
    Window win;
    GC gc;
    XImage *img;
    cv c;                   /* draw into this, then look_present() */
} look;

enum { LOOK_PLAIN = 0, LOOK_PRIMARY, LOOK_DANGER, LOOK_OFF };

/* 0 when the frame and the fonts are ready. */
int look_open(look *l, Display *dpy, Window win);
void look_close(look *l);
void look_present(look *l);

void look_background(look *l);
void look_art(look *l, const char *name, int x, int y, int size, int alpha);
void look_card(look *l, int x, int y, int w, int h, int r);
void look_focus(look *l, int x, int y, int w, int h, int r);
void look_button(look *l, int x, int y, int w, int h, const char *label, int style, int focused);
/* Back button top left (as in Manager); its hit box is 32,28,96,76. */
void look_back(look *l, int focused);
/* Status pill ending at `right`; returns its width. */
int look_chip(look *l, int right, int y, const char *label, uint32_t colour);
/* Full-width amber or red notice with the warning icon, 56 high. */
void look_banner(look *l, int y, const char *text, int bad);

#endif
