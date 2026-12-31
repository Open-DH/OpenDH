#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Wheel art for the HOME entries, sized and placed like the factory's own.

    art.py OUT_DIR      writes <name>_<size>_{n,f,p}.png

art_src/ holds three transparent PNGs for each <name> (any size, 1024x1184 is good):
<name>_n.png (normal), <name>_f.png (focused), <name>_p.png (pressed), where <name> is
car (the CarPlay entry), androidauto, apps, repair or manager. To change an icon, replace them.

The factory draws each place on the wheel with its own size of art, smaller at the back
(180) than at the front (246), and an entry can take any place, so every name is made in
every size. 196 is also for an entry added to a wheel without the places OpenDH takes.
"manager" is on the wheel only when no projection app is installed. Its mark is wider and
shorter than the others, so it is drawn a little larger than the box and stands on the
same baseline.
"""
from pathlib import Path
import sys

NAMES = ("car", "androidauto", "apps", "repair", "manager")   # no "carplay" in file names
# wide mark: larger than the box by this much, chosen by eye beside the factory icons
WIDE = {"manager": 1.14}
STATES = ("n", "f", "p")
SOURCES = Path(__file__).resolve().parent / "art_src"
# size: canvas, box for the solid glyph, its centre. Measured on the factory's own icons.
SLOTS = {180: ((180, 208), (74, 80), (91, 123)),
         196: ((196, 230), (80, 90), (100, 127)),
         226: ((226, 256), (92, 106), (113, 138)),
         246: ((246, 273), (106, 116), (123, 144))}
SIZES = tuple(sorted(SLOTS))


def fit(source, size, grow=None):
    """The picture, scaled and placed by its solid part; glow and reflection follow."""
    from PIL import Image              # here, so the names and sizes can be read without it
    canvas, box, centre = SLOTS[size]
    im = Image.open(source).convert("RGBA")
    solid = im.getchannel("A").point(lambda a: 255 if a > 250 else 0).getbbox()
    if not solid:
        raise ValueError("%s: no solid glyph on a transparent background" % source.name)
    x0, y0, x1, y1 = solid
    if (x1 - x0, y1 - y0) == im.size:
        raise ValueError("%s: the background is not transparent" % source.name)
    k = min(box[0] / (x1 - x0), box[1] / (y1 - y0))
    cx, cy = centre
    if grow:                           # a wide mark: a little larger, on the baseline
        k *= grow
        cy = centre[1] + (box[1] - (y1 - y0) * k) / 2
    big = im.resize((round(im.width * k), round(im.height * k)), Image.LANCZOS)
    out = Image.new("RGBA", canvas)
    # no mask: a soft glow keeps its own transparency
    out.paste(big, (round(cx - (x0 + x1) * k / 2), round(cy - (y0 + y1) * k / 2)))
    return out


def draw(out, sources=SOURCES):
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    made = []
    for name in NAMES:
        for size in SIZES:
            for state in STATES:
                path = out / ("%s_%d_%s.png" % (name, size, state))
                fit(Path(sources) / ("%s_%s.png" % (name, state)), size,
                    WIDE.get(name)).save(path)
                made.append(path)
    return made


if __name__ == "__main__":
    draw(sys.argv[1])
