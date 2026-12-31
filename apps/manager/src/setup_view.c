/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* setup_view.c - see setup_view.h. */
#include <stdio.h>
#include "heritage.h"
#include "setup_view.h"
#include "text.h"

static void answer(cv *c, int x, const char *label, const char *value)
{
    cv_round(c, x, 456, 384, 128, 22, C_CARD, C_CARD_LO, 255);
    cv_ring(c, x, 456, 384, 128, 22, 1, C_SNOW, 26);
    text_draw(c, x + 24, 492, T_SMALL_B, label, C_AMBER_HI);
    text_wrap(c, x + 24, 530, T_BODY_B, value, C_SNOW, 340, 34, 2, 0);
}

static void progress_bar(cv *c, int y, int percent, double now)
{
    int x = 240, w = 800;
    cv_round(c, x, y, w, 20, 10, 0x2A323D, 0x2A323D, 255);
    if (percent >= 0) {
        int fill = w * percent / 100;
        if (fill >= 20) cv_round(c, x, y, fill, 20, 10, C_AMBER_TOP, C_AMBER, 255);
    } else {
        int pos = (int)(now * 420) % (w - 200);
        cv_round(c, x + pos, y, 200, 20, 10, C_AMBER_TOP, C_AMBER, 255);
    }
}

void sv_draw(cv *c, const sv_state *in, const cv_art *art, uint32_t tone,
             const char *detail, double now)
{
    sv_state s = *in;
    int moving, y;

    sv_complete(&s);
    if (s.stage != in->stage) {
        art = NULL;
        detail = NULL;
        tone = C_AMBER;
    }
    moving = s.stage == SV_PREPARING || s.stage == SV_COMPATIBILITY ||
             s.stage == SV_INSTALLING || s.stage == SV_VERIFYING;
    cv_light(c, 640, 96, 170, tone, 55);
    if (art) cv_image(c, 640 - 52, 44, 104, 104, art, 255);
    if (s.demo) {
        int w = text_width(T_SMALL_B, "DEMO \xC2\xB7 UI FIXTURE") + 40;
        cv_round(c, 40, 40, w, 40, 20, 0x3A2806, 0x32220A, 255);
        cv_ring(c, 40, 40, w, 40, 20, 2, C_AMBER, 255);
        text_draw(c, 60, 67, T_SMALL_B, "DEMO \xC2\xB7 UI FIXTURE", C_AMBER_HI);
    }
    text_center(c, 640, 206, T_HERO, s.title, C_SNOW, 1160);
    y = 252 + 34 * text_wrap(c, 640, 252, T_BODY, s.happening, C_SILVER, 940, 34, 2, 1);
    text_wrap(c, 640, y + 10, T_BODY_B, s.todo, C_AMBER_HI, 940, 34, 2, 1);
    if (moving) {
        progress_bar(c, 396, s.percent, now);
        if (s.percent >= 0) {
            char pct[8];
            snprintf(pct, sizeof(pct), "%d%%", s.percent);
            text_center(c, 640, 443, T_BODY_B, pct, C_SNOW, 200);
        }
    }
    if (detail) {
        cv_round(c, 40, 456, 1200, 128, 22, C_CARD, C_CARD_LO, 255);
        text_wrap(c, 68, 492, T_SMALL, detail, C_SILVER, 1144, 30, 3, 0);
        return;
    }
    if (s.usb != SV_USB_UNSTATED) answer(c, 40, "USB DRIVE", sv_usb_text(s.usb));
    answer(c, 448, "RESTART", sv_restart_text(s.restart));
    if (s.find != SV_FIND_UNSTATED) answer(c, 856, "FIND OPENDH", sv_find_text(s.find));
}
