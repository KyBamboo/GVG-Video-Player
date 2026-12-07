# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our GIF decoder (src\\gif.c) on GIFs written here from the GIF89a specification: each frame against Windows'
decoder (gvg --compare-image: Windows gives frames on their own, not composed), and the composed frames and their
delays (gvg --gif-frames) against the composition worked out here, as browsers show GIFs: the screen starts
transparent, transparent pixels leave what is there, disposal 2 clears the frame's rectangle to transparent, 3
puts back what was there before it; delays under 2 hundredths count as 100 ms.

Usage: gif_check.py [SEED]
"""
import os, random, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
OUT = os.path.join(ROOT, 'build', 'gifcheck')


class Bits:
    def __init__(self):
        self.out, self.acc, self.n = bytearray(), 0, 0

    def put(self, code, size):  # least significant bit first
        self.acc |= code << self.n
        self.n += size
        while self.n >= 8:
            self.out.append(self.acc & 255)
            self.acc >>= 8
            self.n -= 8

    def done(self):
        if self.n:
            self.out.append(self.acc & 255)
        return bytes(self.out)


def lzw(indices, min_size, mode='clear', every=None):
    """mode: 'clear' (a clear code when the table is full), 'deferred' (a full table is kept as it is);
    every: a clear code after that many codes too."""
    clear, eoi = 1 << min_size, (1 << min_size) + 1
    b = Bits()

    def reset():
        return {(i,): i for i in range(clear)}, clear + 2, min_size + 1

    table, nxt, size = reset()
    b.put(clear, size)
    w, emitted = (), 0
    for k in indices:
        wk = w + (k,)
        if wk in table:
            w = wk
            continue
        b.put(table[w], size)
        emitted += 1
        if nxt < 4096:
            table[wk] = nxt
            nxt += 1
            if nxt > (1 << size) and size < 12:
                size += 1
        elif mode == 'clear':
            b.put(clear, size)
            table, nxt, size = reset()
        if every and emitted % every == 0:
            b.put(clear, size)
            table, nxt, size = reset()
        w = (k,)
    if w:
        b.put(table[w], size)
    b.put(eoi, size)
    return b.done()


def blocks(data):
    return b''.join(bytes([len(data[i:i + 255])]) + data[i:i + 255] for i in range(0, len(data), 255)) + b'\0'


def table_bytes(pal):
    n = 2
    while n < len(pal):
        n *= 2
    pal = list(pal) + [(0, 0, 0)] * (n - len(pal))
    return b''.join(bytes(c) for c in pal), n.bit_length() - 2


def gif(w, h, frames, gct=None, loop=True, version=b'89a'):
    """frames: dicts of x, y, w, h, idx (rows of indices), and optionally lct, interlace, transparent, disposal,
    delay, mode, every."""
    out = bytearray(b'GIF' + version + struct.pack('<HH', w, h))
    if gct:
        tb, bits = table_bytes(gct)
        out += bytes([0x80 | 0x70 | bits, 0, 0]) + tb
    else:
        out += bytes([0x70, 0, 0])
    if loop and version == b'89a':
        out += b'\x21\xff\x0bNETSCAPE2.0\x03\x01\x00\x00\x00'
    for f in frames:
        if version == b'89a' and ('transparent' in f or 'disposal' in f or 'delay' in f):
            t = f.get('transparent')
            out += bytes([0x21, 0xf9, 4, f.get('disposal', 0) << 2 | (t is not None)]) + struct.pack(
                '<H', f.get('delay', 0)) + bytes([t or 0, 0])
        packed = 0x40 if f.get('interlace') else 0
        lct = b''
        if f.get('lct'):
            lct, bits = table_bytes(f['lct'])
            packed |= 0x80 | bits
        out += b'\x2c' + struct.pack('<HHHH', f['x'], f['y'], f['w'], f['h']) + bytes([packed]) + lct
        rows = f['idx']
        if f.get('interlace'):
            order = [y for start, step in ((0, 8), (4, 8), (2, 4), (1, 2)) for y in range(start, f['h'], step)]
            rows = [rows[y] for y in order]
        colours = len(f['lct'] if f.get('lct') else gct)
        min_size = max(2, (colours - 1).bit_length())
        data = lzw([i for r in rows for i in r], min_size, f.get('mode', 'clear'), f.get('every'))
        out += bytes([min_size]) + blocks(data)
    return bytes(out + b'\x3b')


def compose(w, h, frames, gct):
    """The frames as browsers show them (RGBA rows), with their delays in ms."""
    canvas = [[(0, 0, 0, 0)] * w for _ in range(h)]
    shown = []
    for f in frames:
        saved = [r[:] for r in canvas] if f.get('disposal') == 3 else None
        pal = f.get('lct') or gct
        for y in range(f['h']):
            for x in range(f['w']):
                c = f['idx'][y][x]
                if c == f.get('transparent') or f['y'] + y >= h or f['x'] + x >= w:
                    continue
                canvas[f['y'] + y][f['x'] + x] = tuple(pal[c]) + (255,) if c < len(pal) else (0, 0, 0, 255)
        shown.append(([r[:] for r in canvas], 100 if f.get('delay', 0) < 2 else f.get('delay', 0) * 10))
        if f.get('disposal') == 2:
            for y in range(f['y'], min(h, f['y'] + f['h'])):
                for x in range(f['x'], min(w, f['x'] + f['w'])):
                    canvas[y][x] = (0, 0, 0, 0)
        elif f.get('disposal') == 3:
            canvas = saved
    return shown


def palette(rng, n):
    return [tuple(rng.randrange(256) for _ in range(3)) for _ in range(n)]


def picture(rng, w, h, colours, kind):
    if kind == 'noise':
        return [[rng.randrange(colours) for x in range(w)] for y in range(h)]
    if kind == 'stripes':
        return [[(x // 3 + y // 5) % colours for x in range(w)] for y in range(h)]
    return [[(x * colours // max(w, 1)) for x in range(w)] for y in range(h)]  # bands: long runs


def suite(rng):
    """(name, bytes, frames for composition or None, gct)"""
    for colours in (2, 3, 4, 7, 16, 33, 128, 256):
        for kind in ('noise', 'stripes', 'bands'):
            for w, h in ((1, 1), (5, 3), (40, 30), (161, 97)):
                gct = palette(rng, colours)
                idx = picture(rng, w, h, colours, kind)
                f = [dict(x=0, y=0, w=w, h=h, idx=idx)]
                yield 'c%d_%s_%dx%d' % (colours, kind, w, h), gif(w, h, f, gct), f, gct
    for mode, every in (('clear', None), ('deferred', None), ('clear', 37), ('deferred', 500)):
        gct = palette(rng, 256)
        idx = picture(rng, 300, 200, 256, 'noise')  # fills the table again and again
        f = [dict(x=0, y=0, w=300, h=200, idx=idx, mode=mode, every=every)]
        yield 'lzw_%s_%s' % (mode, every), gif(300, 200, f, gct), f, gct
    for h in (1, 2, 3, 4, 5, 7, 8, 9, 17, 33):
        gct = palette(rng, 16)
        f = [dict(x=0, y=0, w=11, h=h, idx=picture(rng, 11, h, 16, 'noise'), interlace=True)]
        yield 'interlace_h%d' % h, gif(11, h, f, gct), f, gct
    gct = palette(rng, 8)
    f = [dict(x=0, y=0, w=20, h=10, idx=picture(rng, 20, 10, 8, 'noise'))]
    yield 'gif87a', gif(20, 10, f, gct, loop=False, version=b'87a'), f, gct
    # animations: offsets, local tables, transparency, each disposal method, delays
    for seed in range(12):
        r = random.Random(seed * 7919 + rng.randrange(1000))
        W, H = r.randrange(8, 60), r.randrange(8, 60)
        gct = palette(r, r.choice((2, 4, 16, 256))) if r.random() < 0.8 else None
        frames = []
        for i in range(r.randrange(2, 9)):
            fw, fh = r.randrange(1, W + 1), r.randrange(1, H + 1)
            fx, fy = r.randrange(0, W - fw + 1), r.randrange(0, H - fh + 1)
            lct = palette(r, r.choice((2, 8, 64))) if not gct or r.random() < 0.3 else None
            n = len(lct or gct)
            f = dict(x=fx, y=fy, w=fw, h=fh, idx=picture(r, fw, fh, n, r.choice(('noise', 'stripes', 'bands'))),
                     disposal=r.choice((0, 1, 2, 3)), delay=r.choice((0, 1, 2, 5, 10, 50)),
                     interlace=r.random() < 0.3)
            if lct:
                f['lct'] = lct
            if r.random() < 0.6:
                f['transparent'] = r.randrange(n)
            frames.append(f)
        yield 'anim%d' % seed, gif(W, H, frames, gct), frames, gct


def main():
    seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    rng = random.Random(seed)
    os.makedirs(OUT, exist_ok=True)
    for f in os.listdir(OUT):
        os.remove(os.path.join(OUT, f))
    cases = list(suite(rng))
    for name, data, frames, gct in cases:
        open(os.path.join(OUT, name + '.gif'), 'wb').write(data)
    names = [c[0] + '.gif' for c in cases]
    bad, results = 0, {}
    for i in range(0, len(names), 60):
        r = subprocess.run([GVG, '--compare-image'] + names[i:i + 60], cwd=OUT, capture_output=True, text=True,
                           errors='replace', timeout=600)
        for line in r.stderr.splitlines():
            line = line.split('] ', 1)[-1]
            if line.startswith('image '):
                name, _, what = line[6:].partition(': ')
                results.setdefault(name, what)
    for name in names:
        what = results.get(name, 'no result')
        if not what.startswith('identical'):
            bad += 1
            print('%-26s against Windows: %s' % (name, what))
    composed_bad = 0
    for name, data, frames, gct in cases:
        w, h = struct.unpack('<HH', data[6:10])
        want = compose(w, h, frames, gct)
        out = os.path.join(OUT, name + '.frames')
        subprocess.run([GVG, '--gif-frames', os.path.join(OUT, name + '.gif'), out], capture_output=True, timeout=60)
        if not os.path.exists(out):
            composed_bad += 1
            print('%-26s composed: no output' % name)
            continue
        d = open(out, 'rb').read()
        gw, gh, n = struct.unpack('<3I', d[:12])
        at, ok = 12, (gw, gh, n) == (w, h, len(want))
        for canvas, delay in want if ok else []:
            got_delay = struct.unpack('<I', d[at:at + 4])[0]
            got = d[at + 4:at + 4 + w * h * 4]
            at += 4 + w * h * 4
            exp = bytes(v for row in canvas for px in row for v in px)
            if got_delay != delay or got != exp:
                ok = False
                break
        if not ok:
            composed_bad += 1
            print('%-26s composed frames differ from the specification\'s' % name)
    print('%d GIFs: %d differ from Windows frame by frame, %d composed wrongly' % (len(names), bad, composed_bad))
    return 1 if bad or composed_bad else 0


if __name__ == '__main__':
    sys.exit(main())
