# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The loop filter in interlaced frame P pictures: random streams (ifuzz.IGen, I then P), Windows' output against GVG's
P picture with its loop filter off (a probes build: vt_lf_pq 99), filtered by a model whose edge decisions are tried
in turn. Edges as in I pictures (lf_ifr.py): horizontal ones within each field, at macroblock edges and line 8 of
macroblocks by frame; vertical ones every 8 columns in groups of four lines of a field.

  python lf_ifp.py [--seeds N] [--config NAME]
"""
import sys
import numpy as np
import wmvlib as W, compare_frames as C, ifuzz as Z, lf_read as R

def run(seed, cfg, w=64, h=64):
    g = Z.IGen(w, h, seed, **cfg)
    units, kinds = g.stream(2)
    A, _, _, _ = W.decode('WVC1', w, h, g.priv, units)
    C.ours('WVC1', w, h, g.priv, units[:0])
    C._t.vt_lf_pq(99)
    info, extra = C.probe('WVC1', w, h, g.priv, units, 1)
    C._t.vt_probe(1)
    U, _ = C.ours('WVC1', w, h, g.priv, units)
    C._t.vt_lf_pq(0)
    return A[1], U[1], info, extra[2]

def line(flat, base, step, pq):
    return R.line(flat, base, step, pq)

def group_h(img, x, y, step, pq):
    w = img.shape[1]
    flat = img.reshape(-1)
    base = y * w + x
    if line(flat, base + 2, step * w, pq):
        for k in (0, 1, 3):
            line(flat, base + k, step * w, pq)

def group_v(img, x, y, par, pq):
    w = img.shape[1]
    flat = img.reshape(-1)
    base = (y + par) * w + x
    if line(flat, base + 4 * w, 1, pq):
        for k in (0, 1, 3):
            line(flat, base + 2 * k * w, 1, pq)

class MBI:
    def __init__(self, d):
        self.intra = d['intra']
        self.pat = d['pat']
        self.mv = d['mv']
        self.fmv = d['way']      # (o[30])
        self.ftx = d['direct']   # (o[31])
        self.skip = d['skip']

    def block_at(self, col, parity, half):
        """The luma block holding lines of this parity in the macroblock's upper (half 0) or lower half (frame lines)."""
        return 2 * parity + col if self.ftx else 2 * half + col

    def mv_at(self, col, parity, half):
        return tuple(self.mv[2 * parity + col] if self.fmv else self.mv[2 * half + col])

def filt_luma(U, info, mbw, mbh, pq, decide):
    img = U.astype(int).copy()
    for mby in range(mbh):
        for mbx in range(mbw):
            m = info[mby * mbw + mbx]
            for col in (0, 1):
                x = mbx * 16 + col * 8
                for par in (0, 1):
                    if mby:
                        a = info[(mby - 1) * mbw + mbx]
                        if decide(a, a.block_at(col, par, 1), a.mv_at(col, par, 1), m, m.block_at(col, par, 0), m.mv_at(col, par, 0)):
                            for xx in (x, x + 4):
                                group_h(img, xx, mby * 16 + par, 2, pq)
                    if not m.ftx and decide(m, m.block_at(col, par, 0), m.mv_at(col, par, 0), m, m.block_at(col, par, 1), m.mv_at(col, par, 1)):
                        for xx in (x, x + 4):
                            group_h(img, xx, mby * 16 + 8 + par, 2, pq)
    for mby in range(mbh):
        for y8 in (0, 8):
            for par in (0, 1):
                half = y8 // 8
                for x in range(8, mbw * 16, 8):
                    mxl, coll = (x - 1) // 16, ((x - 1) % 16) // 8
                    mxr, colr = x // 16, (x % 16) // 8
                    a, c = info[mby * mbw + mxl], info[mby * mbw + mxr]
                    if decide(a, a.block_at(coll, par, half), a.mv_at(coll, par, half), c, c.block_at(colr, par, half), c.mv_at(colr, par, half)):
                        group_v(img, x, mby * 16 + y8, par, pq)
    return img

def filt_internal(U, info, mbw, mbh, pq, luma=True, vfield=True, plane=0):
    """Only the edges inside split transform blocks, halves by the coefficients on either side (as progressive)."""
    img = np.pad(U.astype(int), ((0, 16), (0, 0)), mode='edge')
    n = 16 if luma else 8
    blocks = range(4) if luma else [plane + 3]
    for pass_ in ('h', 'v'):
        for mby in range(mbh):
            for mbx in range(mbw):
                m = info[mby * mbw + mbx]
                ftx = m['direct'] and luma
                for b in blocks:
                    sp, pat = m['split'][b], m['pat'][b]
                    col, row = (b & 1, b >> 1) if luma else (0, 0)
                    x0 = mbx * n + col * 8
                    if pass_ == 'h' and sp & 1:
                        for half, bits in ((0, 10), (4, 5)):
                            if not pat & bits:
                                continue
                            if ftx:
                                group_h(img, x0 + half, mby * 16 + row + 8, 2, pq)
                            else:
                                for par in (0, 1):
                                    group_h(img, x0 + half, mby * n + row * 8 + 4 + par, 2, pq)
                    if pass_ == 'v' and sp & 2:
                        for vh, bits in ((0, 12), (1, 3)):
                            if not pat & bits:
                                continue
                            if ftx:
                                group_v(img, x0 + 4, mby * 16 + vh * 8, row, pq)
                            elif vfield:
                                for par in (0, 1):
                                    group_v(img, x0 + 4, mby * n + row * 8 + vh * 4 - par + par, par, pq) if False else None
                                    group_v(img, x0 + 4, mby * n + row * 8, par, pq) if vh == 0 else None
                            else:
                                y = mby * n + row * 8 + vh * 4
                                w = img.shape[1]
                                flat = img.reshape(-1)
                                base = y * w + x0 + 4
                                if line(flat, base + 2 * w, 1, pq):
                                    for k in (0, 1, 3):
                                        line(flat, base + k * w, 1, pq)
    return img[:U.shape[0]]

def d_all(a, ba, va, c, bc, vc):
    return True

def d_basic(a, ba, va, c, bc, vc):
    return bool(a.intra[ba] or c.intra[bc] or a.pat[ba] or c.pat[bc] or va != vc)

if __name__ == '__main__':
    a_ = sys.argv[1:]
    n = int(a_[a_.index('--seeds') + 1]) if '--seeds' in a_ else 6
    cfg = Z.CONFIGS[a_[a_.index('--config') + 1]] if '--config' in a_ else dict(p=1, loop=1, vstx=0)
    data = [run(s, cfg) for s in range(1, n + 1)]
    for name, dec in (('all edges', d_all), ('intra, coded or vectors differ', d_basic)):
        good = 0
        for A, U, info, pq in data:
            mbi = [MBI(d) for d in info]
            m = filt_luma(U[0], mbi, 4, 4, pq, dec)
            good += np.array_equal(m, A[0].astype(int))
        print('%-32s luma %d of %d' % (name, good, n))
