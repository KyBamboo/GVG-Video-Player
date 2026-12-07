# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our PNG decoder (src\\png.c) against the Windows Imaging Component's, sample for sample (gvg --compare-image).

Usage: png_check.py [SEED]

Writes its own PNGs into build\\pngcheck (written here from the specification, so nothing is downloaded): every
colour type with every bit depth it allows, interlaced and not, at sizes from 1x1 up through the ones where Adam7's
passes are empty; every filter, and a different one on each row; tRNS as palette alpha (shorter than the palette
too) and as a grey or colour key at 8 and 16 bits; palettes shorter than the indices need; the zlib data in stored
blocks and at every level, split over many IDATs, some empty; ancillary chunks before and between them. Then damaged
files (cut short, a bad filter byte, garbage after IEND), which only must not crash ours.
"""
import os, random, struct, subprocess, sys, zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
OUT = os.path.join(ROOT, 'build', 'pngcheck')

CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
DEPTHS = {0: (1, 2, 4, 8, 16), 2: (8, 16), 3: (1, 2, 4, 8), 4: (8, 16), 6: (8, 16)}
ADAM7 = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2))


def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)


def pack_row(pixels, depth):
    """A row of pixels (tuples of samples) as bytes: below 8 bits packed from the top bit, 16 bits big-endian."""
    samples = [s for p in pixels for s in p]
    if depth == 8:
        return bytes(samples)
    if depth == 16:
        return b''.join(struct.pack('>H', s) for s in samples)
    out, acc, bits = bytearray(), 0, 0
    for s in samples:
        acc = acc << depth | s
        bits += depth
        if bits == 8:
            out.append(acc)
            acc, bits = 0, 0
    if bits:
        out.append(acc << (8 - bits))
    return bytes(out)


def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    return a if pa <= pb and pa <= pc else b if pb <= pc else c


def filter_row(raw, prev, bpp, f):
    out = bytearray(len(raw))
    for i in range(len(raw)):
        a = raw[i - bpp] if i >= bpp else 0
        b = prev[i] if prev is not None else 0
        c = prev[i - bpp] if prev is not None and i >= bpp else 0
        pred = (0, a, b, (a + b) // 2, paeth(a, b, c))[f]
        out[i] = (raw[i] - pred) & 255
    return bytes([f]) + bytes(out)


def scanlines(img, w, h, ctype, depth, interlace, filters, rng):
    """The filtered rows, pass by pass. filters: a filter number for all rows, or None for a random one on each."""
    bpp = max(1, CHANNELS[ctype] * depth // 8)
    passes = ADAM7 if interlace else ((0, 0, 1, 1),)
    data = bytearray()
    for x0, y0, dx, dy in passes:
        xs, ys = list(range(x0, w, dx)), list(range(y0, h, dy))
        if not xs or not ys:
            continue
        prev = None
        for y in ys:
            raw = pack_row([img[y][x] for x in xs], depth)
            f = filters if filters is not None else rng.randrange(5)
            data += filter_row(raw, prev, bpp, f)
            prev = raw
    return bytes(data)


def make_png(w, h, ctype, depth, interlace=0, filters=None, rng=None, palette=None, trns=None, level=6,
             idat_split=None, extra_before=(), extra_between=(), pattern='random', img=None):
    rng = rng or random.Random(1)
    top = (1 << depth) - 1
    n = CHANNELS[ctype]
    if img is None:
        if ctype == 3:
            top = len(palette) - 1 if palette else top
        img = []
        for y in range(h):
            row = []
            for x in range(w):
                if pattern == 'gradient':
                    row.append(tuple(((x * 7 + y * 3 + k * 11) * (top + 1) // max(w + h, 1)) % (top + 1)
                                     for k in range(n)))
                else:
                    row.append(tuple(rng.randint(0, top) for _ in range(n)))
            img.append(row)
    raw = scanlines(img, w, h, ctype, depth, interlace, filters, rng)
    z = zlib.compress(raw, level)
    out = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, depth, ctype, 0, 0, interlace))
    for c in extra_before:
        out += c
    if palette is not None:
        out += chunk(b'PLTE', b''.join(bytes(p) for p in palette))
    if trns is not None:
        out += chunk(b'tRNS', trns)
    parts = [z] if not idat_split else [z[i:i + idat_split] for i in range(0, len(z), idat_split)]
    for i, part in enumerate(parts):
        out += chunk(b'IDAT', part)
        if i == 0:
            for c in extra_between:
                out += c
    return out + chunk(b'IEND', b'')


def suite(rng):
    """(name, bytes, must_match) for every case."""
    sizes = [(1, 1), (2, 3), (3, 2), (5, 7), (8, 8), (9, 9), (17, 13), (33, 31), (64, 1), (1, 64), (100, 75)]
    for ctype, depths in DEPTHS.items():
        for depth in depths:
            for interlace in (0, 1):
                for w, h in sizes:
                    pal = trns = None
                    if ctype == 3:
                        pal = [tuple(rng.randrange(256) for _ in range(3)) for _ in range(1 << depth)]
                    name = 't%dd%di%d_%dx%d' % (ctype, depth, interlace, w, h)
                    yield name, make_png(w, h, ctype, depth, interlace, None, rng, pal, trns), True
                # every filter on its own, and a smooth picture (where the predictions matter)
                for f in range(5):
                    pal = [tuple(rng.randrange(256) for _ in range(3)) for _ in range(1 << depth)] if ctype == 3 else None
                    yield ('t%dd%di%d_f%d' % (ctype, depth, interlace, f),
                           make_png(23, 19, ctype, depth, interlace, f, rng, pal, pattern='gradient'), True)
    # tRNS
    for depth in (1, 2, 4, 8):
        n = 1 << depth
        pal = [tuple(rng.randrange(256) for _ in range(3)) for _ in range(n)]
        for count in sorted({1, max(1, n // 2), n}):
            alpha = bytes(rng.randrange(256) for _ in range(count))
            yield 'pal%d_trns%d' % (depth, count), make_png(20, 20, 3, depth, 0, None, rng, pal, alpha), True
    for depth in (1, 2, 4, 8, 16):
        top = (1 << depth) - 1
        for key in sorted({0, top, top // 3}):
            # a picture holding the key value often
            img = [[(rng.choice((key, rng.randint(0, top))),) for x in range(15)] for y in range(15)]
            yield ('grey%d_key%d' % (depth, key),
                   make_png(15, 15, 0, depth, 0, None, rng, trns=struct.pack('>H', key), img=img), True)
        if depth < 16: # a key past what the depth holds: matches nothing
            yield 'grey%d_keyhigh' % depth, make_png(15, 15, 0, depth, trns=struct.pack('>H', top + 1)), True
    for depth in (8, 16):
        top = (1 << depth) - 1
        key = tuple(rng.randint(0, top) for _ in range(3))
        img = [[key if rng.random() < 0.4 else tuple(rng.randint(0, top) for _ in range(3)) for x in range(16)]
               for y in range(16)]
        yield 'rgb%d_key' % depth, make_png(16, 16, 2, depth, 0, None, rng, trns=struct.pack('>HHH', *key), img=img), True
        # a near miss: two of the three samples match
        img = [[(key[0], key[1], (key[2] + 1) % (top + 1)) if (x + y) % 2 else key for x in range(16)] for y in range(16)]
        yield 'rgb%d_near' % depth, make_png(16, 16, 2, depth, trns=struct.pack('>HHH', *key), img=img), True
    # a palette shorter than the depth allows, with indices only within it
    pal = [tuple(rng.randrange(256) for _ in range(3)) for _ in range(5)]
    yield 'pal8_short', make_png(30, 10, 3, 8, 0, None, rng, pal), True
    yield 'pal4_short', make_png(30, 10, 3, 4, 1, None, rng, pal), True
    # zlib at every level (0: stored blocks), split over IDATs, empty IDATs, chunks around them
    for level in range(10):
        yield 'level%d' % level, make_png(61, 47, 6, 8, level % 2, None, rng, level=level), True
    for split in (1, 7, 100):
        yield 'split%d' % split, make_png(40, 30, 2, 8, 0, None, rng, idat_split=split), True
    gama = chunk(b'gAMA', struct.pack('>I', 100000))
    srgb = chunk(b'sRGB', b'\0')
    text = chunk(b'tEXt', b'Comment\0written by png_check.py')
    phys = chunk(b'pHYs', struct.pack('>IIB', 2835, 2835, 1))
    yield 'ancillary', make_png(32, 32, 2, 8, extra_before=(gama, srgb, text, phys), extra_between=(text,)), True
    yield 'gamma45', make_png(32, 32, 2, 8, extra_before=(chunk(b'gAMA', struct.pack('>I', 45455)),)), True
    yield 'empty_idat', make_png(32, 32, 0, 8, extra_between=(chunk(b'IDAT', b''),)), True
    # big enough to time, and wide (rows longer than a 32 KB window)
    yield 'big_rgba', make_png(400, 300, 6, 8, 0, None, rng, pattern='gradient'), True
    yield 'wide16', make_png(9000, 3, 2, 16, 1, None, rng), True
    # damaged: ours must only survive these
    good = make_png(50, 40, 2, 8, 0, None, rng)
    yield 'cut_half', good[:len(good) // 2], False
    yield 'cut_end', good[:-12], False
    yield 'after_iend', good + b'garbage' * 10, False
    raw = b''.join(bytes([7 if y == 5 else 0]) + bytes(rng.randrange(256) for _ in range(20)) for y in range(20))
    yield 'bad_filter', (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 20, 20, 8, 0, 0, 0, 0)) +
                         chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')), False
    yield 'no_ihdr', b'\x89PNG\r\n\x1a\n' + chunk(b'IEND', b''), False
    yield 'no_plte', make_png(8, 8, 3, 8, img=[[(1,)] * 8] * 8), False
    yield 'huge', b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 100000, 100000, 8, 6, 0, 0, 0)) + \
        chunk(b'IEND', b''), False


def main():
    seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    rng = random.Random(seed)
    os.makedirs(OUT, exist_ok=True)
    for f in os.listdir(OUT):
        if f.endswith('.png'):
            os.remove(os.path.join(OUT, f))
    cases = list(suite(rng))
    must = {}
    for name, data, must_match in cases:
        with open(os.path.join(OUT, name + '.png'), 'wb') as f:
            f.write(data)
        must[name + '.png'] = must_match
    names = sorted(must)
    results = {}
    for i in range(0, len(names), 80):
        r = subprocess.run([GVG, '--compare-image'] + names[i:i + 80], cwd=OUT, capture_output=True, text=True,
                           errors='replace', timeout=600)
        if r.returncode not in (0, 1):
            print('gvg ended with %d (a crash?) on files from %s' % (r.returncode, names[i]))
        for line in r.stderr.splitlines():
            line = line.split('] ', 1)[-1]
            if line.startswith('image '):
                name, _, what = line[6:].partition(': ')
                results[name] = what
    bad = 0
    for name in names:
        what = results.get(name)
        agree = what is not None and (what.startswith('identical') or 'so does Windows' in what)
        if what is None:
            bad += 1
            print('%-28s no result (crashed?)' % name)
        elif must[name] and not agree:
            bad += 1
            print('%-28s %s' % (name, what))
        elif not must[name]:
            print('%-28s (damaged) %s' % (name, what))
    print('%d pictures, %d checked against Windows, %d bad' % (len(names), sum(must.values()), bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
