# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random MPEG-4 v3 sequences (a key frame from m3key.Model3, then predicted frames): tools/wmv8probe's WMV 7
P-frame model (w7pframe.PModel) with MPEG-4 v3's differences swapped in as they are found, put to Windows' decoder
(check)."""
import random
import numpy as np
import m3lib as M3, m3key as K3
import w7lab as K, w7model as M, w7frame as WF, w7pframe as P7
import idct_fit as F


class PModel3(P7.PModel):
    inter_scan = K3.ZIGZAG  # (the hypothesis; WMV 7 has a scan of its own, P7.SCAN_INTER)

    def __init__(self, *a, **kw):
        kw.setdefault('inter_intra', False)
        super().__init__(*a, **kw)
        self.esc3 = K3.Esc3Fixed()
        # the escape's second form: intra blocks add the longest run, inter blocks that + 1 (as WMV 7 does both)
        for t in [x for ts in self.all_intra for x in ts.values()]:
            if not getattr(t, 'v3_runs', False):
                t.max_run = {k: v - 1 for k, v in t.max_run.items()}
                t.v3_runs = True

    def intra_block(self, pl, bx, by, acpred, aic=None, n=0):
        q = self.q
        s = K3.dc_scale_mpeg4(q, pl > 0)
        p0 = (1024 + s // 2) // s
        dcs = self.dc[pl]
        a, b, c = dcs.get((bx - 1, by), p0), dcs.get((bx - 1, by - 1), p0), dcs.get((bx, by - 1), p0)
        if self.slice_rows and by % ((2 if pl == 0 else 1) * self.slice_rows) == 0:
            b = c = p0  # (a slice's first row: nothing above)
        from_top = abs(a - b) <= abs(b - c)
        d = self.rng.randrange(-8, 9)
        dcs[(bx, by)] = (c if from_top else a) + d
        scan = K3.ZIGZAG if not acpred else (K3.Model3.scan_top if from_top else K3.Model3.scan_left)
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
            top_ok = not (self.slice_rows and by % ((2 if pl == 0 else 1) * self.slice_rows) == 0)
            nb = self.levels[pl].get((bx, by - 1) if from_top else (bx - 1, by))
            if from_top and not top_ok:
                nb = None
            if nb is not None:
                if from_top:
                    lv[0, 1:] += nb[0, 1:]
                else:
                    lv[1:, 0] += nb[1:, 0]
        self.levels[pl][(bx, by)] = lv
        co = np.zeros((8, 8), np.int64)
        co[0, 0] = dcs[(bx, by)] * s
        for v in range(8):
            for u in range(8):
                if u or v:
                    co[v, u] = M.dequant_ac(int(lv[v, u]), q)
        self.planes[pl][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8] = np.clip(F.mpeg2_ref(co), 0, 255)
        self.blk_coded[(pl, bx, by)] = bool(ac_bits)
        return WF.dc_bits(kind, d, self.dc_table), ac_bits

    def inter_block(self, pl, x0, y0, pred):
        bits, coefs = '', {}
        if self.rng.random() < self.coded_odds:
            bits, coefs = self.inter_tab.block(self.max_codes, self.inter_scan, self.esc3, inter=True)
            if bits is None:
                bits, coefs = '', {}
        co = np.zeros((8, 8), np.int64)
        for (v, u), lv in coefs.items():
            co[v, u] = M.dequant_ac(lv, self.q)
        out = pred + (F.mpeg2_ref(co) if coefs else 0)
        self.planes[pl][y0:y0 + 8, x0:x0 + 8] = np.clip(out, 0, 255)
        self.blk_coded[(pl, x0 // 8, y0 // 8)] = bool(coefs)
        return bits


def check(n, seed, mbw=4, mbh=3, frames=2, verbose=3, model=PModel3, rounding='off', slice_code=23, everything=False,
          **kw):
    """n random sequences: a key frame, then `frames` predicted frames, each compared with Windows'. rounding: 'off'
    (0 always), 'alternate' (1, 0, 1... from the first P frame) or 'alternate0' (0, 1, 0...)."""
    rng = random.Random(seed)
    bad = 0
    for t in range(n):
        if everything:
            frames = rng.randrange(1, 5)
            slice_code = rng.randrange(23, 23 + mbh)
        rows = mbh // (slice_code - 22)
        model.slice_rows = rows if rows < mbh else 0
        q0 = rng.randrange(1, 32)
        im = K3.Model3(mbw, mbh, q0, rng, acpred_odds=0.3, coded_odds=0.8, max_codes=6, slice_rows=model.slice_rows,
                       resets=('dc', 'ac'))
        units = [K.L.to_bytes(M3.i_header(q=q0, slice_code=slice_code, rl=im.rl, rl_chroma=im.rl_chroma, dc=im.dct) +
                              im.frame_bits())]
        prev, want, models = im.planes, [im.planes], [None]
        for j in range(frames):
            q = rng.randrange(1, 32)
            rl, mvt = rng.randrange(3), rng.randrange(2)
            args = dict(kw)
            if everything:
                a, b = sorted((rng.random(), rng.random()))
                args.update(use_skip=rng.randrange(2), dc_table=rng.randrange(2), esc_odds=rng.choice([0, 0.1, 0.3]),
                            odds=(a, b - a, 1 - b), coded_odds=rng.random(), max_codes=rng.randrange(1, 8),
                            inside=rng.random() < 0.5 and mbw > 1 and mbh > 1, vrange=rng.choice([4, 12, 40]))
            rnd = 0 if rounding == 'off' else (j + (1 if rounding == 'alternate' else 0)) & 1
            pm = model(prev, mbw, mbh, q, rng, rnd, rl=rl, mv_table=mvt, **args)
            units.append(K.L.to_bytes(M3.p_header(q=q, skip=pm.use_skip, rl=rl, dc=pm.dc_table, mv=mvt) + pm.frame_bits()))
            want.append(pm.planes)
            models.append(pm)
            prev = pm.planes
        fr, fails, rd = M3.decode(units, 16 * mbw, 16 * mbh)
        msgs = []
        if len(fr) != frames + 1:
            msgs.append('%d of %d pictures' % (len(fr), frames + 1))
        for j, f in enumerate(fr[:frames + 1]):
            d = [np.argwhere(f[i].astype(int) != want[j][i]) for i in range(3)]
            if any(len(x) for x in d):
                msgs.append('picture %d: %s' % (j, ', '.join('plane %d %d samples' % (i, len(x)) for i, x in enumerate(d) if len(x))))
                if models[j] is not None:
                    mbsz = (16, 8, 8)
                    bad_mbs = sorted({(int(x) // mbsz[i], int(y) // mbsz[i]) for i in range(3) for y, x in d[i]})
                    msgs.append('macroblocks %s' % ', '.join('(%d,%d) %s' % (a, b, models[j].kinds.get((a, b)))
                                                              for a, b in bad_mbs[:4]))
                break
        if msgs:
            bad += 1
            if bad <= verbose:
                print('  sequence %d: %s' % (t, '; '.join(msgs)))
    model.slice_rows = 0
    print('%d of %d sequences exact' % (n - bad, n))
    return bad
