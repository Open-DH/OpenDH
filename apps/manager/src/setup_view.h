/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * setup_view.h - the shared Heritage install/recovery screen: what is happening, what
 * to do, the USB drive, the restart and where to find OpenDH. Buttons belong to the
 * caller and go in the strip from SV_BUTTON_Y down.
 */
#ifndef ODH_SETUP_VIEW_H
#define ODH_SETUP_VIEW_H

#include "canvas.h"
#include "setup_state.h"

#define SV_BUTTON_Y 608

/* `art` is the stage icon; `tone` its glow. `detail` (may be NULL) replaces the
 * three answer cards. `now` animates an unknown percentage. */
void sv_draw(cv *c, const sv_state *s, const cv_art *art, uint32_t tone,
             const char *detail, double now);

#endif
