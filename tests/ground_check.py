#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What the player puts behind see-through pictures: checks, light ones under a dark drawing and dark ones under a light
one, and nothing under a solid picture. The window's screenshots are compared with the pixels worked out here.

    py -3.11 tests\\ground_check.py [--gvg EXE] [--only NAME,...]

The pictures are made here and stay, with the screenshots, in build\\ground.
"""
import argparse
import ctypes
import os
import random
import struct
import sys
import time
import zlib

import svg_check

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'build', 'ground')
LIGHT, DARK = (0.90, 0.80), (0.25, 0.32)  # image.c's ground_greys
W, H = 640, 480  # the window's inside
PW, PH = 200, 160  # the pictures: shown pixel for pixel, clear of the controls
CLEAR = (0, 0, 0, 0)


def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))


def rows(px, w, h):
    return zlib.compress(b''.join(b'\0' + bytes(v for p in px[y * w:(y + 1) * w] for v in p) for y in range(h)))


def png(px, w=PW, h=PH, more=b''):
    """One RGBA picture (rows of tuples, one after another), or more frames of an animation behind it"""
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + more
            + chunk(b'IDAT', rows(px, w, h)) + chunk(b'IEND', b''))


def apng(frames, ms):
    """Frames that each replace the one before, played once"""
    def control(n):
        return chunk(b'fcTL', struct.pack('>IIIIIHHBB', n, PW, PH, 0, 0, ms, 1000, 0, 0))
    out = [b'\x89PNG\r\n\x1a\n', chunk(b'IHDR', struct.pack('>IIBBBBB', PW, PH, 8, 6, 0, 0, 0)),
           chunk(b'acTL', struct.pack('>II', len(frames), 1)), control(0), chunk(b'IDAT', rows(frames[0], PW, PH))]
    n = 1
    for f in frames[1:]:
        out += [control(n), chunk(b'fdAT', struct.pack('>I', n + 1) + rows(f, PW, PH))]
        n += 2
    return b''.join(out) + chunk(b'IEND', b'')


def tiff(pages):
    """Uncompressed RGBA pages (alpha not multiplied in)"""
    out, link = bytearray(b'II*\0\0\0\0\0'), 4
    for px in pages:
        strip = len(out)
        out += bytes(v for p in px for v in p)
        bits = len(out)
        out += struct.pack('<4H', 8, 8, 8, 8)
        tags = [(256, 4, 1, PW), (257, 4, 1, PH), (258, 3, 4, bits), (259, 3, 1, 1), (262, 3, 1, 2), (273, 4, 1, strip),
                (277, 3, 1, 4), (278, 4, 1, PH), (279, 4, 1, PW * PH * 4), (338, 3, 1, 2)]
        out[link:link + 4] = struct.pack('<I', len(out))
        out += struct.pack('<H', len(tags)) + b''.join(struct.pack('<HHII', *t) for t in tags)
        link = len(out)
        out += bytes(4)
    return bytes(out)


def draw(*shapes, ground=CLEAR):
    """Rectangles x0, y0, x1, y1, colour, one over another"""
    px = [ground] * (PW * PH)
    for x0, y0, x1, y1, c in shapes:
        for y in range(y0, y1):
            px[y * PW + x0:y * PW + x1] = [c] * (x1 - x0)
    return px


BLACK, WHITE, RED, GREY = (0, 0, 0, 255), (255, 255, 255, 255), (230, 40, 40, 255), (128, 128, 128, 255)
WORD = [(40 + 24 * k, 50, 48 + 24 * k, 110) for k in range(5)]  # strokes, as letters have


def strokes(colour):
    return [r + (colour,) for r in WORD]


def noise(seed):
    r = random.Random(seed)
    return [tuple(r.randrange(256) for _ in range(4)) for _ in range(PW * PH)]


NOISE = noise(5)
# name: the picture, and the ground it should get (None: none)
PICTURES = {
    'black': (draw(*strokes(BLACK)), LIGHT),
    'white': (draw(*strokes(WHITE)), DARK),
    'red': (draw(*strokes(RED)), LIGHT),
    'grey': (draw(*strokes(GREY)), LIGHT),
    'pale': (draw(*strokes((235, 240, 250, 255))), DARK),
    'sticker': (draw((40, 30, 160, 130, BLACK), (46, 36, 154, 124, WHITE)), LIGHT),  # white in a black outline
    'plate': (draw((20, 30, 180, 130, WHITE), *strokes(BLACK)), DARK),  # black on white on nothing
    'slate': (draw((20, 30, 180, 130, BLACK), *strokes(WHITE)), LIGHT),
    'glass': (draw(ground=(0, 0, 0, 90)), LIGHT),  # see-through alike all over
    'mist': (draw(ground=(255, 255, 255, 90)), DARK),
    'noise': (NOISE, None),
    'empty': (draw(), LIGHT),
    'solid': (draw(*strokes(WHITE), ground=BLACK), None),
    'nearly': (draw(*strokes(WHITE), ground=(0, 0, 0, 252)), None),  # (some writers' rounding)
}


def looks(px, ground, size, zoom=1.0):
    """The window (rows of pixels) with the picture in its middle on those checks"""
    w, h = int(PW * zoom + 0.5), int(PH * zoom + 0.5)
    x0, y0 = int(W / 2 - PW * zoom / 2 + 0.5), int(H / 2 - PH * zoom / 2 + 0.5)
    out = [[(0, 0, 0)] * W for _ in range(H)]
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[int(y / zoom) * PW + int(x / zoom)]
            behind = ground[(x // size + y // size) % 2] * (255 - a) if ground else 0
            out[y0 + y][x0 + x] = tuple(v * a / 255 + behind for v in (r, g, b))
    return out


def apart(shot, want):
    """The furthest any pixel of the window is from what it should be, within the part the controls leave free"""
    w, h, px = shot
    if (w, h) != (W, H):
        return 'the window is %d x %d' % (w, h)
    worst = 0
    for y in range(60, H - 100):
        for x in range(80, W - 80):
            at = (y * w + x) * 3
            worst = max(worst, max(abs(px[at + c] - want[y][x][c]) for c in range(3)))
    return round(worst, 2)


def close(*far):
    return not any(isinstance(v, str) or v > 1.5 for v in far)


def read_png(path):
    """The player's own screenshots: 8-bit RGB or RGBA"""
    with open(path, 'rb') as f:
        d = f.read()
    at, data = 8, b''
    while at < len(d):
        n, kind = struct.unpack('>I4s', d[at:at + 8])
        if kind == b'IHDR':
            w, h, _, kinds = struct.unpack('>IIBB', d[at + 8:at + 18])
        elif kind == b'IDAT':
            data += d[at + 8:at + 8 + n]
        at += 12 + n
    b, raw = {2: 3, 6: 4}[kinds], zlib.decompress(data)
    line, out, before = w * b, bytearray(), bytearray(w * b)
    for y in range(h):
        f, row = raw[y * (line + 1)], bytearray(raw[y * (line + 1) + 1:(y + 1) * (line + 1)])
        for i in range(line):
            left, up, corner = (row[i - b] if i >= b else 0), before[i], (before[i - b] if i >= b else 0)
            if f == 1:
                row[i] = row[i] + left & 255
            elif f == 2:
                row[i] = row[i] + up & 255
            elif f == 3:
                row[i] = row[i] + (left + up) // 2 & 255
            elif f == 4:
                p = left + up - corner
                row[i] = row[i] + min((left, up, corner), key=lambda v: abs(p - v)) & 255
        before = row
        out += row if b == 3 else bytes(v for x in range(w) for v in row[x * 4:x * 4 + 3])
    return w, h, bytes(out)


class Window:
    """The player with a picture: its screenshots taken when their time comes, keys pressed in between"""

    def __init__(self, exe, path, shots, *options):
        self.shots = [os.path.join(OUT, '%s shot %d.png' % (os.path.splitext(os.path.basename(path))[0], k + 1))
                      for k in range(len(shots))]
        args = ['--window-size', '%d,%d' % (W, H), '--quit-after', str(shots[-1] + 0.4), *options]
        for s, t in zip(self.shots, shots):
            if os.path.exists(s):
                os.remove(s)
            args += ['--shot', str(t), s]
        self.player = svg_check.Player(exe, path, *args)
        self.size = int(8 * ctypes.windll.user32.GetDpiForWindow(self.player.hwnd) / 96 + 0.5)

    def taken(self, k, limit=15):
        """Waits till a screenshot is there, all of it"""
        end = time.perf_counter() + limit
        while time.perf_counter() < end:
            try:
                with open(self.shots[k], 'rb') as f:
                    if f.read()[-8:-4] == b'IEND':
                        return True
            except OSError:
                pass
            time.sleep(0.02)
        return False

    def shot(self, k):
        return read_png(self.shots[k]) if self.taken(k) else (0, 0, b'')

    def key(self, vk):
        self.player.key(vk)

    def log(self):
        try:
            self.player.p.wait(15)
        except Exception:
            self.player.end()
        return self.player.text()


def said(log):
    return [line.split('see-through: ')[1].strip() for line in log.splitlines() if 'see-through: ' in line]


NAMES = {LIGHT: 'on a light ground', DARK: 'on a dark ground', None: None}


def save(name, data):
    path = os.path.join(OUT, name)
    with open(path, 'wb') as f:
        f.write(data)
    return path


def pictures(exe, wanted):
    """Each picture on its ground, and the other one after B"""
    for name, (px, ground) in PICTURES.items():
        if wanted and name not in wanted:
            continue
        for extra in ((), ('--display-wide', '1')) if name in ('noise', 'black', 'white') else ((),):
            if name == 'noise':  # (whichever it is: what's drawn over it is the point)
                ground = None
            w = Window(exe, save(name + ('.png' if not extra else ' wide.png'), png(px)), (0.8, 1.8), *extra)
            w.taken(0)
            w.key(ord('B'))
            log = w.log()
            first, second = w.shot(0), w.shot(1)
            if name == 'noise':
                ground = DARK if 'dark' in ''.join(said(log)) else LIGHT
            want = [NAMES[ground] + (' (nothing on it)' if name == 'empty' else '')] if ground else []
            other = {LIGHT: DARK, DARK: LIGHT, None: None}[ground]
            a, b = apart(first, looks(px, ground, w.size)), apart(second, looks(px, other, w.size))
            ok = said(log) == want and close(a, b)
            yield name + (' wide' if extra else ''), ok, '%s; %s and %s from it' % (said(log) or 'nothing behind it', a, b)


def zoomed(exe):
    """The checks keep their size and start at the picture's corner, however far in"""
    w = Window(exe, save('zoomed.png', png(draw())), (0.8, 1.8))
    w.taken(0)
    w.key(0x6b)  # + twice: 1.25 x 1.25
    w.key(0x6b)
    a = apart(w.shot(1), looks(draw(), LIGHT, w.size, 1.5625))
    w.log()
    return close(a), '%s from it' % a


def animated(exe):
    """Nothing in its first frame, white next, then black: it stays on the ground the white one got"""
    path = save('animated.png', apng([draw(), draw(*strokes(WHITE)), draw(*strokes(BLACK))], 700))
    w = Window(exe, path, (0.4, 1.1, 2.4))
    log = said(w.log())
    a = apart(w.shot(0), looks(draw(), LIGHT, w.size))
    b = apart(w.shot(1), looks(draw(*strokes(WHITE)), DARK, w.size))
    c = apart(w.shot(2), looks(draw(*strokes(BLACK)), DARK, w.size))
    ok = log == [NAMES[LIGHT] + ' (nothing on it)', NAMES[DARK]] and close(a, b, c)
    return ok, '%s; %s, %s and %s from it' % (log, a, b, c)


def pages(exe):
    """B holds for a file's other pages, and not for the next file"""
    folder = os.path.join(OUT, 'pages')
    os.makedirs(folder, exist_ok=True)
    black, red = draw(*strokes(BLACK)), draw(*strokes(RED))
    save(os.path.join('pages', 'b.png'), png(black))
    w = Window(exe, save(os.path.join('pages', 'a.tif'), tiff([black, red])), (0.8, 1.8, 2.8))
    w.taken(0)
    w.key(ord('B'))
    w.key(0x22)  # Page Down
    w.taken(1)
    w.key(ord('N'))
    w.log()
    a, b = apart(w.shot(1), looks(red, DARK, w.size)), apart(w.shot(2), looks(black, LIGHT, w.size))
    return close(a, b), 'page 2 %s, the next file %s from it' % (a, b)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
    ap.add_argument('--only', default='')
    o = ap.parse_args()
    exe = os.path.abspath(o.gvg)
    wanted = [n for n in o.only.split(',') if n]
    os.makedirs(OUT, exist_ok=True)
    bad = n = 0
    for name, ok, what in pictures(exe, wanted):
        n, bad = n + 1, bad + (not ok)
        print('%-5s%-12s %s' % ('ok' if ok else 'BAD', name, what), flush=True)
    for test in (zoomed, animated, pages):
        if not wanted or test.__name__ in wanted:
            ok, what = test(exe)
            n, bad = n + 1, bad + (not ok)
            print('%-5s%-12s %s' % ('ok' if ok else 'BAD', test.__name__, what), flush=True)
    print('%d see-through pictures and others, %d as they should look, %d wrong' % (n, n - bad, bad))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
