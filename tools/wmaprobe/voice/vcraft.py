# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Crafted WMA Voice streams: superframes field by field, packed as the encoder lays them out."""
import vlib as V, vparse as P

class Writer:
    def __init__(self, t):
        self.t = t
        self.f = P.Fmt(t)
        self.sym = {ft: self.f.vbm.index(ft) for ft in range(17) if ft in self.f.vbm}
        self.bits = []

    def put(self, v, n):
        if n:
            assert 0 <= v < (1 << n), (v, n)
            self.bits.append(format(v, '0%db' % n))

    def type_code(self, ft):
        s = self.sym[ft]
        if s < 18:
            return '11' * (s // 3) + format(s % 3, '02b')
        return '1' * 12 + format(s - 18, '02b')

    def lsp_i(self, v):
        """Independent LSPs: (v0..v3) for 10 LSPs (8 6 5 5 bits) or the 16-LSP stages."""
        widths = (8, 6, 5, 5) if self.f.lsps == 10 else LSP16_I_BITS
        for x, nb in zip(v, widths):
            self.put(x, nb)

    def frame(self, fr):
        """fr: dict(type, lsp (independent mode), pitch (asymmetric: raw bits value), gain (silence),
        blocks: list of dicts: hard: idx, gain; exc: pulses [(sign, pos, pos2)], gain; hamming: bpitch)."""
        f = self.f
        ft = fr['type']
        nb, acb, fcb, dbl = P.TYPES[ft]
        self.bits.append(self.type_code(ft))
        if acb == 'asym':
            self.put(fr['pitch'], f.pitch_bits)
        if fcb == 'silence':
            self.put(fr['gain'], 8)
        if fcb == 'aw':
            c = fr['code']
            if c < 54:
                self.put(c, 6)
            else:
                self.put(54 + (c - 54) // 4, 6)
                self.put((c - 54) % 4, 2)
        for n, bl in enumerate(fr.get('blocks', [])):
            if acb == 'hamming':
                if n == 0:
                    self.put(bl['bpitch'], f.bbits)
                else:
                    self.put(bl['bpitch_delta'], f.dbits)
            if fcb == 'hard':
                self.put(bl['idx'], 8)
                self.put(bl['gain'], 6)
            elif fcb == 'aw':
                ext = fr['code'] >= 54
                if n == 0:
                    pass
                self.put(bl['val'], 12 - 2 * (ext and n == 0))
                self.put(bl['aidx'], bl['aidx_bits'])
                self.put(bl['sign'], 1)
                self.put(bl['gain'], 7)
            elif fcb == 'exc':
                ob = 5 - (nb.bit_length() - 1)
                for k in range(5):
                    sign, pos, pos2 = bl['pulses'][k]
                    self.put(sign, 1)
                    self.put(pos, ob)
                    if k < dbl:
                        self.put(pos2, ob)
                self.put(bl['gain'], 7)

    def superframe(self, frames, residual_lsp=None):
        self.bits = []
        self.put(1, 1)   # speech
        self.put(0, 1)   # no sample count
        if residual_lsp is not None:
            for x, nb in residual_lsp:
                self.put(x, nb)
        for fr in frames:
            if residual_lsp is None:
                self.lsp_i(fr['lsp'])
            self.frame(fr)
        self.put(0, 1)   # no statistics
        return ''.join(self.bits)

LSP16_I_BITS = None  # (to be measured)

def pack(t, superframes, residual=False):
    f = P.Fmt(t)
    A = t.block_align
    nb = A * 8
    out = bytearray()
    pending = ''   # bits of a superframe still to place
    i, seq = 0, 0
    while i < len(superframes) or pending:
        # how many superframes begin in this packet
        hdr_len = 4 + 1 + 6 + f.spill_bits
        room = nb - hdr_len
        spill = len(pending)
        body = pending[:room]
        pending = pending[len(body):]
        begun = 0
        while not pending and i < len(superframes) and len(body) < room:
            sf = superframes[i]
            take = sf[:room - len(body)]
            body += take
            pending = sf[len(take):]
            begun += 1
            i += 1
        assert begun < 63
        hdr = format(seq & 15, '04b') + str(int(residual)) + format(begun, '06b') + \
            format(min(spill, (1 << f.spill_bits) - 1), '0%db' % f.spill_bits)
        bits = (hdr + body).ljust(nb, '0')
        out += int(bits, 2).to_bytes(A, 'big')
        seq += 1
    return bytes(out)
