#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes src/app/icons.h: the few icons we use, as outlines, so nobody needs the font.

Only needed to add an icon. Wants the "Material Symbols Rounded" font (Apache-2.0),
PyGObject and pycairo.   tools/icons.py > src/app/icons.h
"""
import gi
gi.require_version("Pango", "1.0")
gi.require_version("PangoCairo", "1.0")
gi.require_foreign("cairo")
import cairo
from gi.repository import Pango, PangoCairo

ICONS = [("info", 1), ("check_circle", 1), ("error", 1), ("save", 1), ("broken_image", 0), ("close", 0),
         ("crop_rotate", 0), ("check", 0), ("grid_3x3", 0), ("grid_4x4", 0), ("grid_off", 0)]
SIZE = 960

surface = cairo.ImageSurface(cairo.FORMAT_A8, 8, 8)
ctx = cairo.Context(surface)
options = cairo.FontOptions()
options.set_hint_style(cairo.HINT_STYLE_NONE)
options.set_hint_metrics(cairo.HINT_METRICS_OFF)

print("/* Made by tools/icons.py from Material Symbols Rounded, Copyright Google LLC, Apache-2.0. */")
print(f"/* 'M' x y, 'L' x y, 'C' x1 y1 x2 y2 x y, 'Z'; the box is {SIZE} x {SIZE}. */")
for name, fill in ICONS:
    layout = PangoCairo.create_layout(ctx)
    PangoCairo.context_set_font_options(layout.get_context(), options)
    desc = Pango.FontDescription()
    desc.set_family("Material Symbols Rounded")
    desc.set_absolute_size(SIZE * Pango.SCALE)
    desc.set_variations(f"FILL={fill},wght=450,opsz=24")
    layout.set_font_description(desc)
    layout.set_text(name, -1)
    top = layout.get_baseline() - SIZE * Pango.SCALE  # the font leaves room above the icon
    assert layout.get_pixel_size()[0] == SIZE, "not an icon: " + name
    ctx.new_path()
    PangoCairo.layout_path(ctx, layout)
    out = []
    for kind, points in ctx.copy_path():
        out.append(f"'{'MLCZ'[kind]}'")
        out += [str(round(p - (top >> 10) * (i % 2))) for i, p in enumerate(points)]
    print(f"static const short icon_{name}[] = {{")
    line = "\t"
    for item in out + ["0"]:
        if len(line) + len(item) > 96:
            print(line.rstrip())
            line = "\t"
        line += item + ", "
    print(line.rstrip())
    print("};")
