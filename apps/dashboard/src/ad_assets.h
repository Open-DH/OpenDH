/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Embedded artwork: premultiplied RGBA (tools/png2c.py). */
#ifndef AO_DRIVE_ASSETS_H
#define AO_DRIVE_ASSETS_H
typedef struct { const char *name; int w, h; const unsigned char *px; } ADAsset;
extern const ADAsset ad_assets[];
#endif
