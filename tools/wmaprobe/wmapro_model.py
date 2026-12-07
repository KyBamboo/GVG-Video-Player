# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA Pro's bitstream as the probes measured it, in Python (tools/wmaprobe): an independent parse of frames, written
from the measurements before src/wmapro.c was, to check the layout on Windows' encoder output (every frame must end
where its length says). Decoder(fmt).frame(bits) parses one frame (its bits after the length field, the last bit
included) and keeps what it found: each channel's subframes (subs), the skips, and a log of every subframe.
"""
import math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wmaprolib as w

class Bits:
    def __init__(self, s):
        self.s, self.pos = s, 0
    def get(self, n):
        if self.pos + n > len(self.s):
            raise EOFError
        v = int(self.s[self.pos:self.pos + n], 2) if n else 0
        self.pos += n
        return v
    def bit(self):
        return self.get(1)
    def left(self):
        return len(self.s) - self.pos

def read(code, b):
    p = ''
    while len(p) < 32:
        if b.pos + len(p) >= len(b.s):
            raise EOFError
        p += b.s[b.pos + len(p)]
        if p in code.words:
            b.pos += len(p)
            return code.words[p]
    raise ValueError('no word at %d' % b.pos)

class Fmt:
    def __init__(self, rate, channels, bits, flags, block_align):
        self.rate, self.channels, self.bits, self.flags = rate, channels, bits, flags
        self.frame_len = w.frame_len(rate, flags)
        self.drc = bool(flags & 0x80)
        lmax = (flags & 0x38) >> 3
        self.max_sub = 1 << lmax
        self.max_len_bit = self.max_sub in (4, 16)
        self.sub_len_bits = lmax.bit_length()
        self.min_sub = self.frame_len >> lmax
        self.bands = {self.frame_len >> i: w.band_offsets(self.frame_len >> i, rate) for i in range(lmax + 1)}

class Chan:
    pass

class Decoder:
    def __init__(self, f):
        self.f = f
        self.ch = [Chan() for _ in range(f.channels)]
        for c in self.ch:
            c.saved = None
        self.log = []

    def tile(self, b):
        f, C = self.f, self.f.channels
        if f.max_sub == 1:
            return [[f.frame_len] for _ in range(C)]
        fixed = b.bit()
        num, subs, minlen, nfor = [0] * C, [[] for _ in range(C)], 0, C
        while minlen < f.frame_len:
            contains = [num[c] == minlen and (fixed or nfor == 1 or minlen == f.frame_len - f.min_sub or b.bit())
                        for c in range(C)]
            if minlen == f.frame_len - f.min_sub:
                n = f.min_sub
            else:
                shift = (1 + b.get(f.sub_len_bits - 1) if b.bit() else 0) if f.max_len_bit else b.get(f.sub_len_bits)
                n = f.frame_len >> shift
            for c in range(C):
                if contains[c]:
                    subs[c].append(n)
                    num[c] += n
            minlen = min(num)
            nfor = sum(1 for c in range(C) if num[c] == minlen)
        return subs

    def frame(self, bits):
        f, C = self.f, self.f.channels
        b = Bits(bits)
        self.subs = self.tile(b)
        if C > 1 and b.bit() and b.bit():
            b.get(4 * C * C)
        if f.drc:
            b.get(8)
        self.skip = (0, 0)
        if b.bit():
            nb = int(math.log2(f.frame_len * 2))
            self.skip = (b.get(nb) if b.bit() else 0, b.get(nb) if b.bit() else 0)
        for c, ch in enumerate(self.ch):
            ch.subs, ch.cur, ch.done, ch.reuse = self.subs[c], 0, 0, False
        while any(ch.done < f.frame_len for ch in self.ch):
            self.subframe(b)
        while b.left() > 1 and not b.bit():  # padding zeros, then a 1
            pass
        if b.s[b.pos - 1] != '1' or b.left() != 1:
            raise ValueError('no closing 1 before the last bit')
        b.bit()  # another frame begins in the packet
        if b.left():
            raise ValueError('%d bits left after the frame' % b.left())

    def subframe(self, b):
        f, C = self.f, self.f.channels
        off = min(ch.done for ch in self.ch)
        n = [ch.subs[ch.cur] for ch in self.ch if ch.done == off][0]
        idx = [c for c, ch in enumerate(self.ch) if ch.done == off and ch.subs[ch.cur] == n]
        nb = len(f.bands[n]) - 1
        ext = ''
        if b.bit():  # extended header
            k = b.get(2) or b.get(b.get(4)) + 1
            ext = b.s[b.pos:b.pos + k]
            b.pos += k
        if b.bit():
            raise ValueError('reserved bit set (a coding mode not worked out)')
        groups = []
        if C > 1:
            if b.bit():
                raise ValueError('channel transform bit')
            left = list(idx)
            while left:
                members = [c for c in left if b.bit()] if len(left) > 2 else list(left)
                if not members:
                    raise ValueError('empty group')
                kind = None
                if len(members) == 2:
                    if b.bit():
                        if b.bit():
                            raise ValueError('pair transform 11')
                    else:
                        kind = 'pair'
                elif len(members) > 2 and b.bit():
                    if b.bit():
                        m = len(members)
                        kind = ('rotation', [b.get(6) for _ in range(m * (m - 1) // 2)], [b.bit() for _ in range(m)])
                    else:
                        kind = 'default'
                flags = None
                if kind:
                    flags = [1] * nb if b.bit() else [b.bit() for _ in range(nb)]
                groups.append((members, kind, flags))
                left = [c for c in left if c not in members]
        transmit = {c: b.bit() for c in idx}
        qs = {}
        tops = {c: 0 for c in idx}  # past each channel's last coefficient set
        nz = {c: [] for c in idx}   # the bins it has set
        if any(transmit.values()):
            counts = b.bit()
            nvec = {c: (b.get(w.num_vec_bits(n)) << 2 if counts else n) for c in idx}
            step = b.get(6)
            step = step - 64 if step >= 32 else step
            q = (90 * f.bits >> 4) + step
            if step in (-32, 31):
                extra = 0
                while True:
                    s5 = b.get(5)
                    extra += s5
                    if s5 != 31:
                        break
                q += extra if step == 31 else -extra
            qs = {c: q for c in idx}
            if len(idx) > 1:
                ml = b.get(3)
                for c in idx:
                    if b.bit():
                        qs[c] += b.get(ml) + 1 if ml else 1
            for c in idx:
                self.scale_factors(b, c, n, nb)
            for c in idx:
                if transmit[c]:
                    self.nz = []
                    tops[c] = self.coefficients(b, n, nvec[c], counts)
                    nz[c] = self.nz
        self.log.append({'off': off, 'n': n, 'idx': idx, 'transmit': transmit, 'qs': qs, 'groups': groups, 'ext': ext, 'tops': tops, 'nz': nz})
        for c in idx:
            self.ch[c].done += n
            self.ch[c].cur += 1

    def scale_factors(self, b, c, n, nb):
        ch = self.ch[c]
        if ch.cur == 0 or b.bit():
            if not ch.reuse:
                b.get(2)
                for _ in range(nb):
                    read(w.code('sf'), b)
            else:
                i = 0
                while i < nb:
                    run, level = read(w.code('sfrl'), b)
                    if level == 0 and run == 1:
                        break
                    if level == 0:
                        skip = (b.get(14) & 63) >> 1
                    else:
                        skip = run
                        b.bit()
                    i += skip
                    if i >= nb:
                        raise ValueError('scale factor change past the last band')
                    i += 1
            ch.reuse = True

    def coefficients(self, b, n, nvec, counts):
        table = b.bit()
        cur, zeros, rl = 0, 0, False
        top = 0
        while (counts or not rl) and cur + 3 < nvec:
            v = read(w.code('vec4'), b)[0]
            if v == 0xffff:
                vals = []
                for _ in range(2):
                    u = read(w.code('vec2'), b)[0]
                    if u == 0xffff:
                        for _ in range(2):
                            x = read(w.code('vec1'), b)[0]
                            vals.append(100 + w_large(b) if x == 0xffff else x)
                    else:
                        vals += [u >> 4, u & 15]
            else:
                vals = [v >> 12, v >> 8 & 15, v >> 4 & 15, v & 15]
            for x in vals:
                if x:
                    b.bit()
                    zeros = 0
                    top = cur + 1
                    self.nz.append(cur)
                else:
                    zeros += 1
                    rl = rl or zeros > n >> 8
                cur += 1
        pos = cur
        esc_bits = (n - 1).bit_length()
        while pos < n:
            run, level = read(w.code('coef%d' % table), b)
            if level:
                pos += run
                b.bit()
            elif run == 1:
                break
            else:
                w_large(b)
                if b.bit():
                    if b.bit():
                        if b.bit():
                            raise ValueError('escape run 111')
                        pos += b.get(esc_bits) + 4
                    else:
                        pos += b.get(2) + 1
                b.bit()
            if pos >= n:
                raise ValueError('coefficient past the block')
            self.nz.append(pos)
            pos += 1
            top = pos
        return top

def w_large(b):
    n = 8
    if b.bit():
        n += 8
        if b.bit():
            n += 8
            if b.bit():
                n += 7
    return b.get(n)
