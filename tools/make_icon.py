# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
# make_icon.py - draws the program icon, res/gvg.ico (needs Pillow).
#
# A rounded square in a blue-to-violet gradient with a white play triangle.
# Every size is drawn on its own at 8x and scaled down, so the small ones stay
# sharp. Usage: python tools/make_icon.py [preview.png]
import os
import sys

from PIL import Image, ImageDraw

SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
TOP_LEFT = (0x3D, 0x8B, 0xFF)
BOTTOM_RIGHT = (0x6A, 0x3C, 0xE0)
SUPERSAMPLE = 8


def gradient(n):
    # Diagonal: a vertical ramp turned 45 degrees, cut out of the middle.
    big = int(n * 1.5)
    ramp = Image.linear_gradient('L').resize((big, big)).rotate(45, resample=Image.BICUBIC)
    left = (big - n) // 2
    mask = ramp.crop((left, left, left + n, left + n))
    return Image.composite(Image.new('RGB', (n, n), BOTTOM_RIGHT), Image.new('RGB', (n, n), TOP_LEFT), mask)


def rounded_triangle(draw, points, radius, fill):
    # The triangle grown by a disc: its corners come out round.
    draw.polygon(points, fill=fill)
    for i in range(3):
        a, b = points[i], points[(i + 1) % 3]
        draw.line([a, b], fill=fill, width=int(radius * 2))
    for x, y in points:
        draw.ellipse((x - radius, y - radius, x + radius, y + radius), fill=fill)


def icon(size):
    n = size * SUPERSAMPLE
    # Small sizes fill more of the square: there is no room to waste.
    margin = n * (0.02 if size <= 24 else 0.06)
    side = n - 2 * margin
    shape = Image.new('L', (n, n), 0)
    ImageDraw.Draw(shape).rounded_rectangle((margin, margin, n - margin, n - margin), radius=side * 0.24, fill=255)
    img = gradient(n).convert('RGBA')
    img.putalpha(shape)

    # The triangle, nudged right so it looks centred.
    glyph = Image.new('L', (n, n), 0)
    h = side * (0.50 if size <= 24 else 0.44)
    r = h * 0.08
    w = h * 0.87
    cx, cy = n * 0.5 + w * 0.08, n * 0.5
    pts = [(cx - w / 2 + r, cy - h / 2 + r * 1.2), (cx - w / 2 + r, cy + h / 2 - r * 1.2), (cx + w / 2 - r, cy)]
    rounded_triangle(ImageDraw.Draw(glyph), pts, r, 255)
    img.paste(Image.new('RGBA', (n, n), (255, 255, 255, 255)), (0, 0), glyph)
    return img.resize((size, size), Image.LANCZOS)


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    images = [icon(s) for s in SIZES]
    out = os.path.join(root, 'res', 'gvg.ico')
    os.makedirs(os.path.dirname(out), exist_ok=True)
    images[-1].save(out, format='ICO', sizes=[(s, s) for s in SIZES], append_images=images[:-1])
    print('wrote', out)
    if len(sys.argv) > 1: # a preview strip of every size
        strip = Image.new('RGBA', (sum(SIZES) + 12 * len(SIZES), 256), (0, 0, 0, 0))
        x = 0
        for s, im in zip(SIZES, images):
            strip.paste(im, (x, 256 - s))
            x += s + 12
        strip.save(sys.argv[1])
        print('wrote', sys.argv[1])


if __name__ == '__main__':
    main()
