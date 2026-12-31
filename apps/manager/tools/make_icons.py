#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Draw the Manager's own icons in the Heritage style and render them to PNG.

Off-white with one amber element, round 8-unit strokes on a 128 grid, the same
language as the Apps dashboard icons. Solid colours only, so ImageMagick's
built-in SVG renderer draws them faithfully. Run it after changing a shape:

    python3 opendh_apps/manager/tools/make_icons.py
"""
import os
import subprocess

SNOW, AMBER, INK = "#E6EAEE", "#F5941A", "#0B0F14"


def line(d, colour=SNOW, width=8):
    return ('<path d="%s" fill="none" stroke="%s" stroke-width="%s" stroke-linecap="round" '
            'stroke-linejoin="round"/>' % (d, colour, width))


def rect(x, y, w, h, r, colour):
    return '<rect x="%s" y="%s" width="%s" height="%s" rx="%s" ry="%s" fill="%s"/>' % (
        x, y, w, h, r, r, colour)


def circle(cx, cy, r, colour):
    return '<circle cx="%s" cy="%s" r="%s" fill="%s"/>' % (cx, cy, r, colour)


ICONS = {
    "apps": rect(19, 19, 39, 39, 11, SNOW) + rect(70, 19, 39, 39, 11, AMBER) +
            rect(19, 70, 39, 39, 11, SNOW) + rect(70, 70, 39, 39, 11, SNOW),
    "updates": line("M64 24 V78", AMBER, 11) + line("M42 58 L64 80 L86 58", AMBER, 11) +
               line("M24 82 V100 Q24 106 30 106 H98 Q104 106 104 100 V82", SNOW, 10),
    "recovery": line("M64 16 L104 30 V62 C104 88 86 104 64 112 C42 104 24 88 24 62 V30 Z") +
                line("M46 63 L59 76 L84 50", AMBER, 10),
    "settings": line("M22 36 H106") + line("M22 64 H106") + line("M22 92 H106") +
                circle(80, 36, 13, AMBER) + circle(44, 64, 13, SNOW) + circle(70, 92, 13, SNOW),
    "usb": rect(40, 52, 48, 60, 12, SNOW) + rect(48, 18, 32, 30, 5, AMBER) +
           rect(55, 27, 6, 9, 1, INK) + rect(67, 27, 6, 9, 1, INK),
    "check": circle(64, 64, 48, "#6CCB8E") + line("M42 66 L57 81 L88 49", INK, 11),
    "warning": line("M64 22 L110 102 H18 Z", AMBER, 14) +
               '<path d="M64 22 L110 102 H18 Z" fill="%s"/>' % AMBER +
               line("M64 50 V72", INK, 11) + circle(64, 89, 7, INK),
    "back": line("M78 30 L44 64 L78 98", SNOW, 13),
    "restart": line("M96 44 C88 31 77 24 64 24 C42 24 24 42 24 64 C24 86 42 104 64 104 "
                    "C86 104 104 86 104 64", SNOW, 10) + line("M101 22 L99 47 L75 45", AMBER, 10),
    "trash": line("M28 36 H100") + line("M50 36 V24 H78 V36") +
             line("M36 40 L41 106 H87 L92 40") + line("M55 56 V90", AMBER) +
             line("M73 56 V90", AMBER),
    "tick": line("M28 68 L52 92 L100 38", INK, 18),
}


def main():
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "assets")
    for name, body in sorted(ICONS.items()):
        svg = os.path.join(out, name + ".svg")
        with open(svg, "w") as f:
            f.write('<svg xmlns="http://www.w3.org/2000/svg" width="128" height="128" '
                    'viewBox="0 0 128 128">%s</svg>\n' % body)
        # Render at 4x and reduce, for smooth edges.
        subprocess.check_call(["convert", "-background", "none", "-density", "384", svg,
                               "-resize", "160x160", "-strip",
                               "-define", "png:exclude-chunks=date,time",
                               "PNG32:" + os.path.join(out, name + ".png")])
    subprocess.check_call(["montage", "-background", "#1A2029", "-geometry", "+12+12", "-tile", "6x"] +
                          [os.path.join(out, n + ".png") for n in sorted(ICONS)] +
                          [os.environ.get("ICON_SHEET", "/dev/null")])


if __name__ == "__main__":
    main()
