# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random WMV 7 predicted frames and the model's picture of them, to the sample, built up from what is measured:
skipped macroblocks (the reference's), inter (vector by median prediction, motion compensation with the frame's
rounding, chroma vectors by H.263's rule, coefficients from the chroma intra tables in the inter scan, every place
dequantised 2q|L| + ((q - 1) | 1), added to the prediction), intra (as key frames, DC predictors from intra
neighbours in this frame, else the defaults; with inter-intra prediction, block 0's and chroma's DC from the
neighbour the direction code names), table selectors per macroblock, escapes. README.md has the details.

check(n, seed, ...) puts random sequences (a key frame from w7frame.Model, then predicted frames) to Windows."""
import json, os, random
import numpy as np
import w8lib as L, w7lab as K, w7model as M, w7frame as WF
import idct_fit as F

MBP = {tuple(v): c for c, v in json.load(open(os.path.join(L.DATA, 'mb_p_codes.json'))).items()}
MVJ = json.load(open(os.path.join(L.DATA, 'mv_codes.json')))
MVC = {t: {tuple(v): c for c, v in MVJ[str(t)]['codes'].items()} for t in (0, 1)}
SCAN_INTER = [tuple(p) for p in M.SCANS['inter']]


def mv_bits(table, d):
    if d in MVC[table]:
        return MVC[table][d]
    return MVJ[str(table)]['escape'] + L.ub(d[0] + 32, 6) + L.ub(d[1] + 32, 6)


def median(a, b, c):
    return max(min(a, b), min(max(a, b), c))


def wrap(v):
    return v + 64 if v <= -64 else (v - 64 if v >= 64 else v)


def diff_for(v, p):
    """The difference (-32..31 each way) whose sum with the prediction, wrapped into -64..63, is v; None if none."""
    out = []
    for a, b in ((v[0], p[0]), (v[1], p[1])):
        d = next((d for d in (a - b, a - b - 64, a - b + 64) if -32 <= d <= 31 and wrap(b + d) == a), None)
        if d is None:
            return None
        out.append(d)
    return tuple(out)


def chroma_mv(v):
    return (v >> 1) | (v & 1)


def mc(plane, mx, my, x0, y0, size, rnd):
    """The block displaced by (mx, my) half pixels, bilinear with the frame's rounding, edges extended."""
    ys = np.clip(np.arange(y0 + (my >> 1), y0 + (my >> 1) + size + 1), 0, plane.shape[0] - 1)
    xs = np.clip(np.arange(x0 + (mx >> 1), x0 + (mx >> 1) + size + 1), 0, plane.shape[1] - 1)
    b = plane[np.ix_(ys, xs)].astype(int)
    hx, hy = mx & 1, my & 1
    if hx and hy:
        return (b[:-1, :-1] + b[:-1, 1:] + b[1:, :-1] + b[1:, 1:] + 2 - rnd) >> 2
    if hx:
        return (b[:-1, :-1] + b[:-1, 1:] + 1 - rnd) >> 1
    if hy:
        return (b[:-1, :-1] + b[1:, :-1] + 1 - rnd) >> 1
    return b[:-1, :-1]


class PModel:
    def __init__(self, ref_planes, mbw, mbh, q, rng, rnd, rl=0, mv_table=0, use_skip=1, odds=(0.3, 0.6, 0.1),
                 coded_odds=0.5, max_codes=4, vrange=12, inside=True, esc_odds=0.0, inter_intra=False,
                 intra_nb='level', per_mb=False, sel_inter='before_mv', sel_intra='after_aic', dc_table=0):
        self.inter_intra, self.intra_nb, self.dc_table = inter_intra, intra_nb, dc_table
        self.mbp = MBP
        self.per_mb, self.sel_inter, self.sel_intra = per_mb, sel_inter, sel_intra
        self.ref = [p.astype(int) for p in ref_planes]
        self.mbw, self.mbh, self.q, self.rng, self.rnd = mbw, mbh, q, rng, rnd
        self.rl, self.mv_table, self.use_skip, self.odds = rl, mv_table, use_skip, odds
        self.coded_odds, self.max_codes, self.vrange, self.inside = coded_odds, max_codes, vrange, inside
        self.all_inter = [M.RandomBlocks('intra_chroma%d' % s, rng, esc_odds) for s in range(3)]
        self.all_intra = [{'luma': M.RandomBlocks('intra_luma%d' % s, rng, esc_odds),
                           'chroma': M.RandomBlocks('intra_chroma%d' % s, rng, esc_odds)} for s in range(3)]
        self.inter_tab, self.intra_tab = self.all_inter[rl], self.all_intra[rl]
        self.sel = None
        self.esc3 = M.Esc3(q, rng)
        self.planes = [np.zeros_like(p) for p in self.ref]
        self.mvs = {}
        self.dc = [{}, {}, {}]      # DC levels of this frame's intra blocks
        self.levels = [{}, {}, {}]  # their final AC levels, for AC prediction
        self.kinds = {}             # each macroblock's kind, for reports
        self.blk_coded = {}         # (plane, bx, by): whether the block has coefficients (AC for intra)

    def pixel_dc(self, pl, bx, by):
        """The DC predictor inter-intra prediction takes from a neighbouring block: an intra block's own DC level
        (p_debug.py), any other block's pixels as a level, ((sum + 4) >> 3) // scale (aic_fit.py, aic_fit_planes.py).
        intra_nb='pixels' takes pixels from intra blocks too (wrong, for comparison)."""
        if self.intra_nb == 'level' and (bx, by) in self.dc[pl]:
            return self.dc[pl][(bx, by)]
        s = M.dc_scale(self.q)
        total = int(self.planes[pl][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8].sum())
        return ((total + 4) >> 3) // s

    def intra_block(self, pl, bx, by, acpred, aic=None, n=0):
        """A key-frame-like block; DC and AC prediction from this frame's intra blocks only (others: defaults). aic:
        the inter-intra direction (0 left, 1 top) for block 0 or the chroma blocks (n: 0-5), from this picture's
        pixels; blocks 1 and 2 then from block 0 (left, top), block 3 by the gradients."""
        q, p0 = self.q, M.dc_pred0(self.q)
        dcs = self.dc[pl]
        if aic is not None and n in (0, 4, 5):
            from_top = aic == 1
            if from_top:
                c = self.pixel_dc(pl, bx, by - 1) if by > 0 else p0
                a = b = c
            else:
                a = self.pixel_dc(pl, bx - 1, by) if bx > 0 else p0
                b = c = a
        elif aic is not None and n in (1, 2):
            from_top = n == 2
            a, c = dcs[(bx - 1, by)] if n == 1 else None, dcs[(bx, by - 1)] if n == 2 else None
            b = None
        else:
            a, b, c = dcs.get((bx - 1, by), p0), dcs.get((bx - 1, by - 1), p0), dcs.get((bx, by - 1), p0)
            from_top = abs(a - b) < abs(b - c)
        d = self.rng.randrange(-8, 9)
        dcs[(bx, by)] = (c if from_top else a) + d
        scan = M.S0 if not acpred else (M.SCAN['intra_acpred_top'] if from_top else M.SCAN['intra_acpred_left'])
        kind = 'luma' if pl == 0 else 'chroma'
        ac_bits, coefs = '', {}
        if self.rng.random() < self.coded_odds:
            ac_bits, coefs = self.intra_tab[kind].block(self.max_codes, scan, self.esc3)
            if ac_bits is None:
                ac_bits, coefs = '', {}
        lv = np.zeros((8, 8), int)
        for (v, u), x in coefs.items():
            lv[v, u] = x
        if acpred:
            nb = self.levels[pl].get((bx, by - 1) if from_top else (bx - 1, by))
            if nb is not None:
                if from_top:
                    lv[0, 1:] += nb[0, 1:]
                else:
                    lv[1:, 0] += nb[1:, 0]
        self.levels[pl][(bx, by)] = lv
        co = np.zeros((8, 8), np.int64)
        co[0, 0] = dcs[(bx, by)] * M.dc_scale(q)
        for v in range(8):
            for u in range(8):
                if u or v:
                    co[v, u] = M.dequant_ac(int(lv[v, u]), q)
        self.planes[pl][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8] = np.clip(F.mpeg2_ref(co), 0, 255)
        self.blk_coded[(pl, bx, by)] = bool(ac_bits)
        return WF.dc_bits(kind, d, self.dc_table), ac_bits

    def intra_mb(self, mbx, mby):
        acpred = self.rng.randrange(2)
        aic_bits, dirs = '', (None, None)
        if self.inter_intra:
            code = self.rng.randrange(4)
            aic_bits = ['0', '10', '110', '111'][code]
            dirs = ((0, 1, 0, 1)[code], (0, 0, 1, 1)[code])  # (luma block 0, chroma): 0 left, 1 top
        self.kinds[(mbx, mby)] = 'intra acpred %d aic %s' % (acpred, aic_bits or '-')
        blocks, pattern = [], 0
        for i in range(6):
            if i < 4:
                blk = self.intra_block(0, 2 * mbx + (i & 1), 2 * mby + (i >> 1), acpred,
                                       dirs[0] if self.inter_intra else None, i)
            else:
                blk = self.intra_block(i - 3, mbx, mby, acpred, dirs[1] if self.inter_intra else None, i)
            blocks.append(blk)
            pattern |= (1 if blk[1] else 0) << (5 - i)
        self.mvs[(mbx, mby)] = (0, 0)
        sel = self.sel_bits(pattern)
        head = str(acpred) + (sel + aic_bits if self.sel_intra == 'after_acpred' else aic_bits + sel)
        if self.sel_intra == 'before_acpred':
            head = sel + str(acpred) + aic_bits
        return self.coded_prefix() + self.mbp[(1, pattern)] + head + ''.join(d + a for d, a in blocks)

    def skip_code(self):
        return '1'

    def coded_prefix(self):
        """What a coded macroblock starts with: WMV 7's skip bit 0 when skip codes are in use (WMV 8: nothing, its
        skip map is in the header)."""
        return '0' if self.use_skip else ''

    def choose_tables(self):
        if self.per_mb:
            self.sel = self.rng.randrange(3)
            self.inter_tab, self.intra_tab = self.all_inter[self.sel], self.all_intra[self.sel]

    def sel_bits(self, pattern):
        return ['0', '10', '11'][self.sel] if self.per_mb and pattern else ''

    def inter_block(self, pl, x0, y0, pred):
        bits, coefs = '', {}
        if self.rng.random() < self.coded_odds:
            bits, coefs = self.inter_tab.block(self.max_codes, SCAN_INTER, self.esc3, inter=True)
            if bits is None:
                bits, coefs = '', {}
        co = np.zeros((8, 8), np.int64)
        for (v, u), lv in coefs.items():
            co[v, u] = M.dequant_ac(lv, self.q)
        out = pred + (F.mpeg2_ref(co) if coefs else 0)
        self.planes[pl][y0:y0 + 8, x0:x0 + 8] = np.clip(out, 0, 255)
        self.blk_coded[(pl, x0 // 8, y0 // 8)] = bool(coefs)
        return bits

    pred_bits = ''  # bits a predictor choice adds before the vector difference (WMV 8)

    def after_mv(self, v):
        """Bits after the vector difference (WMV 8's sub-pixel bit); also where a model picks what they say."""
        return ''

    def mc_luma(self, v, x0, y0):
        return mc(self.ref[0], v[0], v[1], x0, y0, 8, self.rnd)

    def inter_head(self, sel, pre, mvb):
        """An inter macroblock's bits after its code: the selector, the predictor choice, the vector difference."""
        return pre + mvb + sel if self.sel_inter == 'after_mv' else sel + pre + mvb

    slice_rows = 0  # rows per slice (the key frame's slice code - 22 slices), for vector prediction; 0: one slice

    def predict_mv(self, mbx, mby):
        A = self.mvs.get((mbx - 1, mby), (0, 0))
        if mby == 0 or (self.slice_rows and mby % self.slice_rows == 0):
            return A
        B = self.mvs.get((mbx, mby - 1), (0, 0))
        C = self.mvs.get((mbx + 1, mby - 1), (0, 0)) if mbx + 1 < self.mbw else (0, 0)
        return (median(A[0], B[0], C[0]), median(A[1], B[1], C[1]))

    def random_mv(self, mbx, mby):
        while True:
            v = (self.rng.randrange(-self.vrange, self.vrange + 1), self.rng.randrange(-self.vrange, self.vrange + 1))
            if not self.inside:
                return v
            x, y = mbx * 16 + (v[0] >> 1), mby * 16 + (v[1] >> 1)
            if 0 <= x and x + 17 <= 16 * self.mbw and 0 <= y and y + 17 <= 16 * self.mbh:
                return v

    def frame_bits(self):
        out = ''
        for k in range(self.mbw * self.mbh):
            mbx, mby = k % self.mbw, k // self.mbw
            r = self.rng.random()
            kind = 'skip' if r < self.odds[0] and self.use_skip else ('intra' if r >= 1 - self.odds[2] else 'inter')
            if kind != 'skip':
                self.choose_tables()
            if kind == 'intra':
                out += self.intra_mb(mbx, mby)
                continue
            self.kinds[(mbx, mby)] = kind
            if kind == 'skip':
                out += self.skip_code()
                self.mvs[(mbx, mby)] = (0, 0)
                for pl, s in ((0, 16), (1, 8), (2, 8)):
                    self.planes[pl][mby * s:mby * s + s, mbx * s:mbx * s + s] = self.ref[pl][mby * s:mby * s + s, mbx * s:mbx * s + s]
                continue
            p = self.predict_mv(mbx, mby)
            v = self.random_mv(mbx, mby)
            while diff_for(v, p) is None:
                v = self.random_mv(mbx, mby)
            d = diff_for(v, p)
            self.mvs[(mbx, mby)] = v
            post = self.after_mv(v)
            cv = (chroma_mv(v[0]), chroma_mv(v[1]))
            blocks, pattern = [], 0
            for i in range(6):
                if i < 4:
                    x0, y0 = mbx * 16 + (i & 1) * 8, mby * 16 + (i >> 1) * 8
                    pred = self.mc_luma(v, x0, y0)
                    b = self.inter_block(0, x0, y0, pred)
                else:
                    pred = mc(self.ref[i - 3], cv[0], cv[1], mbx * 8, mby * 8, 8, self.rnd)
                    b = self.inter_block(i - 3, mbx * 8, mby * 8, pred)
                blocks.append(b)
                pattern |= (1 if b else 0) << (5 - i)
            out += self.coded_prefix() + self.mbp[(0, pattern)]
            out += self.inter_head(self.sel_bits(pattern), self.pred_bits, mv_bits(self.mv_table, d) + post)
            out += ''.join(blocks)
        return out


def check(n, seed, mbw=4, mbh=3, frames=2, verbose=3, flip=1, kbit=300, only=None, everything=False, slices=False,
          **kw):
    """n random sequences: a key frame, then `frames` predicted frames (each predicting from the one before as
    the model has it); every picture compared with Windows'. only=t: just sequence t, returning (Windows'
    pictures, the model's, the models). everything: each sequence a random bit rate (inter-intra prediction as it
    implies, aic_when.py), flip and frame count, each P frame random skip use, DC table, escapes, selectors, odds."""
    rng = random.Random(seed)
    bad = 0
    slice_code = 23
    for t in range(n):
        if everything:
            kbit = rng.choice([40, 50, 51, 100, 128, 129, 300, 2047])
            flip, frames = rng.randrange(2), rng.randrange(1, 5)
            kw['inter_intra'] = kbit <= 128 and 256 * mbw * mbh < 320 * 240  # (aic_when.py, aic_size.py)
            if slices:
                slice_code = rng.randrange(23, 32)
                PModel.slice_rows = max(1, mbh // (slice_code - 22))
        q0 = rng.randrange(1, 32)
        im = WF.Model(mbw, mbh, q0, rng, acpred_odds=0.3, coded_odds=0.8, max_codes=6)
        i_bits = im.frame_bits()
        prev, want, pbits, phdrs, models = im.planes, [im.planes], [], [], [None]
        rnd = 0
        for j in range(frames):
            q = rng.randrange(1, 32)
            rl, mvt = rng.randrange(3), rng.randrange(2)
            if everything:
                a, b = sorted((rng.random(), rng.random()))
                kw.update(use_skip=rng.randrange(2), dc_table=rng.randrange(2), esc_odds=rng.choice([0, 0.1, 0.3]),
                          per_mb=kbit > 50 and rng.random() < 0.5, odds=(a, b - a, 1 - b), coded_odds=rng.random(),
                          max_codes=rng.randrange(1, 8), inside=rng.random() < 0.5, vrange=rng.choice([4, 12, 40]))
            pm = PModel(prev, mbw, mbh, q, rng, rnd, rl=rl, mv_table=mvt, **kw)
            pbits.append(pm.frame_bits())
            phdrs.append(dict(q=q, skip=pm.use_skip, rl=rl, mv=mvt, dc=pm.dc_table, per_mb_rl=1 if pm.per_mb else 0))
            want.append(pm.planes)
            models.append(pm)
            prev = pm.planes
            rnd = rnd ^ 1 if flip else 0
        if only is not None and t != only:
            continue
        fr, _ = K.sequence(i_bits, pbits, 16 * mbw, 16 * mbh, '0',
                           dict(q=q0, kbit=kbit, per_mb_rl=0, slice_code=slice_code, flip=flip), phdrs)
        msgs = []
        if len(fr) != frames + 1:
            msgs.append('%d of %d pictures' % (len(fr), frames + 1))
        for j, f in enumerate(fr[:frames + 1]):
            d = [np.argwhere(f[i].astype(int) != want[j][i]) for i in range(3)]
            if any(len(x) for x in d):
                msgs.append('picture %d: %s' % (j, ', '.join('plane %d %d samples, first %s' % (i, len(x), x[0].tolist())
                                                            for i, x in enumerate(d) if len(x))))
                if models[j] is not None and verbose:
                    mbsz = (16, 8, 8)
                    bad_mbs = sorted({(int(x) // mbsz[i], int(y) // mbsz[i]) for i in range(3) for y, x in d[i]})
                    msgs.append('macroblocks %s' % ', '.join('(%d,%d) %s' % (a, b, models[j].kinds.get((a, b)))
                                                              for a, b in bad_mbs[:4]))
                break
        if msgs:
            bad += 1
            if bad <= verbose:
                print('sequence %d: %s' % (t, '; '.join(msgs)))
        if only is not None:
            PModel.slice_rows = 0
            return fr, want, models
    PModel.slice_rows = 0
    print('%d of %d sequences exact' % (n - bad, n))
    return bad
