# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""A video segment's blocks read back, as SMPTE 314M 5.6 has them written (and src/dv.c reads them): each block's
DC, mode, class and codes from its own area; what's left of the blocks that didn't end there from the free space of
their macroblock (the areas after the EOBs of the blocks that did, in block order); then from what the macroblocks
leave, in turn. For looking at a real frame's blocks one by one.

    segment(frame, s, k) -> five (qno, [six Block])
    where(pal, c411) -> {(plane, x, y): (s, k, q, l)}"""
import dvlib as D, dvmodel as M

AREA_START = (8, 120, 232, 344, 456, 536)
AREA_BITS = (112, 112, 112, 112, 80, 80)
DECODE = {c: ra for ra, c in D.VLC.items()}
MAXLEN = max(len(c) for c in DECODE)


class Block:
    def __init__(self, bits):
        dc = int(bits[:9], 2)
        self.dc = dc - 512 if dc & 256 else dc
        self.mode, self.cls = int(bits[9]), int(bits[10:12], 2)
        self.levels = {0: self.dc}  # scan place -> level
        self.pos, self.done, self.pend, self.codes = 1, False, '', []

    def read(self, bits):
        """Codes from bits (after what's pending); the bits not used (after EOB), or '' if it ran out."""
        s = self.pend + bits
        at = 0
        while True:
            if s[at:at + 4] == D.EOB:
                self.done, self.pend = True, ''
                return s[at + 4:]
            code = None
            for n in range(2, MAXLEN + 1):
                if at + n > len(s):
                    break
                if s[at:at + n] in DECODE:
                    code = (n,) + DECODE[s[at:at + n]]
                    break
            if code is None:
                self.pend = s[at:]
                return ''
            n, run, amp = code
            if amp and at + n + 1 > len(s):
                self.pend = s[at:]
                return ''
            sign = amp and s[at + n] == '1'
            at += n + (1 if amp else 0)
            self.pos += run
            if self.pos < 64:
                self.levels[self.pos] = -amp if sign else amp
            self.codes.append((run, -amp if sign else amp))
            self.pos += 1


def segment(frame, s, k):
    cms = []
    for q in range(5):
        n = 5 * k + q
        at = (s * 150 + 6 + (n // 15) * 16 + 1 + n % 15) * 80 + 3
        cms.append(''.join(format(b, '08b') for b in frame[at:at + 77]))
    mbs, free = [], []
    for bits in cms:  # pass 1
        blocks, left = [], []
        for l in range(6):
            a = bits[AREA_START[l]:AREA_START[l] + AREA_BITS[l]]
            b = Block(a)
            rest = b.read(a[12:])
            if b.done:
                left.append(rest)
            blocks.append(b)
        mbs.append((int(bits[4:8], 2), blocks))
        free.append(''.join(left))
    seg = ''
    for (qno, blocks), pool in zip(mbs, free):  # pass 2
        for b in blocks:
            if not b.done and pool:
                pool = b.read(pool)
        seg += pool
    for qno, blocks in mbs:  # pass 3
        for b in blocks:
            if not b.done and seg:
                seg = b.read(seg)
    return mbs


def where(pal, c411):
    out = {}
    for s in range(12 if pal else 10):
        for n in range(135):
            i, j, k = M.cm_of(pal, s, n)
            x, y, kind = M.mb_place_ntsc(i, j, k) if c411 else M.mb_place_pal(i, j, k)
            ys, (cx, cy, shape) = M.blocks_of_mb(not c411, x, y, kind)
            for l in range(4):
                out[(0, ys[l][0], ys[l][1])] = (s, n // 5, n % 5, l)
            out[(1, cx, cy)] = (s, n // 5, n % 5, 4)
            out[(2, cx, cy)] = (s, n // 5, n % 5, 5)
    return out
