#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""svgpacked_check.py - what's packed in an SVG as data: addresses: drawings that are pictures in it, and fonts. Each
drawing here is made twice: with such a picture or font, and the way this script says it comes out, with the picture's
shapes in their place or with the same font as it's installed in Windows. The player draws both, and they have to look the
same. The packed fonts are Windows' own, as they are and as WOFF and WOFF2, which this script makes of them. Then come
drawings with far too many pictures in pictures, which have to be done in time, and with --fuzz damaged fonts and damaged
@font-face rules, which must never keep the rest from being drawn.

    py -3.11 tests\\svgpacked_check.py [--gvg EXE] [--out DIR] [--fuzz N] [--only NAME,...]
"""
import argparse
import base64
import os
import random
import struct
import subprocess
import sys
import time
import urllib.parse
import zlib
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from svgeffect_check import ALL, H, W, check, drawing, png, too_much  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONTS = os.path.join(os.environ.get('SystemRoot', r'C:\Windows'), 'Fonts')


def b64(d):
    return base64.b64encode(d if isinstance(d, bytes) else d.encode('utf-8')).decode('ascii')


# ------------------------------------------------------------------------------------------------- drawings in drawings

NS = 'xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"'
TICK = ('<rect width="24" height="24" fill="#dde"/><circle cx="12" cy="12" r="10" fill="#06c"/>'
        '<path d="M6 12 L11 17 L18 7" fill="none" stroke="#fff" stroke-width="3"/>')
BARS = '<rect width="60" height="30" fill="#0a0"/><rect x="20" width="20" height="30" fill="#c00"/><rect y="10" width="60" height="5"/>'


def svg(inner, attrs='viewBox="0 0 24 24"', ns=NS):
    return '<svg %s %s>%s</svg>' % (ns, attrs, inner)


def uri(s):
    return 'data:image/svg+xml;base64,' + b64(s)


def image(s, x, y, w, h, more='', address=uri):
    return '<image x="%g" y="%g" width="%g" height="%g" %s xlink:href="%s"/>' % (x, y, w, h, more, address(s))


def placed(inner, x, y, w, h, box, align=(0.5, 0.5), slice_=False, stretch=False, n=1):
    """A drawing's shapes in a place, cut off at its edges: box is what of them goes there"""
    sx, sy = w / box[2], h / box[3]
    if not stretch:
        sx = sy = max(sx, sy) if slice_ else min(sx, sy)
    tx = x + (w - box[2] * sx) * align[0] - box[0] * sx
    ty = y + (h - box[3] * sy) * align[1] - box[1] * sy
    return ('<clipPath id="in%d"><rect x="%g" y="%g" width="%g" height="%g"/></clipPath><g clip-path="url(#in%d)">'
            '<g transform="matrix(%.9g 0 0 %.9g %.9g %.9g)">%s</g></g>' % (n, x, y, w, h, n, sx, sy, tx, ty, inner))


def embedded():
    box = (0, 0, 24, 24)
    plain = placed(TICK, 40, 20, 160, 160, box)
    wide = placed(TICK, 40, 20, 300, 160, box)
    yield 'picture', image(svg(TICK), 40, 20, 160, 160), plain
    yield 'picture_wide', image(svg(TICK), 40, 20, 300, 160), wide
    yield 'picture_own_ratio', image(svg(TICK, 'viewBox="0 0 24 24" preserveAspectRatio="xMaxYMid slice"'), 40, 20, 300, 160), \
        placed(TICK, 40, 20, 300, 160, box, (1, 0.5), True)
    yield 'picture_outer_ratio', image(svg(TICK), 40, 20, 300, 160, 'preserveAspectRatio="xMinYMin slice"'), wide
    yield 'picture_stretched', image(svg(TICK), 40, 20, 300, 160, 'preserveAspectRatio="none"'), \
        placed(TICK, 40, 20, 300, 160, box, stretch=True)
    yield 'picture_no_box', image(svg(BARS, 'width="60" height="30"'), 40, 20, 300, 160), \
        placed(BARS, 40, 20, 300, 160, (0, 0, 60, 30), stretch=True)
    yield 'picture_own_size', '<image x="40" y="20" xlink:href="%s"/>' % uri(svg(BARS, 'width="60" height="30"')), \
        placed(BARS, 40, 20, 60, 30, (0, 0, 60, 30))
    yield 'picture_one_side', '<image x="40" y="20" width="240" xlink:href="%s"/>' % uri(svg(BARS, 'viewBox="0 0 60 30"')), \
        placed(BARS, 40, 20, 240, 120, (0, 0, 60, 30))
    yield 'picture_box_elsewhere', image(svg(TICK, 'viewBox="6 6 12 12"'), 40, 20, 160, 160), placed(TICK, 40, 20, 160, 160, (6, 6, 12, 12))
    yield 'picture_of_nothing', image(svg(TICK, 'viewBox="0 0 0 24"'), 40, 20, 160, 160) + ALL % '#fc8', ALL % '#fc8'
    # what's in it: ids of its own, style sheets, its own pictures and effects
    other = '<linearGradient id="g"><stop stop-color="#0c0"/></linearGradient><rect id="r" width="24" height="24" fill="url(#g)"/>'
    mine = '<linearGradient id="g"><stop stop-color="#c00"/></linearGradient><rect id="r" x="220" y="20" width="80" height="80" fill="url(#g)"/>'
    yield 'picture_ids', mine + image(svg(other), 40, 20, 100, 100) + '<use xlink:href="#r" y="90"/>', \
        '<rect x="220" y="20" width="80" height="80" fill="#c00"/><rect x="220" y="110" width="80" height="80" fill="#c00"/><rect x="40" y="20" width="100" height="100" fill="#0c0"/>'
    yield 'picture_styled', '<style>.a{fill:#c00}</style><rect class="a" x="220" y="20" width="80" height="80"/>' \
        + image(svg('<style>.a{fill:#0a0}</style><rect class="a" width="24" height="24"/>'), 40, 20, 100, 100), \
        '<rect x="220" y="20" width="80" height="80" fill="#c00"/><rect x="40" y="20" width="100" height="100" fill="#0a0"/>'
    masked = '<mask id="m"><rect width="12" height="24" fill="#fff"/></mask><g mask="url(#m)">%s</g>' % TICK
    yield 'picture_masked_inside', image(svg(masked), 40, 20, 160, 160), \
        '<clipPath id="half"><rect x="40" y="20" width="80" height="160"/></clipPath><g clip-path="url(#half)">%s</g>' % plain
    yield 'picture_text', image(svg('<text x="30" y="20" text-anchor="middle" font-family="Arial" font-size="12">Hello</text>', 'viewBox="0 0 60 30"'), 40, 20, 300, 150), \
        placed('<text x="30" y="20" text-anchor="middle" font-family="Arial" font-size="12">Hello</text>', 40, 20, 300, 150, (0, 0, 60, 30))
    yield 'picture_in_picture', image(svg(image(svg(TICK), 5, 5, 40, 40) + '<rect width="10" height="10"/>', 'viewBox="0 0 50 50"'), 40, 20, 160, 160), \
        placed(placed(TICK, 5, 5, 40, 40, box, n=2) + '<rect width="10" height="10"/>', 40, 20, 160, 160, (0, 0, 50, 50))
    dot = png(2, 2, [bytes((255, 0, 0, 255)) * 2] * 2)
    yield 'picture_png_inside', image(svg('<image width="12" height="24" preserveAspectRatio="none" xlink:href="%s"/><rect x="12" width="12" height="12" fill="#00f"/>' % dot), 40, 20, 160, 160), \
        '<rect x="40" y="20" width="80" height="160" fill="#f00"/><rect x="120" y="20" width="80" height="80" fill="#00f"/>'
    # where it is
    turned = 'translate(60 10) rotate(20) scale(1.2 0.8)'
    yield 'picture_turned', '<g transform="%s">%s</g>' % (turned, image(svg(TICK), 40, 20, 160, 160)), '<g transform="%s">%s</g>' % (turned, plain)
    yield 'picture_see_through', ALL % '#fc0' + image(svg(TICK), 40, 20, 160, 160, 'opacity="0.5"'), ALL % '#fc0' + '<g opacity="0.5">%s</g>' % plain
    yield 'picture_clipped', '<clipPath id="c"><circle cx="120" cy="100" r="60"/></clipPath>' + image(svg(TICK), 40, 20, 160, 160, 'clip-path="url(#c)"'), \
        '<clipPath id="c"><circle cx="120" cy="100" r="60"/></clipPath><g clip-path="url(#c)">%s</g>' % plain
    yield 'picture_used', '<defs>%s</defs>' % image(svg(TICK), 0, 0, 60, 60, 'id="i"') + ''.join('<use xlink:href="#i" x="%d" y="%d"/>' % (x, y) for x in (10, 110, 210, 310) for y in (10, 110)), \
        ''.join(placed(TICK, x, y, 60, 60, box, n=x * 400 + y) for x in (10, 110, 210, 310) for y in (10, 110))
    yield 'picture_in_pattern', '<pattern id="p" width="50" height="50" patternUnits="userSpaceOnUse">%s</pattern><rect width="400" height="200" fill="url(#p)"/>' % image(svg(TICK), 5, 5, 40, 40), \
        ''.join(placed(TICK, x, y, 40, 40, box, n=x * 400 + y) for x in range(5, 400, 50) for y in range(5, 200, 50))
    yield 'picture_in_filter', '<filter id="f" filterUnits="userSpaceOnUse" x="0" y="0" width="400" height="200"><feImage x="40" y="20" width="160" height="160" xlink:href="%s"/></filter><rect width="10" height="10" filter="url(#f)"/>' % uri(svg(TICK)), plain
    # how the address is written
    ways = {'base64_spaced': lambda s: 'data:image/svg+xml;base64,' + '&#10; '.join(b64(s)[i:i + 60] for i in range(0, len(b64(s)), 60)),
            'base64_unpadded': lambda s: uri(s).rstrip('='), 'percent': lambda s: 'data:image/svg+xml,' + urllib.parse.quote(s),
            'charset': lambda s: 'DATA:Image/SVG+XML;charset=utf-8,' + urllib.parse.quote(s, safe=' '),
            'plain': lambda s: 'data:image/svg+xml;utf8,' + s.replace('&', '&amp;').replace('<', '&lt;').replace('"', "'").replace('#', '%23'),
            'fragment': lambda s: uri(s) + '#all'}
    for name, way in ways.items():
        yield 'address_' + name, image(svg(TICK), 40, 20, 160, 160, address=way), plain
    back = ALL % '#fc8'
    for name, a in (('broken', 'data:image/svg+xml;base64,PHN2%%'), ('cut', uri(svg(TICK))[:200]), ('no_namespace', uri(svg(TICK, ns=''))),
                    ('other_type', uri(svg(TICK)).replace('svg+xml', 'x-svg'))):
        yield 'address_' + name, back + '<image x="40" y="20" width="160" height="160" xlink:href="%s"/>' % a, back


def many():
    """Pictures in pictures without end, or in great numbers"""
    s = svg(TICK)
    for _ in range(12):
        s = svg(image(s, 1, 1, 22, 22) + '<rect width="2" height="2"/>')
    yield 'deep', image(s, 40, 20, 160, 160)
    s = svg(TICK)
    for _ in range(5):
        s = svg(''.join(image(s, x, y, 12, 12) for x in (0, 12) for y in (0, 12)))
    yield 'branching', image(s, 40, 20, 160, 160)
    yield 'icons', ''.join(image(svg(TICK), i % 60 * 6.5, i // 60 * 6.5, 6, 6) for i in range(1800))
    yield 'used', '<defs>%s</defs>' % image(svg(TICK), 0, 0, 100, 100, 'id="i"') + ''.join('<use xlink:href="#i" x="%g" y="%g"/>' % (i % 50 * 6, i // 50 * 3) for i in range(2500))
    yield 'full_size', ''.join(image(svg(TICK), i * 0.3, i * 0.1, 400, 200, 'opacity="0.5"') for i in range(300))


# ------------------------------------------------------------------------------------------------------- packed fonts

def font(name):
    with open(os.path.join(FONTS, name), 'rb') as f:
        return f.read()


def tables(d):
    n = struct.unpack('>H', d[4:6])[0]
    return [(d[12 + 16 * i:16 + 16 * i], *struct.unpack('>III', d[16 + 16 * i:28 + 16 * i])) for i in range(n)]


def woff(d):
    """WOFF 1.0 of a TrueType font"""
    t = sorted(tables(d))
    at, dirs, data = 44 + 20 * len(t), b'', b''
    for tag, checksum, offset, n in t:
        raw = d[offset:offset + n]
        z = zlib.compress(raw, 9)
        z = z if len(z) < n else raw
        dirs += tag + struct.pack('>IIII', at + len(data), len(z), n, checksum)
        data += z + bytes(-len(z) % 4)
    whole = 12 + 16 * len(t) + sum((x[3] + 3) & ~3 for x in t)
    return b'wOFF' + d[:4] + struct.pack('>IHHIHHIIIII', at + len(data), len(t), 0, whole, 1, 0, 0, 0, 0, 0, 0) + dirs + data


def brotli(raw):
    """Brotli (RFC 7932) that packs nothing: blocks of 64 KB as they are"""
    out, acc, bits = bytearray(), 0, 0

    def put(v, n):
        nonlocal acc, bits
        acc |= v << bits
        bits += n
        while bits >= 8:
            out.append(acc & 255)
            acc >>= 8
            bits -= 8

    def byte():
        if bits:
            put(0, 8 - bits)

    put(15, 4)  # a window of 16 MB
    for i in range(0, len(raw), 1 << 16):
        part = raw[i:i + (1 << 16)]
        put(0, 1), put(0, 2), put(len(part) - 1, 16), put(1, 1)  # not the last one; its length in 16 bits; not packed
        byte()
        out.extend(part)
    put(3, 2)  # the last one, with nothing in it
    byte()
    return bytes(out)


KNOWN = ('cmap head hhea hmtx maxp name OS/2 post cvt_ fpgm glyf loca prep CFF_ VORG EBDT EBLC gasp hdmx kern LTSH PCLT VDMX vhea '
         'vmtx BASE GDEF GPOS GSUB EBSC JSTF MATH CBDT CBLC COLR CPAL SVG_ sbix acnt avar bdat bloc bsln cvar fdsc feat fmtx fvar '
         'gvar hsty just lcar mort morx opbd prop trak Zapf Silf Glat Gloc Feat Sill').replace('_', ' ')
KNOWN = [KNOWN[i:i + 4].encode() for i in range(0, len(KNOWN), 5)]


def woff2(d):
    """WOFF 2.0 of a TrueType font, its tables as they are"""
    def number(v):
        b = [v & 127]
        while v > 127:
            v >>= 7
            b.append(v & 127 | 128)
        return bytes(reversed(b))

    t = sorted((x for x in tables(d) if x[0] != b'DSIG'), key=lambda x: (b'glyf', 1) if x[0] == b'loca' else (x[0], 0))
    dirs = b''
    for tag, _, _, n in t:
        k = KNOWN.index(tag) if tag in KNOWN else 63
        dirs += bytes([k | (3 << 6 if tag in (b'glyf', b'loca') else 0)]) + (tag if k == 63 else b'') + number(n)
    z = brotli(b''.join(d[offset:offset + n] for _, _, offset, n in t))
    size = 48 + len(dirs) + len(z)
    pad = -size % 4
    whole = 12 + 16 * len(t) + sum((x[3] + 3) & ~3 for x in t)
    return b'wOF2' + d[:4] + struct.pack('>IHHIIHHIIIII', size + pad, len(t), 0, whole, len(z), 1, 0, 0, 0, 0, 0, 0) + dirs + z + bytes(pad)


def src(d, kind='font/ttf', after=''):
    return 'url(data:%s;base64,%s)%s' % (kind, b64(d), after)


def face(name, source, more=''):
    return '@font-face{font-family:%s;src:%s;%s}' % (name, source, more)


def style(css):
    return '<style>%s</style>' % css


def text(family, more='', s='Hamburg Efgz 12', y=70, size=40):
    return '<text x="15" y="%g" font-size="%g" font-family="%s" %s>%s</text>' % (y, size, family, more, s)


def packed():
    impact, georgia, comic = font('impact.ttf'), font('georgia.ttf'), font('comic.ttf')
    imp, geo, com = src(impact), src(georgia), src(comic)
    bold, italic = 'font-weight="bold"', 'font-style="italic"'
    by_impact, by_georgia, by_comic = text('Impact'), text('Georgia'), text('Comic Sans MS')
    # the kinds of files, and how they're written
    yield 'font', style(face('P', imp)) + text('P'), by_impact
    yield 'font_woff', style(face('P', src(woff(impact), 'font/woff', ' format("woff")'))) + text('P'), by_impact
    yield 'font_woff2', style(face('P', src(woff2(impact), 'font/woff2', ' format("woff2")'))) + text('P'), by_impact
    yield 'font_quoted', style(face('"My Font"', 'url( "data:;base64,%s" )' % b64(impact))) + text('MY font'), by_impact
    yield 'font_entities', style(face('P', 'url(&quot;data:font/ttf;base64,%s&quot;)' % b64(impact))) + '<text x="15" y="70" font-size="40" style="font-family:&quot;P&quot;, serif">Hamburg Efgz 12</text>', by_impact
    yield 'font_cdata', style('<![CDATA[ /* a { */ %s .t{font-family:P;fill:#c00} ]]>' % face('P', imp)) + '<text class="t" x="15" y="70" font-size="40">Hamburg Efgz 12</text>', text('Impact', 'fill="#c00"')
    yield 'font_media', style('@media print{%s}@media screen{%s}' % (face('P', com), face('P', imp))) + text('P'), by_impact
    yield 'font_in_picture', image(svg(style(face('P', imp)) + text('P'), 'viewBox="0 0 400 200"'), 0, 0, 400, 200) + text('P', y=150), by_impact + text('Times New Roman', y=150)
    # which of its places it's from
    far, broken = 'url(https://example.invalid/f.woff2)', src(b'nothing')
    yield 'font_next_place', style(face('P', far + ',' + broken + ',local("No Such Font"),' + imp)) + text('P'), by_impact
    yield 'font_other_format', style(face('P', src(impact, after=' format("embedded-opentype")') + ',' + com)) + text('P'), by_comic
    yield 'font_local', style(face('P', 'local("Georgia Bold")') + face('Q', 'local(Impact)')) + text('P') + text('Q', y=150), text('Georgia', bold) + text('Impact', y=150)
    yield 'font_broken', style(face('P', broken)) + text('P, Impact'), by_impact
    yield 'font_broken_installed', style(face('Georgia', broken)) + text('Georgia'), by_georgia
    yield 'font_before_installed', style(face('Georgia', imp)) + text('Georgia'), by_impact
    yield 'font_later_rule', style(face('P', com) + face('P', imp)) + text('P'), by_impact
    yield 'font_generic', style(face('serif', imp)) + text('serif'), text('Times New Roman')
    # which of a family
    two = style(face('P', geo) + face('P', imp, 'font-weight:bold') + face('P', com, 'font-style:italic'))
    yield 'family', two + text('P') + text('P', bold, y=120) + text('P', italic, y=170), by_georgia + text('Impact', y=120) + text('Comic Sans MS', y=170)
    yield 'family_weights', two + text('P', 'font-weight="500"') + text('P', 'font-weight="600"', y=120) + text('P', 'font-weight="100"', y=170), by_georgia + text('Impact', y=120) + text('Georgia', y=170)
    yield 'family_widths', style(face('P', geo) + face('P', imp, 'font-stretch:condensed')) + text('P') + text('P', 'font-stretch="75%"', y=120) + text('P', 'font-stretch="expanded"', y=170), by_georgia + text('Impact', y=120) + text('Georgia', y=170)
    yield 'family_named_bold', style(face('P', geo, 'font-weight:bold')) + text('P', bold), by_georgia
    angles = style(face('P', imp, 'font-style:oblique 20deg') + face('P', com, 'font-style:oblique 10deg') + face('P', geo, 'font-style:oblique -5deg'))
    yield 'family_angles', angles + text('P') + text('P', 'font-style="oblique"', y=120), by_comic + text('Impact', y=120)
    # letters made bold or slanted of a font that isn't: as wide as they were
    yield 'made_bold', style(face('P', geo)) + text('P', bold), text('Georgia', 'stroke="#000" stroke-width="1.25" stroke-miterlimit="4"')
    yield 'made_slanted', style(face('P', geo)) + text('P', italic), '<g transform="translate(17.5 0) skewX(-14.0362)">%s</g>' % by_georgia
    yield 'made_slanted_more', style(face('P', geo, 'font-style:oblique 10deg')) + text('P', italic), '<g transform="translate(17.5 0) skewX(-14.0362)">%s</g>' % by_georgia
    yield 'made_bold_installed', text('Impact', bold), text('Impact', 'stroke="#000" stroke-width="1.25" stroke-miterlimit="4"')
    yield 'own_bold_said_not', style(face('P', src(font('georgiab.ttf')), 'font-weight:400')) + text('P', bold), text('Georgia', bold)
    yield 'own_bold', style(face('P', src(font('georgiab.ttf')))) + text('P') + text('P', bold, y=120), text('Georgia', bold) + text('Georgia', bold, y=120)
    # which characters
    small = 'unicode-range:U+61-7A'
    split = '<tspan font-family="%s">%s</tspan>'
    yield 'ranges', style(face('P', imp, small) + face('P', com, 'unicode-range: u+4?, U+0050-0059')) + text('P, Arial'), \
        '<text x="15" y="70" font-size="40">%s</text>' % ''.join(split % f for f in (('Comic Sans MS', 'H'), ('Impact', 'amburg'), ('Arial', ' '), ('Comic Sans MS', 'E'), ('Impact', 'fgz'), ('Arial', ' 12')))
    yield 'ranges_default', style(face('P', imp, small)) + text('P', s='a1A'), '<text x="15" y="70" font-size="40">%s</text>' % (split % ('Impact', 'a') + split % ('Times New Roman', '1A'))
    yield 'ranges_accent', style(face('P', imp, small)) + text('P, Arial', s='e&#x301;e'), '<text x="15" y="70" font-size="40">%s</text>' % (split % ('Arial', 'e&#x301;') + split % ('Impact', 'e'))
    yield 'ranges_wrong', style(face('P', imp, 'unicode-range:all')) + text('P'), by_impact
    # its measures
    yield 'size_adjust', style(face('P', imp, 'size-adjust:50%')) + text('P'), text('Impact', size=20)
    yield 'ascent', style(face('P', imp, 'ascent-override:50%')) + text('P', 'dominant-baseline="text-before-edge"'), text('Impact', y=90)
    yield 'anchor', style(face('P', imp)) + '<text x="200" y="70" font-size="40" font-family="P" text-anchor="middle" text-decoration="underline">Middle</text>', \
        '<text x="200" y="70" font-size="40" font-family="Impact" text-anchor="middle" text-decoration="underline">Middle</text>'
    # a variable font
    variable = os.path.join(FONTS, 'bahnschrift.ttf')
    if os.path.exists(variable):
        bahn = font('bahnschrift.ttf')
        for name, f in (('variable', src(bahn)), ('variable_woff2', src(woff2(bahn), 'font/woff2'))):
            yield name, style(face('P', f, 'font-weight:300 700')) + text('P', 'font-weight="300"') + text('P', bold, y=120) + text('P', 'font-stretch="75%"', y=170), \
                text('Bahnschrift', 'font-weight="300"') + text('Bahnschrift', bold, y=120) + text('Bahnschrift', 'font-stretch="75%"', y=170)
        yield 'variable_held', style(face('P', src(bahn), 'font-weight:300')) + text('P', 'font-weight="400"'), text('Bahnschrift', 'font-weight="300"')


# ------------------------------------------------------------------------------------------------------ damaged ones

def damaged(d, r):
    d, how = bytearray(d), r.randrange(6)
    if how == 0:
        del d[r.randrange(len(d)):]
    elif how == 1:
        for _ in range(r.choice((1, 3, 20, 300))):
            d[r.randrange(len(d))] = r.randrange(256)
    elif how == 2:
        for _ in range(r.choice((1, 2, 5))):
            d[r.randrange(400)] = r.choice((0, 1, 127, 128, 255))
    elif how == 5:  # where a table is, or its length
        at = 12 + 16 * r.randrange(12) + r.choice((8, 12))
        d[at:at + 4] = r.randrange(1 << r.choice((4, 16, 20, 32))).to_bytes(4, 'big')
    else:
        at, n = r.randrange(len(d)), r.randrange(1, 5000)
        d[at:at + n] = (b'\0' if how == 3 else b'\xff') * n
    return bytes(d)


RULE = ('@font-face{font-family:"P";src:local("Nope"),url(data:font/woff;base64,%s) format("woff");font-weight:300 700;'
        'font-style:oblique 10deg 20deg;font-stretch:75%% 125%%;unicode-range:U+20-7E,U+4??;size-adjust:90%%}')


def fuzz(gvg, folder, count, seed=1):
    impact = font('impact.ttf')
    kinds = [impact, woff(impact), woff2(impact), woff(font('bahnschrift.ttf'))]
    body = text('P') + text('P', 'font-weight="700" font-style="italic"', s='A&#x301;b &#x434;&#x6f22;', y=120) + '<rect y="190" width="400" height="10"/>'

    def one(i):
        r = random.Random(seed * 1000003 + i)
        if r.random() < 0.75:
            css = face('P', src(damaged(r.choice(kinds), r)))
        else:
            css = RULE % b64(kinds[1])
            for _ in range(r.randrange(1, 6)):
                at = r.choice((r.randrange(90), len(css) - 1 - r.randrange(170)))
                if r.random() < 0.3:
                    css = css[:at] + css[at + r.randrange(1, 12):]
                else:
                    css = css[:at] + r.choice('{}()"\'\\;:,@/*-%?U+0 \nx') + css[at + r.randrange(2):]
        path = os.path.join(folder, 'fuzz%d.svg' % i)
        with open(path, 'w', encoding='utf-8', newline='\n') as f:
            f.write(drawing(style(css) + body))
        out, start = path[:-4] + '.bin', time.time()
        run = subprocess.run([gvg, '--decode', path, out], capture_output=True)
        took, ok = time.time() - start, os.path.exists(out)
        if ok:
            os.remove(out)
        if ok and took < 10:
            os.remove(path)
            return None
        return '%s: %s' % (os.path.basename(path), '%.1f s' % took if ok else 'not drawn: ' + run.stderr.decode('utf-8', 'replace').strip()[-120:])

    with ThreadPoolExecutor(6) as pool:
        return [p for p in pool.map(one, range(count)) if p]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
    ap.add_argument('--out', default=os.path.join(ROOT, 'build', 'svgpacked'))
    ap.add_argument('--fuzz', type=int, default=200)
    ap.add_argument('--only')
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    gvg, only = os.path.abspath(args.gvg), args.only.split(',') if args.only else None
    wrong = 0
    for what, cases in (('drawings with a drawing in them', embedded()), ('drawings with fonts in them', packed())):
        done = bad = 0
        for name, got, want in cases:
            if only and name not in only:
                continue
            done += 1
            why = check(gvg, args.out, name, got, want)
            if why:
                print('  %s: %s' % (name, why), flush=True)
                bad += 1
        print('%d %s, %d as made by hand, %d wrong' % (done, what, done - bad, bad), flush=True)
        wrong += bad
    done = bad = longest = 0
    for name, body in many():
        if only and name not in only:
            continue
        done += 1
        why, took = too_much(gvg, args.out, name, body, (W, H))
        longest = max(longest, took)
        if why:
            print('  %s: %s' % (name, why), flush=True)
            bad += 1
    print('%d with far too many drawings in them, %d done in time (the longest in %.1f s), %d wrong' % (done, done - bad, longest, bad), flush=True)
    wrong += bad
    if args.fuzz and not only:
        problems = fuzz(gvg, args.out, args.fuzz)
        for p in problems:
            print('  ' + p)
        print('%d damaged fonts and rules, %d drawn without them, %d wrong' % (args.fuzz, args.fuzz - len(problems), len(problems)))
        wrong += len(problems)
    return 1 if wrong else 0


if __name__ == '__main__':
    sys.exit(main())
