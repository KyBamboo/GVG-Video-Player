# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random WMV 7 key frames and the model's picture of them, to the sample: DC prediction (from the left or the top by
the gradients around the top-left, the corner predictor 1024 / scale), the pattern prediction rule, the scans (plain
without AC prediction, else by the DC prediction's direction), AC prediction (the neighbour's first column or row of
levels added), dequantisation (DC times its scale, AC 2 q level + ((q - 1) | 1)) and the MPEG-2 reference fast
inverse transform (idct_fit.py)."""
import random
import numpy as np
import w8lib as L, w7lab as K, w7model as M
import idct_fit as F

DCC = {k + str(t): {v: c for c, v in M.DCJ[k + str(t)]['codes'].items()} for k in ('luma', 'chroma') for t in (0, 1)}


def dc_bits(kind, d, table=0):
    return DCC[kind + str(table)][abs(d)] + ('' if d == 0 else ('0' if d > 0 else '1'))


class Model:
    def __init__(self, mbw, mbh, q, rng, acpred_odds=0.5, coded_odds=0.5, max_codes=8, rl=0, rl_chroma=0, dc=0,
                 esc_odds=0.0, slice_rows=0, resets=(), per_mb=False, sel_after_acpred=False, idct=None):
        self.mbw, self.mbh, self.q, self.rng = mbw, mbh, q, rng
        self.idct = idct or F.mpeg2_ref
        self.slice_rows, self.resets = slice_rows, resets
        self.per_mb, self.sel_after_acpred = per_mb, sel_after_acpred
        self.all_tables = [{'luma': M.RandomBlocks('intra_luma%d' % s, rng, esc_odds),
                            'chroma': M.RandomBlocks('intra_chroma%d' % s, rng, esc_odds)} for s in range(3)]
        self.acpred_odds, self.coded_odds, self.max_codes = acpred_odds, coded_odds, max_codes
        self.rl, self.rl_chroma, self.dct = rl, rl_chroma, dc
        self.tables = {'luma': M.RandomBlocks('intra_luma%d' % rl, rng, esc_odds),
                       'chroma': M.RandomBlocks('intra_chroma%d' % rl_chroma, rng, esc_odds)}
        self.esc3 = M.Esc3(q, rng)
        self.planes = [np.zeros((16 * mbh, 16 * mbw), int), np.zeros((8 * mbh, 8 * mbw), int),
                       np.zeros((8 * mbh, 8 * mbw), int)]
        self.dc = [{}, {}, {}]
        self.levels = [{}, {}, {}]  # final levels of each block (8x8), for AC prediction

    def block(self, pl, bx, by, acpred):
        q, p0 = self.q, M.dc_pred0(self.q)
        dcs = self.dc[pl]
        # a slice's first row: what lies above counts as outside the picture (for what the resets say)
        top_ok = not (self.slice_rows and by % ((2 if pl == 0 else 1) * self.slice_rows) == 0)
        a = dcs.get((bx - 1, by), p0)
        b = dcs.get((bx - 1, by - 1), p0) if top_ok or 'dc' not in self.resets else p0
        c = dcs.get((bx, by - 1), p0) if top_ok or 'dc' not in self.resets else p0
        from_top = abs(a - b) < abs(b - c)
        d = self.rng.randrange(-8, 9)
        dcs[(bx, by)] = (c if from_top else a) + d
        scan = M.S0 if not acpred else (M.SCAN['intra_acpred_top'] if from_top else M.SCAN['intra_acpred_left'])
        kind = 'luma' if pl == 0 else 'chroma'
        ac_bits, coefs = '', {}
        if self.rng.random() < self.coded_odds:
            ac_bits, coefs = self.tables[kind].block(self.max_codes, scan, self.esc3)
            if ac_bits is None:
                ac_bits, coefs = '', {}
        lv = np.zeros((8, 8), int)
        for (v, u), x in coefs.items():
            lv[v, u] = x
        if acpred:
            nb = self.levels[pl].get((bx, by - 1) if from_top else (bx - 1, by))
            if from_top and not top_ok and 'ac' in self.resets:
                nb = None
            if nb is not None:
                if from_top:
                    lv[0, 1:] += nb[0, 1:]
                else:
                    lv[1:, 0] += nb[1:, 0]
        self.levels[pl][(bx, by)] = lv
        self.coefs = getattr(self, 'coefs', {})
        co = np.zeros((8, 8), np.int64)
        self.coefs[(pl, bx, by)] = co
        co[0, 0] = dcs[(bx, by)] * M.dc_scale(q)
        for v in range(8):
            for u in range(8):
                if u or v:
                    co[v, u] = M.dequant_ac(int(lv[v, u]), q)
        self.planes[pl][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8] = np.clip(self.idct(co), 0, 255)
        return dc_bits(kind, d, self.dct), ac_bits

    def frame_bits(self):
        mbs = []
        for k in range(self.mbw * self.mbh):
            mbx, mby = k % self.mbw, k // self.mbw
            acpred = 1 if self.rng.random() < self.acpred_odds else 0
            if self.per_mb:
                sel = self.rng.randrange(3)
                self.tables = self.all_tables[sel]
            blocks = []
            for i in range(6):
                if i < 4:
                    blocks.append(self.block(0, 2 * mbx + (i & 1), 2 * mby + (i >> 1), acpred))
                else:
                    blocks.append(self.block(i - 3, mbx, mby, acpred))
            sel_bits = ''
            if self.per_mb and any(ac for dc, ac in blocks):
                sel_bits = ['0', '10', '11'][sel]
            mbs.append((acpred, blocks, sel_bits))
        return K.mb_bits(mbs, self.mbw, self.slice_rows, 'pattern' in self.resets, self.sel_after_acpred)


def show(f, m):
    """The blocks where Windows' frame and the model differ: coefficients, and Windows - model."""
    np.set_printoptions(linewidth=200)
    for pl in range(3):
        d = np.argwhere(f[pl].astype(int) != m.planes[pl])
        for by, bx in sorted({(int(y) // 8, int(x) // 8) for y, x in d}):
            co = m.coefs[(pl, bx, by)]
            print('plane %d block (%d, %d), largest coefficient %d:' % (pl, bx, by, int(np.abs(co).max())))
            print(co)
            print(f[pl][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8].astype(int) - m.planes[pl][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8])


def check(n, seed, mbw=2, mbh=2, verbose=5, tables=False, qmax=31, slice_code=23, everything=False, only=None, **kw):
    """n random frames; tables: each frame's luma, chroma and DC tables at random too; slice_code (23 one slice):
    slices of mbh // (slice_code - 22) macroblock rows; everything: every option at random per frame."""
    rng = random.Random(seed)
    bad = 0
    for t in range(n):
        q = rng.randrange(1, qmax + 1)
        if tables or everything:
            kw.update(rl=rng.randrange(3), rl_chroma=rng.randrange(3), dc=rng.randrange(2))
        if everything:
            slice_code = rng.randrange(23, 32)
            kw.update(per_mb=rng.random() < 0.5, esc_odds=rng.choice([0, 0.1, 0.3]), acpred_odds=rng.random(),
                      coded_odds=rng.random(), max_codes=rng.randrange(1, 9), sel_after_acpred=True)
        rows = mbh // (slice_code - 22)
        m = Model(mbw, mbh, q, rng, slice_rows=rows if rows < mbh else 0, **kw)
        bits = m.frame_bits()
        if only is not None and t < only:
            continue
        f, _ = K.i_frame(bits, w=16 * mbw, h=16 * mbh, q=q, kbit=300 if m.per_mb else 40, per_mb_rl=1 if m.per_mb else 0,
                         slice_code=slice_code, rl=m.rl, rl_chroma=m.rl_chroma, dc=m.dct)
        if only is not None:
            print('frame %d: q %d' % (t, q))
            show(f, m)
            return
        if f is None:
            bad += 1
            if bad <= verbose:
                print('frame %d (q %d): broken' % (t, q))
            continue
        diffs = [np.argwhere(f[i].astype(int) != m.planes[i]) for i in range(3)]
        if any(len(d) for d in diffs):
            bad += 1
            if bad <= verbose:
                print('frame %d (q %d): %s' % (t, q, ', '.join('plane %d: %d samples, first %s' % (
                    i, len(d), d[0].tolist()) for i, d in enumerate(diffs) if len(d))))
    print('%d of %d frames exact' % (n - bad, n))
    return bad
