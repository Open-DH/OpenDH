/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* touch.h — Genesis factory touchscreen → CPC200 MultiTouch (0x17). */
#ifndef GENESIS_TOUCH_H
#define GENESIS_TOUCH_H

/* action: 0=UP, 1=DOWN, 2=MOVE (CPC200 cp_mtouch_point_t semantics) */
typedef void (*touch_send_fn)(void *user, float x, float y, int action, int id);

/*
 * device  : evdev node, e.g. "/dev/input/event0"
 * panel_w/h : full touch panel extent in pixels (raw ABS units are assumed to
 *             span this), used to convert raw coordinates to panel pixels
 * rect_x/y/w/h : the CarPlay display rectangle within the panel; coordinates
 *             outside it are clamped (and can be ignored when track_outside=0)
 */
int  touch_start(const char *device,
                 int panel_w, int panel_h,
                 int rect_x, int rect_y, int rect_w, int rect_h,
                 touch_send_fn send, void *user);
void touch_stop(void);

unsigned long touch_events(void);
int           touch_active(void);

#endif /* GENESIS_TOUCH_H */
