#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""svgtext_check.py - text in SVGs. Each drawing here is made twice: with its <text>, and with every letter as a <path>
that this script takes from the font through GDI (not DirectWrite, which the player uses) and puts where SVG 2 says it
goes. The player draws both, and they have to look the same.

Fonts: Arial, Times New Roman, Consolas and Georgia, which every Windows has.

    py -3.11 tests\\svgtext_check.py [--gvg EXE] [--out DIR] [--random N] [--only NAME,...]
"""
import argparse
import ctypes
import math
import os
import random
import struct
import subprocess
import sys
from ctypes import wintypes

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
W, H = 400, 200
EM = 2048  # all four fonts' units per em

# ------------------------------------------------------------------------------------------------------ the letters

gdi32 = ctypes.WinDLL('gdi32')


class Metrics(ctypes.Structure):  # GLYPHMETRICS
    _fields_ = [('box_x', wintypes.UINT), ('box_y', wintypes.UINT), ('x', wintypes.LONG), ('y', wintypes.LONG),
                ('advance', ctypes.c_short), ('advance_y', ctypes.c_short)]


class TextMetrics(ctypes.Structure):  # TEXTMETRICW
    _fields_ = [(n, wintypes.LONG) for n in ('height', 'ascent', 'descent', 'internal', 'external', 'average', 'widest',
                                             'weight', 'overhang', 'dx', 'dy')] + [('rest', ctypes.c_byte * 20)]


gdi32.CreateCompatibleDC.restype = gdi32.SelectObject.restype = gdi32.CreateFontW.restype = ctypes.c_void_p
gdi32.CreateFontW.argtypes = [ctypes.c_int] * 5 + [wintypes.DWORD] * 8 + [wintypes.LPCWSTR]
gdi32.SelectObject.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
gdi32.GetGlyphOutlineW.argtypes = [ctypes.c_void_p, wintypes.UINT, wintypes.UINT, ctypes.POINTER(Metrics), wintypes.DWORD,
                                   ctypes.c_void_p, ctypes.c_void_p]
gdi32.GetGlyphOutlineW.restype = wintypes.DWORD
gdi32.GetTextMetricsW.argtypes = [ctypes.c_void_p, ctypes.POINTER(TextMetrics)]


class Font:
    made = {}

    def __new__(cls, family='Arial', bold=False, italic=False):
        key = family, bold, italic
        if key not in cls.made:
            f = cls.made[key] = super().__new__(cls)
            f.dc = gdi32.CreateCompatibleDC(None)
            gdi32.SelectObject(f.dc, gdi32.CreateFontW(-EM, 0, 0, 0, 700 if bold else 400, italic, 0, 0, 1, 0, 0, 0, 0,
                                                       family))
            t = TextMetrics()
            gdi32.GetTextMetricsW(f.dc, ctypes.byref(t))
            f.ascent, f.descent, f.glyphs = t.ascent / EM, t.descent / EM, {}
        return cls.made[key]

    def glyph(self, c):
        """(width, contours) in ems, y down; a contour: its start, then curves' (control, end)"""
        if c in self.glyphs:
            return self.glyphs[c]
        m, as_is = Metrics(), (ctypes.c_int32 * 4)(65536, 0, 0, 65536)
        n = gdi32.GetGlyphOutlineW(self.dc, ord(c), 0x102, ctypes.byref(m), 0, None, as_is)  # GGO_NATIVE | GGO_UNHINTED
        if n == 0xffffffff:
            raise OSError('no outline of %r' % c)
        d = ctypes.create_string_buffer(n or 1)
        gdi32.GetGlyphOutlineW(self.dc, ord(c), 0x102, ctypes.byref(m), n, d, as_is)

        def point(at):
            x, y = struct.unpack_from('<ii', d, at)
            return x / 65536 / EM, -y / 65536 / EM
        contours, at = [], 0
        while at < n:
            size, _ = struct.unpack_from('<II', d, at)
            end, start = at + size, point(at + 8)
            at += 16
            last, curves = start, []
            while at < end:
                kind, count = struct.unpack_from('<HH', d, at)
                p = [point(at + 4 + 8 * i) for i in range(count)]
                at += 4 + 8 * count
                if kind == 1:  # TT_PRIM_LINE
                    for q in p:
                        curves.append((((last[0] + q[0]) / 2, (last[1] + q[1]) / 2), q))
                        last = q
                else:  # TT_PRIM_QSPLINE: the points on it between two controls left out
                    for i in range(count - 1):
                        q = p[-1] if i == count - 2 else ((p[i][0] + p[i + 1][0]) / 2, (p[i][1] + p[i + 1][1]) / 2)
                        curves.append((p[i], q))
                        last = q
            contours.append((start, curves))
        self.glyphs[c] = m.advance / EM, contours
        return self.glyphs[c]

    def width(self, s, size=1.0):
        return sum(self.glyph(c)[0] for c in s) * size


def letter(c, font, size, x, y, turn=0.0, wide=1.0, after=0.0):
    """One letter's path data: made wide times as wide, turned by `turn` degrees (by `after` after that)"""
    cs, sn, ca, sa = (f(math.radians(a)) for a in (turn, after) for f in (math.cos, math.sin))

    def put(p):
        u, v = p[0] * size, p[1] * size
        u, v = (cs * u - sn * v) * wide, sn * u + cs * v
        return '%.4f %.4f' % (x + ca * u - sa * v, y + sa * u + ca * v)
    return ''.join('M' + put(start) + ''.join('Q%s %s' % (put(a), put(b)) for a, b in curves) + 'Z'
                   for start, curves in font.glyph(c)[1])


def run(s, x, y, font=None, size=40, gap=0.0, word=0.0, **how):
    """A run of text from (x, y) on: path data, and where it ends"""
    font, d = font or Font(), ''
    for c in s:
        d += letter(c, font, size, x, y, **how)
        x += font.width(c, size) + gap + (word if c == ' ' else 0)
    return d, x


def path(d, how=''):
    return '<path fill-rule="nonzero" d="%s" %s/>' % (d, how)


def drawing(body):
    return ('<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="%d" height="%d" '
            'viewBox="0 0 %d %d">%s</svg>' % (W, H, W, H, body))


# --------------------------------------------------------------------------------------------------------- drawings

def cases():
    """(name, with text, with paths)"""
    arial, times, mono, georgia = Font(), Font('Times New Roman'), Font('Consolas'), Font('Georgia')
    bold, slanted, both = Font(bold=True), Font('Times New Roman', italic=True), Font('Georgia', True, True)
    a = 'font-family="Arial" font-size="40"'
    out = []

    def case(name, text, *paths):
        out.append((name, drawing(text), drawing(''.join(p if p.startswith('<') else path(p) for p in paths))))

    case('plain', '<text x="10" y="50" %s>Hamburg 0123</text><text y="120" x="10" font-size="30">Roman</text>' % a,
         run('Hamburg 0123', 10, 50)[0], run('Roman', 10, 120, times, 30)[0])
    case('faces', '<text x="10" y="50" font-family="Nothing Such, \'Times New Roman\'" font-style="italic" font-size="40">'
         'italics</text><text x="10" y="100" font="1px Arial" style="font:bold 40px/2 Arial">bold</text><text x="10" y="150" '
         'font-family="Georgia" font-weight="700" font-style="italic" font-size="40">both</text><text x="200" y="50" '
         'font-family="monospace" font-size="40">mono</text>',
         run('italics', 10, 50, slanted)[0], run('bold', 10, 100, bold)[0], run('both', 10, 150, both)[0],
         run('mono', 200, 50, mono)[0])

    # spans: one line, each part painted as it says; spaces between them kept once
    d1, x = run('One ', 10, 60)
    d2, x = run('two', x, 60, bold, 50)
    d3, x = run('three', x + arial.width(' ', 40), 60, mono, 20)
    case('spans', '<text x="10" y="60" %s>\n   One   <tspan fill="red" font-weight="bold" font-size="50">two</tspan>\n'
         '<tspan font-family="Consolas" font-size=".5em" fill="#00f">three</tspan>   </text>' % a,
         path(d1), path(d2, 'fill="red"'), path(d3, 'fill="#00f"'))

    # text-anchor over all of a stretch; a new x starts another one
    w = arial.width('mid') * 40 + times.width('dle') * 40
    case('anchors', '<path d="M200 0V200" stroke="#ccc"/><g %s text-anchor="middle"><text x="200" y="40">mid<tspan '
         'font-family="Times New Roman">dle</tspan></text><text text-anchor="end" x="200" y="90">end<tspan x="390" y="90">'
         'mob</tspan></text><text x="50%%" y="50%%" dy="1em">half</text></g>' % a,
         '<path d="M200 0V200" stroke="#ccc"/>', run('mid', 200 - w / 2, 40)[0],
         run('dle', 200 - w / 2 + arial.width('mid') * 40, 40, times)[0], run('end', 200 - arial.width('end') * 40, 90)[0],
         run('mob', 390 - arial.width('mob') * 40, 90)[0], run('half', 200 - arial.width('half') * 20, 140)[0])

    # every letter its own place; those after the list's end go on from there
    x, y, d = 20 + arial.width('a') * 40, 60, letter('a', arial, 40, 20, 60)
    d += letter('b', arial, 40, 80, 90) + letter('c', arial, 40, 150, 40) + letter('d', arial, 40, 150 + arial.width('c', 40), 40)
    e = letter('m', arial, 40, 20, 160, 10)
    x = 20 + arial.width('m', 40) + 8
    e += letter('n', arial, 40, x, 165, -20)
    e += letter('o', arial, 40, x + arial.width('n', 40) + 12, 162, -20)
    case('lists', '<text x="20, 80 150" y="60 90,40" %s>abcd</text><text x="20" y="160" dx="0 8 12" dy="0 5 -3" '
         'rotate="10 -20" %s>mno</text>' % (a, a), d, e)

    case('spacing', '<text x="10" y="50" letter-spacing="6" %s>spaced out</text><text x="10" y="110" word-spacing=".5em" '
         '%s>two words</text><text x="10" y="170" style="letter-spacing:-2px" %s>tight</text>' % (a, a, a),
         run('spaced out', 10, 50, gap=6)[0], run('two words', 10, 110, word=20)[0], run('tight', 10, 170, gap=-2)[0])

    w = arial.width('length', 40)
    case('length', '<text x="10" y="50" textLength="300" %s>length</text><text x="10" y="110" textLength="300" '
         'lengthAdjust="spacingAndGlyphs" %s>length</text><text x="390" y="170" text-anchor="end" textLength="90" %s>length'
         '</text>' % (a, a, a), run('length', 10, 50, gap=(300 - w) / 5)[0],
         ''.join(letter(c, arial, 40, 10 + arial.width('length'[:i], 40) * 300 / w, 110, wide=300 / w)
                 for i, c in enumerate('length')), run('length', 300, 170, gap=(90 - w) / 5)[0])

    # a line, up to the right: letters by their middles along it
    ang, d = math.degrees(math.atan2(-100, 300)), ''
    x = 30 + 10
    for c in 'along it':
        d += letter(c, arial, 40, 50 + math.cos(math.radians(ang)) * x, 150 + math.sin(math.radians(ang)) * x, ang)
        x += arial.width(c, 40)
    case('path', '<defs><path id="p" d="M50 150L350 50"/></defs><text %s><textPath xlink:href="#p" startOffset="30"><tspan '
         'dx="10">along it</tspan></textPath></text><path d="M50 150L350 50" stroke="red"/>' % a, d,
         '<path d="M50 150L350 50" stroke="red"/>')
    d, middle = '', 80 * math.pi / 2
    x = middle - arial.width('ROUND', 40) / 2
    for c in 'ROUND':  # about a half circle, in the middle of it
        half = arial.width(c, 40) / 2
        t = math.pi + (x + half) / 80
        px, py, deg = 200 + 80 * math.cos(t), 150 + 80 * math.sin(t), math.degrees(t) + 90
        d += letter(c, arial, 40, px - half * math.cos(math.radians(deg)), py - half * math.sin(math.radians(deg)), deg)
        x += 2 * half
    case('circle', '<path id="c" d="M120 150A80 80 0 0 1 280 150" fill="none"/><text text-anchor="middle" %s><textPath '
         'href="#c" startOffset="50%%">ROUND</textPath></text>' % a, d)

    # baselines, and lines by the side of them: a tenth of the size thick
    case('baselines', '<path d="M0 60H400" stroke="#ccc"/><g %s><text x="10" y="60" dominant-baseline="text-before-edge">top'
         '</text><text x="120" y="60" dominant-baseline="text-after-edge">low</text><text x="210" y="60" dominant-baseline='
         '"central">mid</text><text x="300" y="60">a<tspan baseline-shift="10">b</tspan><tspan dy="1em">c</tspan></text></g>' % a,
         '<path d="M0 60H400" stroke="#ccc"/>', run('top', 10, 60 + arial.ascent * 40)[0],
         run('low', 120, 60 - arial.descent * 40)[0], run('mid', 210, 60 + (arial.ascent - arial.descent) * 20)[0],
         run('a', 300, 60)[0], run('b', 300 + arial.width('a', 40), 50)[0], run('c', 300 + arial.width('ab', 40), 100)[0])
    d, x = run('under', 10, 60)
    e, x2 = run('through', 10, 140)
    up = arial.ascent * 40 / 3
    case('lines', '<text x="10" y="60" text-decoration="underline" %s>under</text><text x="10" y="140" style="text-decoration:'
         'line-through" fill="green" %s>through</text>' % (a, a), path('M10 62H%f V66H10Z' % x + d),
         path(e + 'M10 %f H%f v4H10Z' % (140 - up - 2, x2), 'fill="green"'))

    # inherited from all that's around it, as style rules say too
    case('styles', '<style>.k{font-family:Georgia;font-size:30px} text{fill:blue} #i .k{fill:red}</style><g style='
         '"font-size:60px;font-family:Consolas" text-anchor="end"><text class="k" x="390" y="50">rule</text><text x="390" '
         'y="110">group</text><text x="10" y="160" style="text-anchor:start;font-size:50%">own</text></g>',
         path(run('rule', 390 - georgia.width('rule', 30), 50, georgia, 30)[0]
              + run('group', 390 - mono.width('group', 60), 110, mono, 60)[0] + run('own', 10, 160, mono, 30)[0],
              'fill="blue"'))
    case('spaces', '<text x="10" y="50" xml:space="preserve" %s>  two  </text><text x="200" y="50" %s>  one\n\t  by  </text>'
         '<text x="10" y="120" style="white-space:pre" %s> &lt;a&#x62;&gt; </text><text x="200" y="120" %s><![CDATA[<c>]]><!-- '
         'no --></text>' % (a, a, a, a), run('  two', 10, 50)[0], run('one by', 200, 50)[0], run(' <ab>', 10, 120)[0],
         run('<c>', 200, 120)[0])
    case('case', '<text x="10" y="50" style="text-transform:uppercase" %s>upper</text><text x="200" y="50" '
         'text-transform="capitalize" %s>each hold</text>' % (a, a), run('UPPER', 10, 50)[0], run('Each Hold', 200, 50)[0])

    # how it's painted
    box = 'M%f %fM%f %f' % (10, 100 - bold.ascent * 80, 10 + bold.width('GRAD', 80), 100 + bold.descent * 80)
    g = ('<linearGradient id="g"><stop stop-color="red"/><stop offset=".5" stop-color="lime"/><stop offset="1" '
         'stop-color="blue"/></linearGradient>')
    case('gradient', g + '<text x="10" y="100" font-family="Arial" font-weight="bold" font-size="80" fill="url(#g)">GR<tspan>'
         'AD</tspan></text>', g, path(run('GR', 10, 100, bold, 80)[0] + box, 'fill="url(#g)"'),
         path(run('AD', 10 + bold.width('GR', 80), 100, bold, 80)[0] + box, 'fill="url(#g)"'))
    d = run('halo', 20, 120, bold, 90)[0]
    case('halo', '<rect width="400" height="200" fill="#8af"/><text x="20" y="120" style="font:bold 90px Arial" fill="#036" '
         'stroke="#fff" stroke-width="12" paint-order="stroke">halo</text>', '<rect width="400" height="200" fill="#8af"/>',
         path(d, 'fill="none" stroke="#fff" stroke-width="12"'), path(d, 'fill="#036"'))
    d = run('CUT', 20, 140, bold, 150)[0]
    case('clip', '<clipPath id="c"><text x="20" y="140" style="font:bold 150px Arial">C<tspan>U</tspan>T</text></clipPath><g '
         'clip-path="url(#c)"><rect width="400" height="100" fill="red"/><rect y="100" width="400" height="100" fill="blue"/>'
         '</g>', '<clipPath id="c"><path clip-rule="nonzero" d="%s"/></clipPath><g clip-path="url(#c)"><rect width="400" '
         'height="100" fill="red"/><rect y="100" width="400" height="100" fill="blue"/></g>' % d)
    case('around', '<g transform="translate(20 20) scale(2)" opacity=".5"><text id="t" y="20" font-size="20" font-family='
         '"Arial" transform="rotate(10)">turn</text></g><use href="#t" x="200" y="100" fill="red"/><a href="#"><text x="10" '
         'y="190" %s>link</text></a>' % a,
         '<g transform="translate(20 20) scale(2)" opacity=".5"><g id="t" transform="rotate(10)">%s</g></g><use href="#t" '
         'x="200" y="100" fill="red"/>' % path(run('turn', 0, 20, arial, 20)[0]), run('link', 10, 190)[0])

    # none of these show, nor take up room
    case('unseen', '<text x="10" y="50" %s>a<tspan display="none">bb</tspan>c<title>tt</title><tspan font-size="0">dd</tspan>e'
         '<rect width="99" height="99"/><tspan style="visibility:hidden">f</tspan>g</text><defs><text y="90">defs</text></defs>'
         '<text display="none" y="90">none</text>' % a, run('ace', 10, 50)[0],
         run('g', 10 + arial.width('acef', 40), 50)[0])

    # right to left, and from top to bottom
    heb, heb2 = 'שלום', 'אב'
    x = 390 - arial.width('12 ' + heb, 40)
    case('rtl', '<text x="10" y="50" %s>%s</text><text direction="rtl" x="390" y="110" %s>%s 12</text><text x="200" y="170" '
         'direction="rtl" %s>%s<tspan x="100">%s</tspan></text>' % (a, heb, a, heb, a, heb, heb2),
         run(heb[::-1], 10, 50)[0], run('12 ' + heb[::-1], x, 110)[0],
         run(heb[::-1], 200 - arial.width(heb, 40), 170)[0], run(heb2[::-1], 100 - arial.width(heb2, 40), 170)[0])
    mid, d, y = (arial.ascent - arial.descent) * 20, '', 20
    for c in 'down':
        d += letter(c, arial, 40, 100 - mid, y, 90)
        y += arial.width(c, 40)
    case('down', '<text x="100" y="20" writing-mode="tb" %s>down</text>' % a, d)

    # an accent of its own gives what the letter that has it gives
    case('accents', '<text x="10" y="60" %s>é ü ñ</text>' % a, run('é ü ñ', 10, 60)[0])
    return out


def chance(rng):
    """Up to three texts of random parts (no two letters of which Arial draws closer or as one: no kerning here)"""
    body, want = '', ''
    for n in range(3):
        x, y, size = rng.randrange(150, 250), 50 + 55 * n, rng.choice([16, 24, 33.5])
        anchor = rng.choice(['start', 'middle', 'end'])
        chunks, parts = [(x, [])], ''
        ox = oy = 0.0
        for k in range(rng.randrange(1, 5)):
            f, name = rng.choice([(Font(), 'Arial'), (Font('Consolas'), 'Consolas'), (Font(bold=True), 'Arial')])
            s, how = rng.choice(['mn', 'bod', 'hum', '405', 'x', 'quid']), ' font-family="%s"' % name
            how += ' font-weight="bold"' if f is Font(bold=True) else ''
            gap = rng.choice([0, 0, 0, 3, -1.5])
            how += ' letter-spacing="%g"' % gap if gap else ''
            colour = rng.choice(['black', 'red', 'blue'])
            own = size if rng.random() < 0.7 else size * 1.5
            how += ' font-size="150%"' if own != size else ''
            count = rng.randrange(0, 4)
            dx, dy, turn = ([rng.randrange(lo, hi) for _ in range(count)] if rng.random() < 0.4 else []
                            for lo, hi in ((-3, 9), (-6, 7), (-40, 41)))
            for attr, v in ('dx', dx), ('dy', dy), ('rotate', turn):
                how += ' %s="%s"' % (attr, ' '.join(map(str, v))) if v else ''
            if k and rng.random() < 0.25:
                at = rng.randrange(60, 340)
                how += ' x="%d"' % at
                chunks.append((at, []))
                ox = 0.0
            for i, c in enumerate(s):
                ox += dx[i] if i < len(dx) else 0
                oy += dy[i] if i < len(dy) else 0
                wide = f.width(c, own) + gap
                chunks[-1][1].append((c, f, own, ox, oy, turn[min(i, len(turn) - 1)] if turn else 0, colour, wide))
                ox += wide
            parts += '<tspan%s fill="%s">%s</tspan>' % (how, colour, s)
        body += '<text x="%d" y="%d" font-size="%g" text-anchor="%s">%s</text>' % (x, y, size, anchor, parts)
        for at, letters in chunks:
            lo, hi = min(q[3] for q in letters), max(q[3] + q[7] for q in letters)
            # (lined up where it was told to start, which its first letter's dx moves)
            off = at + letters[0][3] - {'start': lo, 'middle': (lo + hi) / 2, 'end': hi}[anchor]
            for c, f, own, px, py, turn, colour, _w in letters:
                want += path(letter(c, f, own, off + px, y + py, turn), 'fill="%s"' % colour)
    return drawing(body), drawing(want)


# ------------------------------------------------------------------------------------------------------- comparison

def decode(gvg, p, text):
    with open(p, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    out = p + '.bin'
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([gvg, '--decode', p, out], capture_output=True, timeout=60)
    if not os.path.exists(out):
        return None, r.stderr.decode('utf-8', 'replace').strip()[-200:]
    d = np.fromfile(out, np.uint8)
    os.remove(out)
    w, h = (int(v) for v in d[:8].view('<u4'))
    px = d[12:].reshape(h, w, 4).astype(int)
    a = px[:, :, 3:]
    return (px[:, :, :3] * a + 255 * (255 - a)) // 255, None  # on white


def check(gvg, folder, name, text, paths):
    """What's wrong, or None"""
    got, why = decode(gvg, os.path.join(folder, 'text_%s.svg' % name), text)
    want, why2 = decode(gvg, os.path.join(folder, 'path_%s.svg' % name), paths)
    if got is None or want is None:
        return why or why2
    if got.shape != want.shape:
        return 'drawn at another size'
    ink = int((want.min(2) < 200).sum())
    off = int((np.abs(got - want).max(2) > 64).sum())
    if not ink:
        return 'nothing to compare'
    return '%.1f%% of it looks different' % (100 * off / ink) if off > ink / 200 else None


def emoji(gvg, folder):
    """A colour font's letters come in colours: there's no outline of them in one colour to compare with"""
    got, why = decode(gvg, os.path.join(folder, 'text_emoji.svg'),
                      drawing('<text x="10" y="90" font-size="80" font-family="Arial">\U0001f600❤️</text>'
                              '<text x="250" y="90" font-size="80" font-family="Arial">✓</text>'))
    if got is None:
        return why
    half = got.shape[1] * 5 // 8
    vivid = (got.max(2) - got.min(2)) > 100
    if vivid[:, :half].sum() < 2000:
        return 'no colours'
    if vivid[:, half:].any() or not (got[:, half:].max(2) < 80).any():
        return 'the tick is not plain'
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
    ap.add_argument('--out', default=os.path.join(ROOT, 'build', 'svgtext'))
    ap.add_argument('--random', type=int, default=60)
    ap.add_argument('--only')
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    rng = random.Random(5)
    gvg = os.path.abspath(args.gvg)
    everything = cases() + [('random%d' % i, *chance(rng)) for i in range(args.random)]
    if args.only:
        everything = [c for c in everything if c[0] in args.only.split(',')]
    bad = 0
    for name, text, paths in everything:
        why = check(gvg, args.out, name, text, paths)
        if why:
            print('  %s: %s' % (name, why))
            bad += 1
    n = len(everything)
    if not args.only:
        n += 1
        why = emoji(gvg, args.out)
        if why:
            print('  emoji: %s' % why)
            bad += 1
    print('%d drawings with text, %d of them as their letters\' outlines say, %d wrong' % (n, n - bad, bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
