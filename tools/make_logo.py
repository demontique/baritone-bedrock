#!/usr/bin/env python3
"""Draws the control panel logo (apps/logo.ico): an isometric bedrock block with a pathfinding
route across its top, on the panel's violet. Each icon size is drawn separately so the small
ones stay crisp (less texture, thicker route).

    python tools/make_logo.py [preview.png]
"""
import io
import math
import pathlib
import random
import sys

import cairocffi as cairo
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parent.parent
SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]


def hex_rgb(value, alpha=1.0):
    value = value.lstrip("#")
    return tuple(int(value[i:i + 2], 16) / 255 for i in (0, 2, 4)) + (alpha,)


def rounded(ctx, x, y, w, h, r):
    ctx.new_sub_path()
    ctx.arc(x + w - r, y + r, r, -math.pi / 2, 0)
    ctx.arc(x + w - r, y + h - r, r, 0, math.pi / 2)
    ctx.arc(x + r, y + h - r, r, math.pi / 2, math.pi)
    ctx.arc(x + r, y + r, r, math.pi, 3 * math.pi / 2)
    ctx.close_path()


def draw(size):
    surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, size, size)
    ctx = cairo.Context(surface)
    ctx.scale(size / 256, size / 256)
    detail = size >= 48
    tiny = size <= 24

    # tile
    rounded(ctx, 6, 6, 244, 244, 54)
    tile = cairo.LinearGradient(0, 6, 0, 250)
    tile.add_color_stop_rgba(0, *hex_rgb("#2b1b55"))
    tile.add_color_stop_rgba(1, *hex_rgb("#0d0918"))
    ctx.set_source(tile)
    ctx.fill_preserve()
    ctx.set_line_width(5 if detail else 8)
    ctx.set_source_rgba(*hex_rgb("#8b5cf6", 0.55))
    ctx.stroke()

    # isometric cube: top centre, half width, face height
    cx, top, hw = 128, 46, 84 if not tiny else 92
    hh = hw * 0.5
    depth = 92 if not tiny else 96
    t = (cx, top)
    r = (cx + hw, top + hh)
    b = (cx, top + 2 * hh)
    l = (cx - hw, top + hh)

    def face(points, colors):
        ctx.move_to(*points[0])
        for p in points[1:]:
            ctx.line_to(*p)
        ctx.close_path()
        grad = cairo.LinearGradient(points[0][0], points[0][1], points[2][0], points[2][1])
        grad.add_color_stop_rgba(0, *hex_rgb(colors[0]))
        grad.add_color_stop_rgba(1, *hex_rgb(colors[1]))
        ctx.set_source(grad)
        ctx.fill()

    left = [l, b, (b[0], b[1] + depth), (l[0], l[1] + depth)]
    right = [b, r, (r[0], r[1] + depth), (b[0], b[1] + depth)]
    top_face = [t, r, b, l]
    face(left, ("#5b21b6", "#2e1065"))
    face(right, ("#3b1580", "#1c0a3d"))
    face(top_face, ("#a78bfa", "#7c3aed"))

    # bedrock speckle: darker pixels on a 4 x 4 grid of each face
    if detail:
        rng = random.Random(7)

        def cell(origin, u, v, i, j, n=4):
            a = (origin[0] + u[0] * i / n + v[0] * j / n, origin[1] + u[1] * i / n + v[1] * j / n)
            ctx.move_to(*a)
            ctx.line_to(a[0] + u[0] / n, a[1] + u[1] / n)
            ctx.line_to(a[0] + u[0] / n + v[0] / n, a[1] + u[1] / n + v[1] / n)
            ctx.line_to(a[0] + v[0] / n, a[1] + v[1] / n)
            ctx.close_path()

        faces = [
            (l, (b[0] - l[0], b[1] - l[1]), (0, depth), 0.30),
            (b, (r[0] - b[0], r[1] - b[1]), (0, depth), 0.28),
            (l, (t[0] - l[0], t[1] - l[1]), (b[0] - l[0], b[1] - l[1]), 0.16),
        ]
        for origin, u, v, strength in faces:
            for i in range(4):
                for j in range(4):
                    if rng.random() < 0.45:
                        cell(origin, u, v, i, j)
                        ctx.set_source_rgba(0.04, 0.02, 0.10, strength * (0.6 + rng.random() * 0.6))
                        ctx.fill()

    # edges
    ctx.set_line_join(cairo.LINE_JOIN_ROUND)
    ctx.set_line_width(3 if detail else 6)
    ctx.set_source_rgba(*hex_rgb("#ddd6fe", 0.55))
    ctx.move_to(*l); ctx.line_to(*t); ctx.line_to(*r)
    ctx.stroke()
    ctx.set_source_rgba(*hex_rgb("#c4b5fd", 0.35))
    ctx.move_to(*l); ctx.line_to(*b); ctx.line_to(*r)
    ctx.move_to(*b); ctx.line_to(b[0], b[1] + depth)
    ctx.stroke()

    # the route: grid steps across the top face, from the left corner to the right one
    def top_point(i, j, n=4):
        # i along l->t, j along l->b, in cells
        u = ((t[0] - l[0]) / n, (t[1] - l[1]) / n)
        v = ((b[0] - l[0]) / n, (b[1] - l[1]) / n)
        return (l[0] + u[0] * i + v[0] * j, l[1] + u[1] * i + v[1] * j)

    steps = [(0.5, 0.5), (0.5, 1.5), (1.5, 1.5), (2.5, 1.5), (2.5, 2.5), (3.5, 2.5), (3.5, 3.5)] if not tiny \
        else [(0.5, 0.5), (0.5, 2), (2, 2), (3.5, 2), (3.5, 3.5)]
    points = [top_point(i, j) for i, j in steps]
    route = "#5eead4"
    for width, alpha in ((26, 0.18), (16, 0.30)) if detail else ((22, 0.25),):
        ctx.set_line_width(width)
        ctx.set_line_cap(cairo.LINE_CAP_ROUND)
        ctx.set_source_rgba(*hex_rgb(route, alpha))
        ctx.move_to(*points[0])
        for p in points[1:]:
            ctx.line_to(*p)
        ctx.stroke()
    ctx.set_line_width(7 if detail else 13)
    ctx.set_source_rgba(*hex_rgb("#ccfbf1"))
    ctx.move_to(*points[0])
    for p in points[1:]:
        ctx.line_to(*p)
    ctx.stroke()

    # start dot and goal marker hovering over the end of the route
    sx, sy = points[0]
    ctx.arc(sx, sy, 9 if detail else 14, 0, 2 * math.pi)
    ctx.set_source_rgba(*hex_rgb("#ccfbf1"))
    ctx.fill()
    gx, gy = points[-1]
    if detail:
        ctx.set_line_width(4)
        ctx.set_source_rgba(*hex_rgb("#ccfbf1", 0.8))
        ctx.move_to(gx, gy); ctx.line_to(gx, gy - 30)
        ctx.stroke()
    marker = 16 if detail else 22
    my = gy - (44 if detail else 26)
    ctx.move_to(gx, my - marker); ctx.line_to(gx + marker * 0.8, my); ctx.line_to(gx, my + marker); ctx.line_to(gx - marker * 0.8, my)
    ctx.close_path()
    glow = cairo.RadialGradient(gx, my, 0, gx, my, marker * 1.2)
    glow.add_color_stop_rgba(0, *hex_rgb("#f0fdfa"))
    glow.add_color_stop_rgba(1, *hex_rgb("#2dd4bf"))
    ctx.set_source(glow)
    ctx.fill_preserve()
    ctx.set_line_width(3 if detail else 5)
    ctx.set_source_rgba(*hex_rgb("#0f172a", 0.6))
    ctx.stroke()

    data = io.BytesIO()
    surface.write_to_png(data)
    return Image.open(io.BytesIO(data.getvalue())).convert("RGBA")


def main():
    images = {size: draw(size) for size in SIZES}
    ico = ROOT / "apps" / "logo.ico"
    images[256].save(ico, format="ICO", sizes=[(s, s) for s in SIZES], append_images=[images[s] for s in SIZES[:-1]])
    print(f"wrote {ico.relative_to(ROOT)}")
    if len(sys.argv) > 1:
        sheet = Image.new("RGBA", (256 + 128 + 64 + 48 + 32 + 24 + 16 + 80, 270), (10, 10, 16, 255))
        x = 5
        for s in (256, 128, 64, 48, 32, 24, 16):
            sheet.alpha_composite(images[s], (x, 5))
            x += s + 10
        sheet.save(sys.argv[1])
        print("preview", sys.argv[1])


if __name__ == "__main__":
    main()
