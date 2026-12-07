# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""A model DV encoder: random blocks (DC, DCT mode, class, AC levels) for every macroblock of a frame, a QNO per
macroblock, written with SMPTE 314M 5.6's three passes (each block's own area; what overflows into the free space of
its macroblock's areas, in block order; what still overflows into the video segment's free space, macroblock by
macroblock), and the planes they should decode to (dvac.py's transform, or another given).

    random_frame(pal, rng, ...) -> (frame bytes, {(plane, x, y): (levels, qno, cls, mode)}, dropped bits)"""
import numpy as np
import dvlib as D, dvmodel as M, dvac as A

AREA_BITS = (112, 112, 112, 112, 80, 80)


def block_bits(levels, mode, cls):
    out = format(levels.get(0, 0) & 0x1FF, '09b') + str(mode) + format(cls, '02b')
    at = 1
    for p in sorted(k for k in levels if k):
        out += D.code(p - at, levels[p])
        at = p + 1
    return out + D.EOB


def distribute(data, areas):
    """Fill the free space of `areas` (lists of bit characters, None where free) from data's start, in order;
    the rest of data back."""
    i = 0
    for a in areas:
        for p in range(len(a)):
            if i >= len(data):
                return ''
            if a[p] is None:
                a[p] = data[i]
                i += 1
    return data[i:]


def segment(mbs):
    """mbs: five (qno, sta, [six block bit strings]) in processing order: the five compressed macroblocks' bytes,
    and the bits that found no room."""
    areas = [[[None] * n for n in AREA_BITS] for _ in mbs]
    mr = []
    for m, (qno, sta, blocks) in enumerate(mbs):  # pass 1
        rest = ''
        for l, b in enumerate(blocks):
            n = min(len(b), AREA_BITS[l])
            areas[m][l][:n] = list(b[:n])
            rest += b[n:]
        mr.append(rest)
    vr = ''
    for m in range(5):  # pass 2
        vr += distribute(mr[m], areas[m])
    dropped = distribute(vr, [a for m in range(5) for a in areas[m]])  # pass 3
    out = []
    for m, (qno, sta, blocks) in enumerate(mbs):
        bits = format(sta, '04b') + format(qno, '04b') + ''.join(''.join(c if c is not None else '0' for c in a)
                                                                  for a in areas[m])
        out.append(int(bits, 2).to_bytes(77, 'big'))
    return out, len(dropped)


def random_levels(rng, ncodes, max_level=30, place_hi=64):
    lv = {0: rng.randrange(-255, 256)}
    for p in rng.sample(range(1, place_hi), min(ncodes, place_hi - 1)):
        lv[p] = rng.choice([-1, 1]) * rng.choice([1, 1, 1, 2, 2, 3, rng.randrange(1, max_level + 1)])
    return lv


def random_frame(pal, rng, ncodes=(0, 12), max_level=30, chroma=True, keep=None, allow_drop=False, c411=None):
    """A frame of random blocks; keep(levels, qno, cls, mode) may refuse a block (another is drawn). Unless
    allow_drop, a video segment whose bits don't all fit is drawn again (with fewer codes each time)."""
    want, segs, dropped = {}, {}, 0
    nseq = 12 if pal else 10
    c411 = (not pal) if c411 is None else c411
    for s in range(nseq):
        for k in range(27):
          hi = ncodes[1]
          while True:
            seg_want = {}
            mbs = []
            for q in range(5):
                n = 5 * k + q
                i, j, kk = M.cm_of(pal, s, n)
                x, y, kind = M.mb_place_ntsc(i, j, kk) if c411 else M.mb_place_pal(i, j, kk)
                ys, (cx, cy, shape) = M.blocks_of_mb(not c411, x, y, kind)
                qno = rng.randrange(16)
                blocks = []
                for l in range(6):
                    while True:
                        mode, cls = rng.randrange(2), rng.randrange(4)
                        if l >= 4 and not chroma:
                            lv = {0: rng.randrange(-255, 256)}
                        else:
                            lv = random_levels(rng, rng.randrange(ncodes[0], hi + 1), max_level)
                        if keep is None or keep(lv, qno, cls, mode):
                            break
                    blocks.append(block_bits(lv, mode, cls))
                    place = (0, ys[l][0], ys[l][1]) if l < 4 else (l - 3, cx, cy, shape)
                    seg_want[place] = (lv, qno, cls, mode)
                mbs.append((qno, 0, blocks))
            cms, d = segment(mbs)
            if d and not allow_drop:
                hi = max(ncodes[0], hi - 2)
                continue
            dropped += d
            want.update(seg_want)
            for q in range(5):
                segs[(s, 5 * k + q)] = cms[q]
            break
    return D.frame(pal, lambda s, n: segs[(s, n)]), want, dropped


def planes(pal, want, pixels=A.pixels, c411=None):
    """The native planes the blocks make (chroma 180 x the height, or 360 x 288)."""
    h = 576 if pal else 480
    c411 = (not pal) if c411 is None else c411
    cw, ch = (180, h) if c411 else (360, 288)
    out = [np.zeros((h, 720), int), np.zeros((ch, cw), int), np.zeros((ch, cw), int)]
    for place, (lv, qno, cls, mode) in want.items():
        px = pixels(lv, qno, cls, mode)
        if place[0] == 0:
            _, x, y = place
            out[0][y:y + 8, x:x + 8] = px
        else:
            p, x, y, shape = place
            if shape == 'tall':  # 16 x 4: the block's right half its lower 8 lines
                out[p][y:y + 8, x:x + 4] = px[:, :4]
                out[p][y + 8:y + 16, x:x + 4] = px[:, 4:]
            else:
                out[p][y:y + 8, x:x + 8] = px
    return out
