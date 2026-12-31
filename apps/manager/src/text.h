/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* text.h - factory fonts through Xft, rasterised once per string into coverage
 * masks that canvas.h composites. */
#ifndef ODH_MANAGER_TEXT_H
#define ODH_MANAGER_TEXT_H

#include <X11/Xlib.h>
#include "canvas.h"

typedef enum {
    T_HERO = 0,   /* 46 bold */
    T_TITLE,      /* 40 bold */
    T_LARGE,      /* 32 bold */
    T_BUTTON,     /* 28 bold */
    T_BODY,       /* 26 */
    T_BODY_B,     /* 26 bold */
    T_SMALL,      /* 22 */
    T_SMALL_B,    /* 20 bold */
    T_STYLES
} text_style;

int text_init(Display *dpy, int screen);
void text_free(void);
int text_width(text_style s, const char *str);
/* Baseline at y; returns the advance. */
int text_draw(cv *c, int x, int y, text_style s, const char *str, uint32_t rgb);
/* One line, cut with an ellipsis to maxw. */
int text_fit(cv *c, int x, int y, text_style s, const char *str, uint32_t rgb, int maxw);
void text_center(cv *c, int cx, int y, text_style s, const char *str, uint32_t rgb, int maxw);
/* Word wrap; returns lines drawn. The last line is ellipsised if text remains. */
int text_wrap(cv *c, int x, int y, text_style s, const char *str, uint32_t rgb,
              int maxw, int line_h, int max_lines, int centre);

#endif
