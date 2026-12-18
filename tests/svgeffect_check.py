#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""svgeffect_check.py - masks, patterns, markers and see-through gradients in SVGs. Each drawing here is made twice: with
them, and the way this script says it comes out, in shapes, clips, gradients and opacities that Direct2D knows by itself.
The player draws both, and they have to look the same. Then come drawings that use them without end, or far too often:
those have to be done in time, whatever they show.

    py -3.11 tests\\svgeffect_check.py [--gvg EXE] [--out DIR] [--random N] [--only NAME,...]
"""
import argparse
import math
import os
import random
import struct
import subprocess
import sys
import time
import zlib

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
W, H = 400, 200
ALL = '<rect width="400" height="200" fill="%s"/>'


def drawing(body, size=(W, H)):
    return ('<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="%d" height="%d" '
            'viewBox="0 0 %d %d">%s</svg>' % (*size, W, H, body))


def decode(gvg, path, text, limit=30):
    """The picture on white, as floats: (pixels, None) or (None, why not)"""
    out = path[:-4] + '.bin'
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([gvg, '--decode', path, out], capture_output=True, timeout=limit)
    if not os.path.exists(out):
        return None, 'not drawn: ' + r.stderr.decode('utf-8', 'replace').strip()[-120:]
    with open(out, 'rb') as f:
        d = f.read()
    os.remove(out)
    w, h = struct.unpack_from('<II', d)
    p = np.frombuffer(d, np.uint8, w * h * 4, 12).reshape(h, w, 4).astype(float)
    a = p[..., 3:] / 255
    return p[..., :3] * a + 255 * (1 - a), None


def unlike(a, b):
    """How far each pixel of a is from all those around the same place in b"""
    h, w = a.shape[:2]
    pad = np.pad(b, ((1, 1), (1, 1), (0, 0)), 'edge')
    best = np.full((h, w), 999.0)
    for dy in range(3):
        for dx in range(3):
            best = np.minimum(best, np.abs(a - pad[dy:dy + h, dx:dx + w]).max(2))
    return best


def flat(b):
    """Where nothing changes for two pixels round"""
    h, w = b.shape[:2]
    pad = np.pad(b, ((2, 2), (2, 2), (0, 0)), 'edge')
    most = np.zeros((h, w))
    for dy in range(5):
        for dx in range(5):
            most = np.maximum(most, np.abs(b - pad[dy:dy + h, dx:dx + w]).max(2))
    return most < 2


def check(gvg, folder, name, got, want):
    a, why = decode(gvg, os.path.join(folder, name + '.svg'), drawing(got))
    b, why2 = decode(gvg, os.path.join(folder, name + '_byhand.svg'), drawing(want))
    if a is None or b is None:
        return why or why2
    if a.shape != b.shape:
        return 'drawn at another size'
    if (b.min(2) > 250).all():
        return 'nothing to compare'
    off = int((unlike(a, b) > 80).sum() + (unlike(b, a) > 80).sum())  # (a tile's edges may be a little softer)
    if off > 60:
        return '%d pixels look different' % off
    # flat stretches have to be of the same colour, not just nearly
    off = np.abs(a - b).max(2)[flat(a) & flat(b)]
    return 'colours are off by %.1f' % np.median(off[off > 3]) if (off > 3).mean() > 0.01 else None


# -------------------------------------------------------------------------------------------------------- by hand

def matrix(*m):
    return 'matrix(%s)' % ' '.join('%.9g' % v for v in m)


def arrow(x, y, degrees, scale, inner, ref=(0, 0), clip=None):
    """What a marker shows at x, y"""
    a = math.radians(degrees)
    c, s = math.cos(a) * scale, math.sin(a) * scale
    m = matrix(c, s, -s, c, x - c * ref[0] + s * ref[1], y - s * ref[0] - c * ref[1])
    if not clip:
        return '<g transform="%s">%s</g>' % (m, inner)
    return ('<g transform="%s"><clipPath id="by%d"><rect width="%g" height="%g"/></clipPath><g clip-path="url(#by%d)">%s</g></g>'
            % (m, clip[2], clip[0], clip[1], clip[2], inner))


def tiles(shape, w, h, inner, transform='', x=0, y=0, over=None, each=lambda s: s):
    """A pattern: its tile's content again and again (whatever of it lies in the tile), within a shape"""
    x0, y0, x1, y1 = over or (0, 0, W, H)
    s = '<clipPath id="shape">%s</clipPath><g clip-path="url(#shape)"><g transform="%s">' % (shape, transform)
    for j in range(math.floor((y0 - y) / h) - 1, math.ceil((y1 - y) / h) + 1):
        for i in range(math.floor((x0 - x) / w) - 1, math.ceil((x1 - x) / w) + 1):
            s += '<g transform="%s">%s</g>' % (matrix(1, 0, 0, 1, x + i * w, y + j * h), each(inner))
    return s + '</g></g>'


def turn(a, b):
    """The direction half way between two, the short way round; right back goes to the left"""
    d = (b - a) % 360
    return a + (d / 2 if d < 180 - 1e-7 else d / 2 - 180)


def directions(points, closed):
    """The way markers point on straight lines"""
    n = len(points)
    way = [math.degrees(math.atan2(points[(i + 1) % n][1] - points[i][1], points[(i + 1) % n][0] - points[i][0]))
           for i in range(n)]
    if closed:
        return [turn(way[i - 1], way[i]) for i in range(n)]
    return [way[0]] + [turn(way[i - 1], way[i]) for i in range(1, n - 1)] + [way[n - 2]]


def png(w, h, rows):
    def chunk(kind, d):
        return struct.pack('>I', len(d)) + kind + d + struct.pack('>I', zlib.crc32(kind + d))
    import base64
    d = (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0))
         + chunk(b'IDAT', zlib.compress(b''.join(b'\0' + r for r in rows))) + chunk(b'IEND', b''))
    return 'data:image/png;base64,' + base64.b64encode(d).decode()


# ------------------------------------------------------------------------------------------------------ the drawings

def masks():
    white = '<mask id="m">%s</mask>' % (ALL % 'white')
    scene = ('<circle cx="90" cy="90" r="60" fill="teal"/><path d="M30 20L370 180" stroke="#c60" stroke-width="9"/>'
             '<g transform="rotate(20 300 80)"><rect x="250" y="40" width="90" height="70" fill="navy" opacity=".5"/></g>')
    yield 'mask_white', white + '<g mask="url(#m)">%s</g>' % scene, scene
    yield 'mask_black', ALL % 'teal' + '<mask id="m">%s</mask><g mask="url(#m)">%s</g>' % (ALL % 'black', scene), ALL % 'teal'
    yield 'mask_missing', '<g mask="url(#m)">%s</g>' % scene, scene
    yield 'mask_grey', '<mask id="m">%s</mask><g mask="url(#m)">%s</g>' % (ALL % '#808080', scene), '<g opacity=".502">%s</g>' % scene
    # how much of it each colour lets through
    bars, plain = '', ''
    for i, (colour, much) in enumerate((('red', .2126), ('lime', .7152), ('blue', .0722), ('yellow', .9278), ('#336699', .2126 * .2 + .7152 * .4 + .0722 * .6))):
        bars += '<rect x="%d" width="80" height="200" fill="%s"/>' % (i * 80, colour)
        plain += '<rect x="%d" width="80" height="200" fill="#000" opacity="%g"/>' % (i * 80, much)
    yield 'mask_colours', '<mask id="m">%s</mask><g mask="url(#m)">%s</g>' % (bars, ALL % 'black'), plain
    yield 'mask_alpha', ('<mask id="m" style="mask-type:alpha"><rect width="200" height="200" fill="black"/><rect x="200" width="200" height="200" fill="blue" opacity=".3"/></mask>'
                         '<g mask="url(#m)">%s</g>' % (ALL % 'teal')), '<rect width="200" height="200" fill="teal"/><rect x="200" width="200" height="200" fill="teal" opacity=".3"/>'
    yield 'mask_shape', '<mask id="m"><circle cx="200" cy="100" r="80" fill="white"/></mask><g mask="url(#m)">%s</g>' % scene, \
        '<clipPath id="c"><circle cx="200" cy="100" r="80"/></clipPath><g clip-path="url(#c)">%s</g>' % scene
    ramp = '<linearGradient id="%s"%s>%s</linearGradient>'
    yield 'mask_ramp', (ramp % ('g', '', '<stop stop-color="white"/><stop offset="1" stop-color="black"/>')
                        + '<mask id="m">%s</mask><rect width="400" height="200" fill="red" mask="url(#m)"/>' % (ALL % 'url(#g)')), \
        ramp % ('g', '', '<stop stop-color="red"/><stop offset="1" stop-color="red" stop-opacity="0"/>') + ALL % 'url(#g)'
    # its region: a tenth more than the box each way unless something's said; in the units of what it's on
    yield 'mask_region', white + '<circle cx="200" cy="100" r="50" fill="none" stroke="teal" stroke-width="60" mask="url(#m)"/>', \
        '<clipPath id="c"><rect x="140" y="40" width="120" height="120"/></clipPath><circle cx="200" cy="100" r="50" fill="none" stroke="teal" stroke-width="60" clip-path="url(#c)"/>'
    region = '<mask id="m" maskUnits="userSpaceOnUse" x="20" y="10" width="100" height="90">%s</mask>' % (ALL % 'white')
    yield 'mask_userspace', region + '<g transform="translate(40 30) rotate(10)" mask="url(#m)">%s</g>' % (ALL % 'teal'), \
        '<rect x="20" y="10" width="100" height="90" transform="translate(40 30) rotate(10)" fill="teal"/>'
    yield 'mask_percent', '<mask id="m" maskUnits="userSpaceOnUse" x="10%" y="25%" width="50%" height="50%"><rect width="100%" height="100%" fill="white"/></mask>' + '<g mask="url(#m)">%s</g>' % (ALL % 'teal'), \
        '<rect x="40" y="50" width="200" height="100" fill="teal"/>'
    yield 'mask_content_box', '<mask id="m" maskContentUnits="objectBoundingBox"><rect width=".5" height="1" fill="white"/></mask><rect x="100" y="20" width="200" height="160" fill="teal" mask="url(#m)"/>', \
        '<rect x="100" y="20" width="100" height="160" fill="teal"/>'
    yield 'mask_use', region + '<defs><rect id="r" width="400" height="200" fill="teal"/></defs><use href="#r" x="50" y="60" mask="url(#m)"/>', \
        '<rect x="70" y="70" width="100" height="90" fill="teal"/>'
    yield 'mask_inner_svg', region + '<svg x="50" y="20" width="200" height="100" viewBox="0 0 400 200" mask="url(#m)">%s</svg>' % (ALL % 'teal'), \
        '<rect x="60" y="25" width="50" height="45" fill="teal"/>'
    yield 'mask_in_mask', white.replace('"m"', '"a"').replace('400', '200') + '<mask id="m"><circle cx="200" cy="100" r="90" fill="white" mask="url(#a)"/></mask>' + '<g mask="url(#m)">%s</g>' % (ALL % 'teal'), \
        '<path d="M200 10A90 90 0 0 0 200 190Z" fill="teal"/>'
    yield 'mask_opacity_clip', white + '<clipPath id="c"><rect x="50" width="200" height="150"/></clipPath><g mask="url(#m)" clip-path="url(#c)" opacity=".4">%s</g>' % scene, \
        '<clipPath id="c"><rect x="50" width="200" height="150"/></clipPath><g clip-path="url(#c)" opacity=".4">%s</g>' % scene
    yield 'mask_image', white + '<image x="20" y="20" width="200" height="150" xlink:href="%s" mask="url(#m)"/>' % png(2, 2, [bytes([255, 0, 0, 255] * 2)] * 2), \
        '<rect x="45" y="20" width="150" height="150" fill="red"/>'
    text = '<text x="20" y="120" font-family="Arial" font-size="90" fill="navy"%s>Masked</text>'
    yield 'mask_text', white + text % ' mask="url(#m)"', text % ''
    yield 'mask_css', '<style>.a{mask:url(#m)}</style><mask id="m"><rect width="150" height="200" fill="white"/></mask><g class="a">%s</g>' % (ALL % 'teal'), \
        '<rect width="150" height="200" fill="teal"/>'


def patterns():
    inner = '<rect width="12" height="10" fill="#36c"/><circle cx="20" cy="22" r="6" fill="red"/>'
    blob = '<path d="M40 30C150 -20 200 120 380 20L350 180L60 150Z"%s/>'
    pattern = '<pattern id="p" patternUnits="userSpaceOnUse" width="30" height="32"%s>%s</pattern>'
    yield 'pattern', pattern % ('', inner) + blob % ' fill="url(#p)"', tiles(blob % '', 30, 32, inner)
    yield 'pattern_place', pattern % (' x="7" y="-5"', inner) + blob % ' fill="url(#p)"', tiles(blob % '', 30, 32, inner, x=7, y=-5)
    for name, t in (('turn', 'rotate(30)'), ('scale', 'scale(.5 1.7)'), ('skew', 'translate(9 4) skewX(25)')):
        yield 'pattern_' + name, pattern % (' patternTransform="%s"' % t, inner) + blob % ' fill="url(#p)"', \
            tiles(blob % '', 30, 32, inner, transform=t, over=(-400, -400, 900, 600))
    yield 'pattern_flat', pattern % ('', '<rect width="30" height="32" fill="teal"/>') + blob % ' fill="url(#p)"', blob % ' fill="teal"'
    yield 'pattern_see_through', pattern % ('', '<rect width="30" height="32" fill="teal" opacity=".5"/>') + blob % ' fill="url(#p)" opacity=".5"', blob % ' fill="teal" opacity=".25"'
    yield 'pattern_fill_opacity', pattern % ('', '<rect width="30" height="32" fill="teal"/>') + blob % ' fill="url(#p)" fill-opacity=".3"', blob % ' fill="teal" opacity=".3"'
    yield 'pattern_box', '<pattern id="p" width=".25" height=".5"><rect width="30" height="20" fill="navy"/></pattern><rect x="40" y="20" width="320" height="160" fill="url(#p)"/>', \
        ''.join('<rect x="%d" y="%d" width="30" height="20" fill="navy"/>' % (40 + 80 * i, 20 + 80 * j) for i in range(4) for j in range(2))
    yield 'pattern_content_box', '<pattern id="p" width=".5" height="1" patternContentUnits="objectBoundingBox"><rect width=".25" height=".5" fill="navy"/></pattern><rect x="40" y="20" width="320" height="160" fill="url(#p)"/>', \
        '<rect x="40" y="20" width="80" height="80" fill="navy"/><rect x="200" y="20" width="80" height="80" fill="navy"/>'
    yield 'pattern_viewbox', '<pattern id="p" patternUnits="userSpaceOnUse" width="80" height="40" viewBox="0 0 10 10"><rect width="10" height="10" fill="navy"/></pattern>' + ALL % 'url(#p)', \
        ''.join('<rect x="%d" y="0" width="40" height="200" fill="navy"/>' % (20 + 80 * i) for i in range(5))
    yield 'pattern_links', pattern % ('', inner) + '<pattern id="q" href="#p" patternTransform="scale(1.5)"/>' + blob % ' fill="url(#q)"', tiles(blob % '', 30, 32, inner, transform='scale(1.5)')
    yield 'pattern_fallback', '<rect width="190" height="190" fill="url(#no) teal"/><rect x="200" width="190" height="190" fill="url(#no)" stroke="red"/>', \
        '<rect width="190" height="190" fill="teal"/><rect x="200" width="190" height="190" fill="none" stroke="red"/>'
    stripes = pattern % (' patternTransform="scale(1 99)"', '<rect width="30" height="32" fill="navy"/>')
    yield 'pattern_stroke', stripes + '<path d="M30 150L200 40L370 150" fill="#eee" stroke="url(#p)" stroke-width="24" stroke-linejoin="round"/>', \
        '<path d="M30 150L200 40L370 150" fill="#eee" stroke="navy" stroke-width="24" stroke-linejoin="round"/>'
    yield 'pattern_handed_down', pattern % ('', inner) + '<g fill="url(#p)"><g transform="translate(5 9)">%s</g></g>' % blob % '', \
        '<g transform="translate(5 9)">%s</g>' % tiles(blob % '', 30, 32, inner)
    yield 'pattern_in_pattern', pattern % ('', '<rect width="30" height="32" fill="teal"/>') + '<pattern id="q" patternUnits="userSpaceOnUse" width="50" height="50"><rect width="25" height="50" fill="url(#p)"/></pattern>' + ALL % 'url(#q)', \
        ''.join('<rect x="%d" width="25" height="200" fill="teal"/>' % (50 * i) for i in range(8))
    half = '<pattern id="p" width="1" height="1" patternContentUnits="objectBoundingBox"><rect width="1" height="1" fill="navy"/></pattern>'
    text = '<text x="20" y="120" font-family="Arial" font-size="90" fill="%s">Filled</text>'
    yield 'pattern_text', half + text % 'url(#p)', text % 'navy'


def markers():
    head = '<path d="M0 0L10 5L0 10z" fill="%s"/>'
    zigzag = [(40, 160), (110, 40), (180, 150), (180, 60), (330, 60), (200, 120)]
    line = '<polyline points="%s" fill="none" stroke="teal" stroke-width="4"%%s/>' % ' '.join('%d,%d' % p for p in zigzag)
    three = ''.join('<marker id="%s" markerWidth="10" markerHeight="10" refX="5" refY="5" orient="auto">%s</marker>' % (i, head % c)
                    for i, c in (('s', 'red'), ('m', 'navy'), ('e', 'green')))
    ends = ' marker-start="url(#s)" marker-mid="url(#m)" marker-end="url(#e)"'
    way = directions(zigzag, False)
    colours = ['red'] + ['navy'] * 4 + ['green']
    by_hand = lambda scale=4, ref=(5, 5): ''.join(arrow(*p, d, scale, head % c, ref) for p, d, c in zip(zigzag, way, colours))
    yield 'marker', three + line % ends, line % '' + by_hand()
    yield 'marker_style', three.replace('"s"', '"a"') + line % ' style="marker:url(#m)"', \
        line % '' + ''.join(arrow(*p, d, 4, head % 'navy', (5, 5)) for p, d in zip(zigzag, way))
    yield 'marker_units', three.replace('<marker', '<marker markerUnits="userSpaceOnUse"') + line % ends, line % '' + by_hand(1)
    yield 'marker_viewbox', three.replace('markerWidth="10" markerHeight="10"', 'markerWidth="5" markerHeight="5" viewBox="0 0 10 10"') + line % ends, line % '' + by_hand(2)
    yield 'marker_reverse', three.replace('"auto"', '"auto-start-reverse"') + line % ends, \
        line % '' + ''.join(arrow(*p, d, 4, head % c, (5, 5)) for p, d, c in zip(zigzag, [way[0] + 180] + way[1:], colours))
    yield 'marker_angle', three.replace('"auto"', '"-30"') + line % ends, line % '' + ''.join(arrow(*p, -30, 4, head % c, (5, 5)) for p, c in zip(zigzag, colours))
    polygon = line.replace('polyline', 'polygon')
    way = directions(zigzag, True)
    yield 'marker_closed', three + polygon % ends, \
        polygon % '' + ''.join(arrow(*p, d, 4, head % c, (5, 5)) for p, d, c in zip(zigzag + zigzag[:1], way + way[:1], colours[:-1] + ['navy', 'green']))
    big = '<marker id="s" markerWidth="6" markerHeight="4" orient="auto"%s><circle cx="3" cy="3" r="3" fill="red"/></marker>'
    short = '<path d="M60 60H200V150" fill="none" stroke="teal" stroke-width="8" marker-mid="url(#s)"/>'
    bare = short.replace(' marker-mid="url(#s)"', '')
    yield 'marker_cut_off', big % '' + short, bare + arrow(200, 60, 45, 8, '<circle cx="3" cy="3" r="3" fill="red"/>', clip=(6, 4, 1))
    yield 'marker_overflow', big % ' overflow="visible"' + short, bare + arrow(200, 60, 45, 8, '<circle cx="3" cy="3" r="3" fill="red"/>')
    arc = '<path d="M60 150A80 80 0 0 1 220 150C220 60 300 60 380 60" fill="none" stroke="teal" stroke-width="4"%s/>'
    yield 'marker_curves', three + arc % ends, arc % '' + arrow(60, 150, -90, 4, head % 'red', (5, 5)) \
        + arrow(220, 150, turn(90, -90), 4, head % 'navy', (5, 5)) + arrow(380, 60, 0, 4, head % 'green', (5, 5))
    yield 'marker_paints', '<marker id="e" markerWidth="10" markerHeight="10" refX="5" refY="5" orient="auto"><path d="M0 0L10 5L0 10z" fill="context-stroke"/></marker><path d="M50 100H300" stroke="#c60" stroke-width="6" marker-end="url(#e)"/>', \
        '<path d="M50 100H300" stroke="#c60" stroke-width="6"/>' + arrow(300, 100, 0, 6, head % '#c60', (5, 5))
    yield 'marker_none', three + '<g%s><rect x="40" y="40" width="200" height="90" fill="none" stroke="teal" stroke-width="6"/><text x="260" y="100" font-size="40" font-family="Arial">Text</text></g>' % ends, \
        '<rect x="40" y="40" width="200" height="90" fill="none" stroke="teal" stroke-width="6"/><text x="260" y="100" font-size="40" font-family="Arial">Text</text>'
    yield 'marker_in_mask', three + '<mask id="k"><g stroke="white" fill="none">%s</g></mask>' % (line % ends).replace('teal', 'white').replace('stroke="white"', 'stroke="white"') \
        + '<g mask="url(#k)">%s</g>' % (ALL % 'black'), \
        line.replace('teal', 'black') % '' + ''.join(arrow(*p, d, 4, '<g opacity="%g">%s</g>' % (o, head % 'white'), (5, 5)) for p, d, o in ())  \
        + ''.join(arrow(*p, d, 4, head % 'white', (5, 5)) + arrow(*p, d, 4, '<path d="M0 0L10 5L0 10z" fill="black" opacity="%g"/>' % o, (5, 5))
                  for p, d, o in zip(zigzag, directions(zigzag, False), [.2126] + [.0722 * 128 / 255] * 4 + [.7152 * 128 / 255]))


def gradients():
    stops = '<linearGradient id="%s"><stop stop-color="red" stop-opacity="%g"/><stop offset="1" stop-color="blue" stop-opacity="%g"/></linearGradient>'
    shape = '<path d="M40 30C150 -20 200 120 380 20L350 180L60 150Z"%s/>'
    for name, how in (('opacity', ' opacity=".4"'), ('fill_opacity', ' fill-opacity=".4"'), ('both', ' opacity=".8" fill-opacity=".5"')):
        yield 'gradient_' + name, stops % ('g', 1, 1) + shape % (' fill="url(#g)"' + how), stops % ('h', .4, .4) + shape % ' fill="url(#h)"'
    yield 'gradient_group', stops % ('g', 1, 1) + '<g opacity=".4">%s</g>' % shape % ' fill="url(#g)"', stops % ('h', .4, .4) + shape % ' fill="url(#h)"'
    yield 'gradient_handed_down', stops % ('g', 1, 1) + '<g fill="url(#g)" fill-opacity=".4">%s</g>' % shape % '', stops % ('h', .4, .4) + shape % ' fill="url(#h)"'
    yield 'gradient_stroke', stops % ('g', 1, 1) + shape % ' fill="none" stroke="url(#g)" stroke-width="20" stroke-opacity=".4"', \
        stops % ('h', .4, .4) + shape % ' fill="none" stroke="url(#h)" stroke-width="20"'
    yield 'inner_svg_moved', '<svg x="10" width="100" height="100" viewBox="0 0 10 10" transform="translate(150 20) rotate(15)"><rect width="10" height="10" fill="teal"/></svg>', \
        '<g transform="translate(150 20) rotate(15)"><rect x="10" width="100" height="100" fill="teal"/></g>'


def chance(r):
    """A pattern and markers, as they come"""
    n = lambda a, b: round(r.uniform(a, b), 2)
    colours = ['red', 'navy', 'teal', '#c60', '#4a4', 'purple', '#222']
    w, h = n(14, 60), n(14, 60)
    inner = ''.join('<rect x="%g" y="%g" width="%g" height="%g" fill="%s"/>' % (n(0, w / 2), n(0, h / 2), n(5, w / 2), n(5, h / 2), r.choice(colours))
                    for _ in range(r.randrange(1, 4)))
    t = r.choice(['rotate(%g)' % n(-90, 90), 'scale(%g %g)' % (n(.5, 2), n(.5, 2)), 'skewX(%g)' % n(-30, 30), 'translate(%g %g)' % (n(-50, 50), n(-50, 50))])
    ellipse = '<ellipse cx="%g" cy="%g" rx="%g" ry="%g"%%s/>' % (n(100, 300), n(60, 140), n(40, 100), n(30, 60))
    got = '<pattern id="p" patternUnits="userSpaceOnUse" width="%g" height="%g" patternTransform="%s">%s</pattern>' % (w, h, t, inner) + ellipse % ' fill="url(#p)"'
    want = tiles(ellipse % '', w, h, inner, transform=t, over=(-900, -900, 1200, 1200))
    points = [(n(20, 380), n(20, 180)) for _ in range(r.randrange(2, 7))]
    closed = r.random() < .5 and len(points) > 2
    colour, wide, rw, rh, ref = r.choice(colours), n(1, 5), n(3, 9), n(3, 9), (n(0, 3), n(0, 3))
    d = 'M' + 'L'.join('%g %g' % p for p in points) + ('Z' if closed else '')
    line = '<path d="%s" fill="none" stroke="#888" stroke-width="%g"%%s/>' % (d, wide)
    box = '<path d="M0 0L%g %gL0 %gz" fill="%s"/>' % (rw, rh / 2, rh, colour)
    got += '<marker id="k" markerWidth="9" markerHeight="9" refX="%g" refY="%g" orient="auto">%s</marker>' % (*ref, box) + line % ' style="marker:url(#k)"'
    way = directions(points, closed)
    if closed:
        points, way = points + points[:1], way + way[:1]
    want += line % '' + ''.join(arrow(*p, a, wide, box, ref) for p, a in zip(points, way))
    return got, want


# ------------------------------------------------------------------------------------------------- far too much of it

def levels(n, f):
    return ''.join(f(i) for i in range(1, n + 1))


def heavy():
    white, red = '<mask id="m">%s</mask>' % (ALL % 'white'), ALL % 'red'
    masked = '<rect width="400" height="200" fill="%s" mask="url(#%s)"/>'
    small = '<pattern id="p" width="3" height="3" patternUnits="userSpaceOnUse"><rect width="2" height="2" fill="red"/></pattern>'
    dots = 'M0 0' + ''.join('L%d %d' % (i * 7 % 400, i * 13 % 200) for i in range(200000))
    yield 'mask_in_itself', '<mask id="m">%s</mask>' % masked % ('white', 'm') + masked % ('red', 'm')
    yield 'masks_in_each_other', '<mask id="a">%s</mask><mask id="b">%s</mask>' % (masked % ('white', 'b'), masked % ('white', 'a')) + masked % ('red', 'a')
    yield 'pattern_in_itself', '<pattern id="p" width=".5" height=".5"><rect width="100" height="50" fill="url(#p)" stroke="red"/></pattern>' + ALL % 'url(#p)'
    yield 'patterns_linked_round', '<pattern id="a" href="#b"/><pattern id="b" href="#a"/>' + ALL % 'url(#a)' + '<rect width="9" height="9"/>'
    yield 'marker_in_itself', '<marker id="k" markerWidth="9" markerHeight="9"><path d="M0 0L9 9L0 9" style="marker:url(#k)"/></marker><path d="M10 10L100 100L200 20" stroke="red" style="marker:url(#k)"/>'
    yield 'use_in_itself', white + '<g id="a" mask="url(#m)"><rect width="40" height="40"/><use href="#a" x="50"/></g>'
    yield 'masks_doubling', white + levels(25, lambda i: '<mask id="m%d">%s%s</mask>' % (i, masked % ('white', 'm%s' % (i - 1 or '')), masked % ('white', 'm%s' % (i - 1 or '')))) + masked % ('red', 'm25')
    yield 'markers_doubling', '<marker id="k0" markerWidth="9" markerHeight="9"><rect width="5" height="5" fill="red"/></marker>' \
        + levels(25, lambda i: '<marker id="k%d" markerWidth="9" markerHeight="9"><path d="M0 0L5 5L0 5" style="marker:url(#k%d)"/></marker>' % (i, i - 1)) + '<path d="M10 10L100 100L200 20" stroke="red" style="marker:url(#k25)"/>'
    yield 'masks_deep', white + levels(3000, lambda i: '<mask id="m%d">%s</mask>' % (i, masked % ('white', 'm%s' % (i - 1 or '')))) + masked % ('red', 'm3000')
    yield 'patterns_deep', small + levels(3000, lambda i: '<pattern id="p%d" width="%g" height="50" patternUnits="userSpaceOnUse"><rect width="60" height="50" fill="url(#p%s)"/></pattern>' % (i, 50 + i / 100, i - 1 or '')) + ALL % 'url(#p3000)' + '<rect width="9" height="9"/>'
    yield 'uses_deep', white + '<defs><g id="u0">%s</g>' % masked % ('red', 'm') + levels(3000, lambda i: '<g id="u%d"><use href="#u%d"/></g>' % (i, i - 1)) + '</defs><use href="#u3000"/>'
    yield 'groups_deep', white + '<g mask="url(#m)">' * 190 + red + '</g>' * 190
    yield 'masks_many', white + ''.join('<rect x="%d" width="200" height="200" fill="red" opacity=".1" mask="url(#m)"/>' % (i % 200) for i in range(3000))
    yield 'patterns_many', small + ''.join('<rect x="%d" width="200" height="200" fill="url(#p)" opacity=".1"/>' % (i % 200) for i in range(3000))
    yield 'markers_many', '<marker id="k" markerWidth="4" markerHeight="4"><circle cx="2" cy="2" r="2" fill="red"/></marker><path fill="none" d="%s" style="marker:url(#k)"/>' % dots
    yield 'markers_many_masked', white + '<marker id="k" markerWidth="4" markerHeight="4"><circle r="2" fill="red" mask="url(#m)"/></marker><path fill="none" d="%s" style="marker:url(#k)"/>' % dots
    yield 'pattern_of_nothing', '<pattern id="p" width="1e-9" height="1e-9" patternUnits="userSpaceOnUse"><rect width="1" height="1" fill="red"/></pattern>' + ALL % 'url(#p)' + '<rect width="9" height="9"/>'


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
    ap.add_argument('--out', default=os.path.join(ROOT, 'build', 'svgeffect'))
    ap.add_argument('--random', type=int, default=40)
    ap.add_argument('--only')
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    gvg, only = os.path.abspath(args.gvg), args.only.split(',') if args.only else None
    rng = random.Random(7)
    drawings = [*masks(), *patterns(), *markers(), *gradients()]
    drawings += [('random%d' % i, *chance(rng)) for i in range(args.random)]
    done = bad = 0
    for name, got, want in drawings:
        if only and name not in only:
            continue
        done += 1
        why = check(gvg, args.out, name, got, want)
        if why:
            print('  %s: %s' % (name, why), flush=True)
            bad += 1
    print('%d drawings with masks, patterns, markers or see-through gradients, %d as made by hand, %d wrong' % (done, done - bad, bad), flush=True)
    n = wrong = 0
    longest = 0
    for name, body in heavy():
        for size in ((W, H), (W * 20, H * 20)):
            label = name + ('' if size[0] == W else '_large')
            if only and label not in only:
                continue
            n += 1
            why, took = too_much(gvg, args.out, label, body, size)
            longest = max(longest, took)
            if why:
                print('  %s: %s' % (label, why), flush=True)
                wrong += 1
    print('%d with far too much of them, %d done in time (the longest in %.1f s), %d wrong' % (n, n - wrong, longest, wrong))
    return 1 if bad or wrong else 0


if __name__ == '__main__':
    sys.exit(main())
