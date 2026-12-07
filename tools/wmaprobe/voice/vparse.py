# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA Voice bitstream structure (hypotheses under test): parse packets, superframes, frames; check the packets'
spillover counts against where superframes end."""
import vlib as V

class Bits:
    def __init__(self, s, pos=0):
        self.s, self.pos = s, pos
    def get(self, n):
        if n == 0:
            return 0
        if self.pos + n > len(self.s):
            raise EOFError
        v = int(self.s[self.pos:self.pos + n], 2)
        self.pos += n
        return v

def ceil_log2(x):
    return (x - 1).bit_length()

# frame type codes: 00 01 10, 11 00 / 01 / 10, 1111 00 ..., the last four 12 ones + 2 bits
def frame_type_code(b):
    n = 0
    while n < 5:
        v = b.get(2)
        if v != 3:
            return 3 * n + v
        n += 1
    return 18 + b.get(2)

# per type: blocks, acb ('none', 'asym', 'hamming'), fcb ('silence', 'hard', 'aw', 'exc'), double pulses
TYPES = [(1, 'none', 'silence', 0), (2, 'none', 'hard', 0), (2, 'asym', 'aw', 0), (2, 'asym', 'exc', 2),
         (2, 'asym', 'exc', 5), (4, 'asym', 'exc', 0), (4, 'asym', 'exc', 2), (4, 'asym', 'exc', 5),
         (2, 'hamming', 'exc', 0), (2, 'hamming', 'exc', 2), (2, 'hamming', 'exc', 5), (4, 'hamming', 'exc', 0),
         (4, 'hamming', 'exc', 2), (4, 'hamming', 'exc', 5), (8, 'hamming', 'exc', 0), (8, 'hamming', 'exc', 2),
         (8, 'hamming', 'exc', 5)]

class Fmt:
    def __init__(self, t):
        d = t.codec_data
        self.rate, self.block_align = t.rate, t.block_align
        flags = int.from_bytes(d[18:22], 'little')
        self.flags = flags
        self.apf = flags & 1
        self.lsp16 = bool(flags & 0x1000)
        self.lsps = 16 if self.lsp16 else 10
        self.q_mode = bool(flags & 0x2000)
        self.spill_bits = 3 + ceil_log2(t.block_align)
        b = Bits(V.bits(d[22:]))
        self.vbm = [-1] * 25
        cnt = [0] * 8
        for n in range(17):
            r = b.get(3)
            self.vbm[r * 3 + cnt[r]] = n
            cnt[r] += 1
        r = t.rate
        self.min_pitch = ((r << 8) // 400 + 50) >> 8
        self.max_pitch = ((r << 8) * 37 // 2000 + 50) >> 8
        pr = self.max_pitch - self.min_pitch
        self.pitch_bits = ceil_log2(pr)
        self.conv = [self.min_pitch, (pr * 25) >> 6, (pr * 44) >> 6, self.max_pitch - 1]
        self.dhr = (pr >> 3) & ~0xF
        self.dbits = 1 + ceil_log2(self.dhr)
        self.brange = self.conv[2] + self.conv[3] + 1 + 2 * (self.conv[1] - 2 * self.min_pitch)
        self.bbits = ceil_log2(self.brange)

class Parser:
    def __init__(self, fmt, log=None):
        self.f = fmt
        self.log = log
        self.last_pitch = 40
        self.last_acb = 'none'

    def superframe(self, b, residual):
        f = self.f
        start = b.pos
        if not b.get(1):
            raise ValueError('not a speech superframe')
        n_samples = 480
        if b.get(1):
            n_samples = b.get(12)
        if residual:
            b.get(48 if f.lsps == 10 else 60)   # independent part + interpolation + residual stages
        types = []
        for k in range(3):
            if not residual:
                b.get(24 if f.lsps == 10 else 34)
            types.append(self.frame(b))
        if b.get(1):
            r = b.get(4)
            if r > 0:
                b.get(10 * (r + 1))
        if self.log:
            self.log('superframe %d bits, %d samples, frame types %s' % (b.pos - start, n_samples, types))
        return b.pos - start

    def frame(self, b):
        f = self.f
        sym = frame_type_code(b)
        ft = f.vbm[sym]
        if ft < 0:
            raise ValueError('frame type symbol %d unused' % sym)
        nb, acb, fcb, dbl = TYPES[ft]
        pitch = [0] * nb
        if acb == 'asym':
            cur = min(f.min_pitch + b.get(f.pitch_bits), f.max_pitch - 1)
            if self.last_acb == 'none' or 20 * abs(cur - self.last_pitch) > cur + self.last_pitch:
                self.last_pitch = cur
            for n in range(nb):
                fac = 2 * n + 1
                pitch[n] = (fac * cur + (2 * nb - fac) * self.last_pitch + nb) >> (nb.bit_length())
        if fcb == 'silence':
            b.get(8)
        elif fcb == 'aw':
            self.aw_coords(b, pitch)
        last_bp = 0
        for n in range(nb):
            if acb == 'hamming':
                if n == 0:
                    bp = b.get(f.bbits)
                else:
                    bp = last_bp - f.dhr + b.get(f.dbits)
                last_bp = max(f.dhr, min(f.brange - f.dhr, bp))
                pitch[n] = self.conv_pitch(bp) >> 2
            self.block(b, n, nb, acb, fcb, dbl, pitch)
        self.last_acb = acb
        if acb == 'asym':
            self.last_pitch = cur
        elif acb == 'hamming':
            self.last_pitch = pitch[nb - 1]
        else:
            self.last_pitch = 0
        return ft

    def conv_pitch(self, bp):
        c = self.f.conv
        t1, t2, t3 = (c[1] - c[0]) << 2, (c[2] - c[1]) << 1, c[3] - c[2] + 1
        if bp < t1:
            return (c[0] << 2) + bp
        bp -= t1
        if bp < t2:
            return (c[1] << 2) + (bp << 1)
        bp -= t2
        if bp < t3:
            return (c[2] + bp) << 2
        return c[3] << 2

    def aw_coords(self, b, pitch):
        bits = b.get(6)
        self.aw_ext = bits >= 54
        if self.aw_ext:
            b.get(2)
        self.aw_pitch = pitch

    def block(self, b, n, nb, acb, fcb, dbl, pitch):
        if acb == 'none':
            if fcb == 'hard':
                b.get(8)
                b.get(6)
            return
        if fcb == 'aw':
            b.get(12 - 2 * (self.aw_ext and n == 0))     # pulse set 1
            # pulse set 2: an index (bits depend on whether set 1 has pulses) and a sign: not worked out yet
            raise NotImplementedError('aw pulses')
        else:
            ob = 5 - (nb.bit_length() - 1)
            for k in range(5):
                b.get(1)
                b.get(ob)
                if k < dbl:
                    b.get(ob)
        b.get(7)  # gain

def parse_stream(t, data, log=print):
    f = Fmt(t)
    p = Parser(f, log=None)
    A = t.block_align
    npk = len(data) // A
    pk = [V.bits(data[k * A:(k + 1) * A]) for k in range(npk)]
    hdr = []
    for k in range(npk):
        b = Bits(pk[k])
        seq = b.get(4)
        residual = b.get(1)
        nsf = 0
        while True:
            r = b.get(6)
            nsf += r
            if r != 63:
                break
        spill = b.get(f.spill_bits)
        hdr.append((seq, residual, nsf, spill, b.pos))
    # continuous payload
    cat, base = '', []
    for k in range(npk):
        base.append(len(cat))
        cat += pk[k][hdr[k][4]:]
    b = Bits(cat)
    ok = bad = 0
    types = {}
    for k in range(npk):
        seq, residual, nsf, spill, h = hdr[k]
        # superframes that begin in this packet: start after the spillover
        b.pos = base[k] + spill
        for j in range(nsf):
            try:
                p.log = (lambda m: types.setdefault('log', []).append(m))
                p.superframe(b, residual)
            except NotImplementedError as e:
                return dict(ok=ok, bad=bad, stopped='packet %d superframe %d: %s' % (k, j, e), hdr=hdr, types=types)
            except (ValueError, EOFError) as e:
                return dict(ok=ok, bad=bad, stopped='packet %d superframe %d: %r' % (k, j, e), hdr=hdr, types=types)
        # the last superframe should run into the next packet by exactly its spillover
        if k + 1 < npk:
            end_in_next = b.pos - base[k + 1]
            if end_in_next == hdr[k + 1][3] or (hdr[k + 1][3] == 0 and end_in_next <= 0):
                ok += 1
            else:
                bad += 1
                if log:
                    log('packet %d: parse ends %d bits into packet %d, its spillover says %d' % (k, end_in_next, k + 1, hdr[k + 1][3]))
    return dict(ok=ok, bad=bad, stopped=None, hdr=hdr, types=types)
