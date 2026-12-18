#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""svgfilter_check.py - filters in SVGs: Filter Effects 1's primitives and CSS's filter functions. Most drawings here are
made twice: with a filter, and the way this script says it comes out, in shapes and colours worked out here from the
spec's formulas, which Direct2D draws by itself. The player draws both, and they have to look the same. Blurs,
turbulence and convolutions are held up against pictures worked out here instead, pixel by pixel. Then come filters that
are far too much: those have to be done in time, whatever they show.

    py -3.11 tests\\svgfilter_check.py [--gvg EXE] [--out DIR] [--only NAME,...]
"""
import argparse
import math
import os
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from svgeffect_check import ALL, H, W, check, decode, drawing  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCALE = 1024 / W  # (the player draws it 1024 pixels across: 25 units are 64 pixels)
MARK = '<rect x="375" y="175" width="25" height="25" fill="#000"/>'  # (so there's something to compare)


# ---------------------------------------------------------------------------------------------------------- colours

def lin(c):
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def srgb(c):
    return c * 12.92 if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055


def rgb(s):
    s = s.lstrip('#')
    return [int(s[i:i + 2], 16) / 255 for i in (0, 2, 4)]


def hexed(c):
    return '#' + ''.join('%02x' % round(min(max(v, 0), 1) * 255) for v in c[:3])


def paint(c, a=1.0):
    """fill and fill-opacity for a colour and how much of it shows"""
    a = min(max(a, 0), 1)
    return 'fill="%s" fill-opacity="%.4f"' % (hexed(c), a)


def q(v):
    """v kept in 8 bits"""
    return round(min(max(v, 0), 1) * 255) / 255


def through(c, f, linear):
    """A colour through f (on red, green, blue), in linearRGB or sRGB: what's kept in between is kept in 8 bits, as the
    player (and Edge) keep it"""
    if not linear:
        return f(c)
    return [srgb(q(v)) for v in f([q(lin(v)) for v in c])]


def times(m, c, a=1.0):
    """A colour matrix (4 x 5) on a colour: the colour and its alpha"""
    v = [*c, a, 1]
    out = [min(max(sum(m[r][k] * v[k] for k in range(5)), 0), 1) for r in range(4)]
    return out[:3], out[3]


def saturate(s):
    return [[0.213 + 0.787 * s, 0.715 - 0.715 * s, 0.072 - 0.072 * s, 0, 0], [0.213 - 0.213 * s, 0.715 + 0.285 * s, 0.072 - 0.072 * s, 0, 0],
            [0.213 - 0.213 * s, 0.715 - 0.715 * s, 0.072 + 0.928 * s, 0, 0], [0, 0, 0, 1, 0]]


def hue_rotate(d):
    c, s = math.cos(math.radians(d)), math.sin(math.radians(d))
    return [[0.213 + c * 0.787 - s * 0.213, 0.715 - c * 0.715 - s * 0.715, 0.072 - c * 0.072 + s * 0.928, 0, 0],
            [0.213 - c * 0.213 + s * 0.143, 0.715 + c * 0.285 + s * 0.140, 0.072 - c * 0.072 - s * 0.283, 0, 0],
            [0.213 - c * 0.213 - s * 0.787, 0.715 - c * 0.715 + s * 0.715, 0.072 + c * 0.928 + s * 0.072, 0, 0], [0, 0, 0, 1, 0]]


def rect(x, y, w, h, what, more=''):
    return '<rect x="%g" y="%g" width="%g" height="%g" %s%s/>' % (x, y, w, h, what, more)


# -------------------------------------------------------------------------------------------------------- by hand

RED, BLUE = '#cc4422', '#2266aa'  # (they come back from 8 bits of linearRGB as they were, near enough)


def placed():
    """Where things go: areas, offsets, colour spaces"""
    box = rect(50, 50, 100, 50, 'fill="%s"' % RED, ' filter="url(#f)"')
    yield 'flood', '<filter id="f" x="0" y="0" width="1" height="1"><feFlood flood-color="#33aa66" flood-opacity=".5"/></filter>' + box + MARK, \
        rect(50, 50, 100, 50, paint(rgb('#33aa66'), .5)) + MARK
    yield 'flood_user_area', '<filter id="f" filterUnits="userSpaceOnUse" x="25" y="25" width="150" height="75"><feFlood flood-color="#33aa66"/></filter>' + box + MARK, \
        rect(25, 25, 150, 75, paint(rgb('#33aa66'))) + MARK
    yield 'flood_fractions', '<filter id="f" primitiveUnits="objectBoundingBox"><feFlood x=".25" y="0" width=".5" height="1" flood-color="#33aa66"/></filter>' + box + MARK, \
        rect(75, 50, 50, 50, paint(rgb('#33aa66'))) + MARK
    yield 'offset', '<filter id="f" x="-1" y="-1" width="3" height="3"><feOffset dx="25" dy="50"/></filter>' + box + MARK, rect(75, 100, 100, 50, 'fill="%s"' % RED) + MARK
    yield 'offset_fractions', '<filter id="f" x="-1" y="-1" width="3" height="3" primitiveUnits="objectBoundingBox"><feOffset dx=".5" dy="-.5"/></filter>' + box + MARK, \
        rect(100, 25, 100, 50, 'fill="%s"' % RED) + MARK
    yield 'merge', '<filter id="f" x="-1" y="-1" width="4" height="3"><feOffset dx="125" result="o"/><feMerge><feMergeNode in="SourceGraphic"/><feMergeNode in="o"/></feMerge></filter>' + box + MARK, \
        rect(50, 50, 100, 50, 'fill="%s"' % RED) + rect(175, 50, 100, 50, 'fill="%s"' % RED) + MARK
    yield 'shadow', '<filter id="f" x="-1" y="-1" width="3" height="3"><feDropShadow dx="25" dy="25" stdDeviation="0" flood-color="#000" flood-opacity=".5"/></filter>' + box + MARK, \
        rect(75, 75, 100, 50, paint([0, 0, 0], .5)) + rect(50, 50, 100, 50, 'fill="%s"' % RED) + MARK
    yield 'dilate', '<filter id="f" x="-1" y="-1" width="3" height="3"><feMorphology operator="dilate" radius="25 12.5"/></filter>' + box + MARK, \
        rect(25, 37.5, 150, 75, 'fill="%s"' % RED) + MARK
    yield 'erode', '<filter id="f"><feMorphology operator="erode" radius="25"/></filter>' + box + MARK, rect(75, 75, 50, 0.01, 'fill="none"') + MARK
    yield 'erode_some', '<filter id="f"><feMorphology radius="12.5 0"/></filter>' + box + MARK, rect(62.5, 50, 75, 50, 'fill="%s"' % RED) + MARK
    tile = '<filter id="f" filterUnits="userSpaceOnUse" x="0" y="0" width="300" height="150"><feFlood x="50" y="50" width="25" height="25" flood-color="%s" result="a"/>' \
        '<feFlood x="50" y="50" width="12.5" height="12.5" flood-color="%s" result="b"/><feMerge x="50" y="50" width="25" height="25"><feMergeNode in="a"/><feMergeNode in="b"/></feMerge><feTile/></filter>' % (BLUE, RED)
    want = ''.join(rect(x, y, 25, 25, 'fill="%s"' % BLUE) + rect(x, y, 12.5, 12.5, 'fill="%s"' % RED) for x in range(0, 300, 25) for y in range(0, 150, 25))
    yield 'tile', tile + box + MARK, want + MARK
    yield 'image_of_element', '<rect id="a" width="25" height="25" fill="%s"/><filter id="f" filterUnits="userSpaceOnUse" x="0" y="0" width="400" height="200" primitiveUnits="userSpaceOnUse">' \
        '<feImage href="#a" x="100" y="50" width="100" height="100"/></filter>' % BLUE + box + MARK, \
        rect(0, 0, 25, 25, 'fill="%s"' % BLUE) + rect(100, 50, 25, 25, 'fill="%s"' % BLUE) + MARK
    yield 'two_filters', '<filter id="a" x="-1" y="-1" width="3" height="3"><feOffset dx="25"/></filter><filter id="b" x="-1" y="-1" width="3" height="3"><feOffset dy="25"/></filter>' \
        + rect(50, 50, 100, 50, 'fill="%s"' % RED, ' filter="url(#a) url(#b)"') + MARK, rect(75, 75, 100, 50, 'fill="%s"' % RED) + MARK
    yield 'on_group', '<filter id="f" x="-1" y="-1" width="3" height="3"><feOffset dx="25"/></filter><g filter="url(#f)">%s%s</g>' % (rect(50, 50, 50, 50, 'fill="%s"' % RED), rect(100, 50, 50, 50, 'fill="%s"' % BLUE)) + MARK, \
        rect(75, 50, 50, 50, 'fill="%s"' % RED) + rect(125, 50, 50, 50, 'fill="%s"' % BLUE) + MARK
    yield 'with_clip_and_opacity', '<clipPath id="c"><rect x="0" y="0" width="100" height="200"/></clipPath><filter id="f" x="-1" y="-1" width="3" height="3"><feOffset dx="25"/></filter>' \
        + rect(50, 50, 100, 50, 'fill="%s"' % RED, ' filter="url(#f)" clip-path="url(#c)" opacity=".5"') + MARK, rect(75, 50, 25, 50, paint(rgb(RED), .5)) + MARK
    yield 'with_mask', '<mask id="m"><rect x="0" y="0" width="100" height="200" fill="#fff"/></mask><filter id="f" x="-1" y="-1" width="3" height="3"><feOffset dx="25"/></filter>' \
        + rect(50, 50, 100, 50, 'fill="%s"' % RED, ' filter="url(#f)" mask="url(#m)"') + MARK, rect(75, 50, 25, 50, 'fill="%s"' % RED) + MARK
    yield 'turned', '<filter id="f" x="-1" y="-1" width="3" height="3"><feOffset dx="25"/></filter><g transform="rotate(90 100 100)">%s</g>' % rect(50, 50, 100, 50, 'fill="%s"' % RED, ' filter="url(#f)"') + MARK, \
        '<g transform="rotate(90 100 100)">%s</g>' % rect(75, 50, 100, 50, 'fill="%s"' % RED) + MARK
    yield 'use', '<defs><rect id="r" width="100" height="50" fill="%s"/></defs><filter id="f" x="-1" y="-1" width="3" height="3"><feOffset dx="25"/></filter><use href="#r" x="50" y="50" filter="url(#f)"/>' % RED + MARK, \
        rect(75, 50, 100, 50, 'fill="%s"' % RED) + MARK


def colours():
    """Colour changes on flat colours: the spec's formulas, worked out here"""
    c = rgb(RED)
    box = lambda: rect(50, 50, 100, 50, 'fill="%s"' % RED, ' filter="url(#f)"')
    for space, linear in (('sRGB', False), ('linearRGB', True)):
        f = '<filter id="f" x="0" y="0" width="1" height="1" color-interpolation-filters="%s">%%s</filter>' % space
        for name, prim, m in (('saturate', '<feColorMatrix type="saturate" values=".3"/>', saturate(.3)),
                              ('hue', '<feColorMatrix type="hueRotate" values="120"/>', hue_rotate(120)),
                              ('matrix', '<feColorMatrix values="0 0 1 0 0  0 1 0 0 .1  1 0 0 0 0  0 0 0 .6 0"/>', [[0, 0, 1, 0, 0], [0, 1, 0, 0, .1], [1, 0, 0, 0, 0], [0, 0, 0, .6, 0]])):
            got, a = times(m, [lin(v) for v in c] if linear else c)
            yield '%s_%s' % (name, space), f % prim + box() + MARK, rect(50, 50, 100, 50, paint([srgb(v) for v in got] if linear else got, a)) + MARK
        l2a = 0.2125 * c[0] + 0.7154 * c[1] + 0.0721 * c[2] if not linear else 0.2125 * lin(c[0]) + 0.7154 * lin(c[1]) + 0.0721 * lin(c[2])
        yield 'luminance_%s' % space, f % '<feColorMatrix type="luminanceToAlpha"/>' + box() + MARK, rect(50, 50, 100, 50, paint([0, 0, 0], l2a)) + MARK
        table = lambda v, t: t[-1] if v >= 1 else t[int(v * (len(t) - 1))] + (v * (len(t) - 1) - int(v * (len(t) - 1))) * (t[int(v * (len(t) - 1)) + 1] - t[int(v * (len(t) - 1))])
        funcs = lambda k: [q(table(k[0], [1, .2, .6])), [0, .5, 1][min(int(k[1] * 3), 2)], q(0.8 * k[2] ** 2 + .1)]
        yield 'transfer_%s' % space, f % '<feComponentTransfer><feFuncR type="table" tableValues="1 .2 .6"/><feFuncG type="discrete" tableValues="0 .5 1"/>' \
            '<feFuncB type="gamma" amplitude=".8" exponent="2" offset=".1"/><feFuncA type="linear" slope=".5" intercept=".2"/></feComponentTransfer>' + box() + MARK, \
            rect(50, 50, 100, 50, paint(through(c, funcs, linear), .7)) + MARK
        b = rgb(BLUE)
        for mode, fn in (('multiply', lambda s, d: s * d), ('screen', lambda s, d: s + d - s * d), ('darken', min), ('lighten', max),
                         ('difference', lambda s, d: abs(s - d)), ('exclusion', lambda s, d: s + d - 2 * s * d)):
            got = through(c, lambda x: [fn(x[k], (q(lin(b[k])) if linear else b[k])) for k in range(3)], linear)
            yield 'blend_%s_%s' % (mode, space), f % ('<feFlood flood-color="%s" result="b"/><feBlend in="SourceGraphic" in2="b" mode="%s"/>' % (BLUE, mode)) + box() + MARK, \
                rect(50, 50, 100, 50, paint(got)) + MARK
    for op, want in (('over', rect(50, 50, 100, 50, 'fill="%s"' % BLUE) + rect(100, 75, 100, 50, 'fill="%s"' % RED)),
                     ('in', rect(100, 75, 50, 25, 'fill="%s"' % RED)),
                     ('out', rect(150, 75, 50, 50, 'fill="%s"' % RED) + rect(100, 100, 50, 25, 'fill="%s"' % RED)),
                     ('atop', rect(50, 50, 100, 50, 'fill="%s"' % BLUE) + rect(100, 75, 50, 25, 'fill="%s"' % RED)),
                     ('xor', rect(50, 50, 50, 50, 'fill="%s"' % BLUE) + rect(100, 50, 50, 25, 'fill="%s"' % BLUE) + rect(150, 75, 50, 50, 'fill="%s"' % RED) + rect(100, 100, 50, 25, 'fill="%s"' % RED))):
        yield 'composite_' + op, '<filter id="f" filterUnits="userSpaceOnUse" x="0" y="0" width="400" height="200" primitiveUnits="userSpaceOnUse" color-interpolation-filters="sRGB">' \
            '<feFlood x="50" y="50" width="100" height="50" flood-color="%s" result="b"/><feFlood x="100" y="75" width="100" height="50" flood-color="%s" result="a"/>' \
            '<feComposite in="a" in2="b" operator="%s" x="0" y="0" width="400" height="200"/></filter>' % (BLUE, RED, op) + rect(0, 0, 1, 1, 'fill="none"', ' filter="url(#f)"') + MARK, want + MARK
    mid = [0.25 * c[k] * rgb(BLUE)[k] + .5 * c[k] + .25 * rgb(BLUE)[k] + .1 for k in range(3)]
    yield 'arithmetic', '<filter id="f" x="0" y="0" width="1" height="1" color-interpolation-filters="sRGB"><feFlood flood-color="%s" result="b"/>' \
        '<feComposite in="SourceGraphic" in2="b" operator="arithmetic" k1=".25" k2=".5" k3=".25" k4=".1"/></filter>' % BLUE + box() + MARK, rect(50, 50, 100, 50, paint(mid)) + MARK
    gray = [0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]] * 3
    sep = [min(.393 * c[0] + .769 * c[1] + .189 * c[2], 1), min(.349 * c[0] + .686 * c[1] + .168 * c[2], 1), min(.272 * c[0] + .534 * c[1] + .131 * c[2], 1)]
    css = (('grayscale(1)', gray, 1), ('sepia(100%)', sep, 1), ('invert(1)', [1 - v for v in c], 1), ('invert(.25)', [.25 + .5 * v for v in c], 1),
           ('brightness(.5)', [v * .5 for v in c], 1), ('contrast(2)', [min(max(2 * v - .5, 0), 1) for v in c], 1), ('opacity(.4)', c, .4),
           ('saturate(0)', times(saturate(0), c)[0], 1), ('hue-rotate(90deg)', times(hue_rotate(90), c)[0], 1), ('hue-rotate(.25turn)', times(hue_rotate(90), c)[0], 1),
           ('grayscale(2)', gray, 1), ('opacity(-1)', c, 1), ('brightness(.5) invert(1)', [1 - v * .5 for v in c], 1))
    for i, (fn, got, a) in enumerate(css):
        yield 'css_%d' % i, rect(50, 50, 100, 50, 'fill="%s"' % RED, ' style="filter:%s"' % fn) + MARK, rect(50, 50, 100, 50, paint(got, a)) + MARK
    yield 'css_shadow', rect(50, 50, 100, 50, 'fill="%s"' % RED, ' style="filter:drop-shadow(25px 25px 0 rgba(0,0,0,.5))"') + MARK, \
        rect(75, 75, 100, 50, paint([0, 0, 0], .5)) + rect(50, 50, 100, 50, 'fill="%s"' % RED) + MARK
    # (a function after a filter works in the space the filter did, as Edge has it)
    yield 'css_after_url', '<filter id="f" x="-1" y="-1" width="3" height="3"><feOffset dx="25"/></filter>' + rect(50, 50, 100, 50, 'fill="%s"' % RED, ' style="filter:url(#f) invert(1)"') + MARK, \
        rect(75, 50, 100, 50, paint([srgb(1 - lin(v)) for v in c])) + MARK
    e = math.radians(30)
    yield 'diffuse_flat', '<filter id="f" x=".25" y=".25" width=".5" height=".5" color-interpolation-filters="sRGB"><feDiffuseLighting diffuseConstant="1" lighting-color="#ffffff">' \
        '<feDistantLight azimuth="0" elevation="30"/></feDiffuseLighting></filter>' + box() + MARK, rect(75, 62.5, 50, 25, paint([math.sin(e)] * 3)) + MARK
    nh = math.sqrt((1 + math.sin(e)) / 2) ** 4
    yield 'specular_flat', '<filter id="f" x=".25" y=".25" width=".5" height=".5" color-interpolation-filters="sRGB"><feSpecularLighting specularConstant="1" specularExponent="4" lighting-color="#ff0000">' \
        '<feDistantLight azimuth="0" elevation="30"/></feSpecularLighting></filter>' + box() + MARK, rect(75, 62.5, 50, 25, paint([1, 0, 0], nh)) + MARK


def passed_over():
    """Filters that do nothing, and those that hide what they're on, as Edge has them"""
    box = lambda f: rect(50, 50, 100, 50, 'fill="%s"' % RED, ' filter="%s"' % f)
    plain = rect(50, 50, 100, 50, 'fill="%s"' % RED) + MARK
    for name, defs, f in (('no_such_filter', '', 'url(#nope)'), ('not_a_filter', '<linearGradient id="f"/>', 'url(#f)'), ('none', '', 'none'),
                          ('blur_of_nothing', '<filter id="f"><feGaussianBlur stdDeviation="0"/></filter>', 'url(#f)'),
                          ('blur_less_than_nothing', '<filter id="f"><feGaussianBlur stdDeviation="-3"/></filter>', 'url(#f)'),
                          ('matrix_too_short', '<filter id="f"><feColorMatrix values="1 2 3"/></filter>', 'url(#f)'),
                          ('morphology_of_nothing', '<filter id="f"><feMorphology radius="0" operator="dilate"/></filter>', 'url(#f)'),
                          ('not_as_css_writes_it', '', 'blur(')):
        yield name, defs + box(f) + MARK, plain
    for name, defs in (('empty', '<filter id="f"/>'), ('unknown_only', '<filter id="f"><feFoo/></filter>'),
                       ('kernel_too_short', '<filter id="f"><feConvolveMatrix kernelMatrix="1 0 0 0 1 0 0 0"/></filter>'),
                       ('area_less_than_nothing', '<filter id="f" width="-1"><feOffset/></filter>'),
                       ('no_octaves', '<filter id="f"><feTurbulence baseFrequency=".05" numOctaves="0"/></filter>')):
        yield name, defs + box('url(#f)') + MARK, MARK
    yield 'line_of_no_height', '<filter id="f"><feOffset/></filter><line x1="25" y1="50" x2="200" y2="50" stroke="%s" stroke-width="25" filter="url(#f)"/>' % RED + MARK, MARK


# ------------------------------------------------------------------------------------------------- pixel by pixel

def gaussian(a, s):
    """a blurred, as Gaussians do (along both ways)"""
    r = int(math.ceil(s * 4))
    k = np.exp(-np.arange(-r, r + 1) ** 2 / (2 * s * s))
    k /= k.sum()
    for axis in (0, 1):
        pad = [(0, 0), (0, 0)]
        pad[axis] = (r, r)
        b = np.pad(a, pad)
        a = sum(k[i] * np.take(b, range(i, i + a.shape[axis]), axis=axis) for i in range(2 * r + 1))
    return a


class Noise:
    """feTurbulence's noise, as the spec's code has it, for many places at once"""

    def __init__(self, seed):
        def rnd(s):
            s = 16807 * (s % 127773) - 2836 * (s // 127773)
            return s + 2147483647 if s <= 0 else s
        if seed <= 0:
            seed = -(seed % 2147483646) + 1
        lat = list(range(256))
        grad = np.zeros((4, 256, 2))
        for k in range(4):
            for i in range(256):
                while True:
                    g = []
                    for _ in range(2):
                        seed = rnd(seed)
                        g.append((seed % 512 - 256) / 256)
                    if g != [0, 0]:
                        break
                grad[k, i] = np.array(g) / math.hypot(*g)
        for i in range(255, 0, -1):
            seed = rnd(seed)
            j = seed % 256
            lat[i], lat[j] = lat[j], lat[i]
        self.lat = np.array(lat * 2 + lat[:2])
        self.grad = np.concatenate([grad, grad, grad[:, :2]], 1)

    def at(self, c, x, y):
        tx, ty = x + 4096, y + 4096
        bx0, by0 = tx.astype(int), ty.astype(int)
        rx0, ry0 = tx - bx0, ty - by0
        bx1, by1 = (bx0 + 1) & 255, (by0 + 1) & 255
        bx0, by0 = bx0 & 255, by0 & 255
        i, j = self.lat[bx0], self.lat[bx1]
        g = self.grad[c]

        def dot(b, u, v):
            return u * g[b, 0] + v * g[b, 1]
        sx, sy = rx0 * rx0 * (3 - 2 * rx0), ry0 * ry0 * (3 - 2 * ry0)
        a = dot(self.lat[i + by0], rx0, ry0) + sx * (dot(self.lat[j + by0], rx0 - 1, ry0) - dot(self.lat[i + by0], rx0, ry0))
        b = dot(self.lat[i + by1], rx0, ry0 - 1) + sx * (dot(self.lat[j + by1], rx0 - 1, ry0 - 1) - dot(self.lat[i + by1], rx0, ry0 - 1))
        return a + sy * (b - a)


def pictures():
    """(name, drawing, what it comes to: red, green, blue on white, as floats; how far it may be off, on most and at all)"""
    n = int(1024 * H / W)
    ys, xs = (np.mgrid[0:n, 0:1024] + 0.5) / SCALE
    inside = ((xs >= 100) & (xs < 300) & (ys >= 50) & (ys < 150)).astype(float)

    def on_white(colour, a):
        return np.stack([255 * (1 - a) + 255 * c * a for c in colour], 2)
    for s in (1, 4, 10):
        a = gaussian(inside, s * SCALE)
        yield 'blur_%d' % s, '<filter id="f" x="-1" y="-1" width="3" height="3" color-interpolation-filters="sRGB"><feGaussianBlur stdDeviation="%d"/></filter>' % s \
            + rect(100, 50, 200, 100, 'fill="%s"' % RED, ' filter="url(#f)"'), on_white(rgb(RED), a), 2, 12  # (three box blurs, as the spec allows)
    a = gaussian(inside, 5 * SCALE)
    yield 'css_blur', rect(100, 50, 200, 100, 'fill="%s"' % RED, ' style="filter:blur(5px)"'), on_white(rgb(RED), a), 2, 12
    noise = Noise(7)
    for kind, f in (('fractalNoise', .04), ('turbulence', .02)):  # (its alpha: its colours, kept premultiplied, lose much where it's clear)
        total = 0
        for octave in range(3):
            v = noise.at(3, xs * f * 2 ** octave, ys * f * 2 ** octave)
            total = total + (v if kind == 'fractalNoise' else abs(v)) / 2 ** octave
        r = np.clip((total + 1) / 2 if kind == 'fractalNoise' else total, 0, 1)
        yield 'turbulence_' + kind, '<filter id="f" filterUnits="userSpaceOnUse" x="0" y="0" width="400" height="200" color-interpolation-filters="sRGB">' \
            '<feTurbulence type="%s" baseFrequency="%g" numOctaves="3" seed="7"/><feColorMatrix values="0 0 0 1 0  0 0 0 1 0  0 0 0 1 0  0 0 0 0 1"/></filter>' % (kind, f) \
            + rect(0, 0, 1, 1, 'fill="none"', ' filter="url(#f)"'), np.stack([r * 255] * 3, 2), 1.5, 12
    a = inside.copy()
    k = np.zeros_like(a)
    for dx in range(-2, 3):
        k += np.roll(a, dx, 1)
    a = np.clip(k / 5, 0, 1)
    yield 'convolve', '<filter id="f" x="-1" y="-1" width="3" height="3" color-interpolation-filters="sRGB"><feConvolveMatrix order="5 1" kernelMatrix="1 1 1 1 1"/></filter>' \
        + rect(100, 50, 200, 100, 'fill="%s"' % RED, ' filter="url(#f)"'), on_white(rgb(RED), a), 0.5, 3


def compare(gvg, folder, name, body, want, mean_most, most):
    got, why = decode(gvg, os.path.join(folder, name + '.svg'), drawing(body))
    if got is None:
        return why
    if got.shape != want.shape:
        return 'drawn at another size'
    d = np.abs(got - want).max(2)
    if d.mean() > mean_most or d.max() > most:
        return 'off by %.2f on most, %.0f at all' % (d.mean(), d.max())
    return None


# ------------------------------------------------------------------------------------------------- far too much of it

def heavy():
    red = ALL % 'red'
    yield 'blur_far', '<filter id="f"><feGaussianBlur stdDeviation="1e9"/></filter><rect width="400" height="200" fill="red" filter="url(#f)"/>' + red
    yield 'blur_wide_area', '<filter id="f" filterUnits="userSpaceOnUse" x="-1e9" y="-1e9" width="2e9" height="2e9"><feGaussianBlur stdDeviation="50"/></filter>' \
        '<rect width="400" height="200" fill="red" filter="url(#f)"/>'
    yield 'morphology_far', '<filter id="f"><feMorphology radius="1e9 3" operator="dilate"/></filter><rect width="400" height="200" fill="red" filter="url(#f)"/>' + red
    yield 'convolve_large', '<filter id="f"><feConvolveMatrix order="64" kernelMatrix="%s"/></filter><rect width="400" height="200" fill="red" filter="url(#f)"/>' % ' '.join(['1'] * 4096) + red
    yield 'turbulence_octaves', '<filter id="f"><feTurbulence baseFrequency=".05" numOctaves="1000000"/></filter><rect width="400" height="200" fill="red" filter="url(#f)"/>'
    yield 'turbulence_far', '<filter id="f"><feTurbulence baseFrequency="1e30" seed="-1e30"/><feOffset dx="1e30"/></filter><rect width="400" height="200" fill="red" filter="url(#f)"/>' + red
    yield 'primitives_many', '<filter id="f">%s</filter><rect width="400" height="200" fill="red" filter="url(#f)"/>' % ('<feGaussianBlur stdDeviation="3"/><feOffset dx="1"/>' * 3000) + red
    yield 'filters_many', '<filter id="f"><feGaussianBlur stdDeviation="2"/></filter>' + ''.join('<rect x="%d" width="200" height="200" fill="red" filter="url(#f)"/>' % (i % 200) for i in range(3000))
    yield 'filters_deep', '<filter id="f"><feGaussianBlur stdDeviation="1"/></filter>' + '<g filter="url(#f)">' * 190 + red + '</g>' * 190
    yield 'image_of_itself', '<filter id="f"><feImage href="#a"/></filter><g id="a" filter="url(#f)">%s</g>' % red
    yield 'images_round', '<filter id="f"><feImage href="#b"/></filter><filter id="g"><feImage href="#a"/></filter><g id="a" filter="url(#f)">%s</g><g id="b" filter="url(#g)">%s</g>' % (red, red)
    yield 'use_in_itself', '<filter id="f"><feOffset dx="5"/></filter><g id="a" filter="url(#f)"><rect width="40" height="40" fill="red"/><use href="#a" x="50"/></g>'
    yield 'lighting_tall', '<filter id="f"><feDiffuseLighting surfaceScale="1e30"><fePointLight z="1e30"/></feDiffuseLighting><feDisplacementMap in2="SourceGraphic" scale="1e30"/></filter>' \
        '<rect width="400" height="200" fill="red" filter="url(#f)"/>' + '<rect width="9" height="9"/>'
    yield 'css_far', '<rect width="400" height="200" fill="red" style="filter:blur(1e30px) drop-shadow(1e9px 0 1e9px red) hue-rotate(1e30turn) brightness(1e30)"/>' + red


def too_much(gvg, folder, name, body, size):
    start = time.perf_counter()
    a, why = decode(gvg, os.path.join(folder, 'heavy_%s.svg' % name), drawing(body, size))
    took = time.perf_counter() - start
    if a is None:
        return why, took
    return ('it took %.1f s' % took if took > 14 else None if (a.min(2) < 250).any() else 'nothing shows'), took


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
    ap.add_argument('--out', default=os.path.join(ROOT, 'build', 'svgfilter'))
    ap.add_argument('--only')
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    gvg, only = os.path.abspath(args.gvg), args.only.split(',') if args.only else None
    done = bad = 0
    for name, got, want in [*placed(), *colours(), *passed_over()]:
        if only and name not in only:
            continue
        done += 1
        why = check(gvg, args.out, name, got, want)
        if why:
            print('  %s: %s' % (name, why), flush=True)
            bad += 1
    print('%d drawings with filters, %d as made by hand, %d wrong' % (done, done - bad, bad), flush=True)
    n = off = 0
    for name, body, want, mean_most, most in pictures():
        if only and name not in only:
            continue
        n += 1
        why = compare(gvg, args.out, name, body, want, mean_most, most)
        if why:
            print('  %s: %s' % (name, why), flush=True)
            off += 1
    print('%d blurs, turbulences and convolutions, %d as worked out here, %d wrong' % (n, n - off, off), flush=True)
    m = wrong = 0
    longest = 0
    for name, body in heavy():
        for size in ((W, H), (W * 20, H * 20)):
            label = name + ('' if size[0] == W else '_large')
            if only and label not in only:
                continue
            m += 1
            why, took = too_much(gvg, args.out, label, body, size)
            longest = max(longest, took)
            if why:
                print('  %s: %s' % (label, why), flush=True)
                wrong += 1
    print('%d with far too much of them, %d done in time (the longest in %.1f s), %d wrong' % (m, m - wrong, longest, wrong))
    return 1 if bad or off or wrong else 0


if __name__ == '__main__':
    sys.exit(main())
