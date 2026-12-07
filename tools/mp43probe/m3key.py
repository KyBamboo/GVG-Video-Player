# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random MPEG-4 v3 key frames: tools/wmv8probe's WMV 7 key-frame model (w7frame.Model) with what MPEG-4 v3 does
differently swapped in as it is found, put to Windows' decoder (check)."""
import random, sys
import numpy as np
import m3lib as M3
import w7frame as F7, w7lab as K, w7model as M


def dc_scale_mpeg4(q, chroma):
    """MPEG-4 Part 2's DC scaler (the hypothesis): luma 8, 2q, q + 8, 2q - 16; chroma 8, (q + 13) / 2, q - 6."""
    if chroma:
        return 8 if q < 5 else (q + 13) // 2 if q < 25 else q - 6
    return 8 if q < 5 else 2 * q if q < 9 else q + 8 if q < 25 else 2 * q - 16


# The zigzag scan (scan_probe.py): intra blocks without AC prediction, (v, u) by scan place
ZIGZAG = [(0, 0), (0, 1), (1, 0), (2, 0), (1, 1), (0, 2), (0, 3), (1, 2), (2, 1), (3, 0), (4, 0), (3, 1), (2, 2), (1, 3),
          (0, 4), (0, 5), (1, 4), (2, 3), (3, 2), (4, 1), (5, 0), (6, 0), (5, 1), (4, 2), (3, 3), (2, 4), (1, 5), (0, 6),
          (0, 7), (1, 6), (2, 5), (3, 4), (4, 3), (5, 2), (6, 1), (7, 0), (7, 1), (6, 2), (5, 3), (4, 4), (3, 5), (2, 6),
          (1, 7), (2, 7), (3, 6), (4, 5), (5, 4), (6, 3), (7, 2), (7, 3), (6, 4), (5, 5), (4, 6), (3, 7), (4, 7), (5, 6),
          (6, 5), (7, 4), (7, 5), (6, 6), (5, 7), (6, 7), (7, 6), (7, 7)]


# H.263's Figure I.2 (the same two scans as MPEG-4 Part 2's): each raster place's scan place, 1-64
_AH = [1, 2, 3, 4, 11, 12, 13, 14, 5, 6, 9, 10, 18, 17, 16, 15, 7, 8, 20, 19, 27, 28, 29, 30, 21, 22, 25, 26, 31, 32, 33,
       34, 23, 24, 35, 36, 43, 44, 45, 46, 37, 38, 41, 42, 47, 48, 49, 50, 39, 40, 51, 52, 57, 58, 59, 60, 53, 54, 55, 56,
       61, 62, 63, 64]
_AV = [1, 5, 7, 21, 23, 37, 39, 53, 2, 6, 8, 22, 24, 38, 40, 54, 3, 9, 20, 25, 35, 41, 51, 55, 4, 10, 19, 26, 36, 42, 52,
       56, 11, 18, 27, 31, 43, 47, 57, 61, 12, 17, 28, 32, 44, 48, 58, 62, 13, 16, 29, 33, 45, 49, 59, 63, 14, 15, 30, 34,
       46, 50, 60, 64]


class Esc3Fixed:
    """The escape's third form as MPEG-4 v3 might have it (the hypothesis): last (1), run (6), level (8, two's
    complement), no lengths stated first."""
    rl, ll, stated = 6, 7, True

    def bits(self, last, run, level):
        return str(last) + M.ub(run, 6) + M.ub(level & 255, 8)


class Model3(F7.Model):
    dc_scale = staticmethod(dc_scale_mpeg4)
    scan_plain = ZIGZAG
    # with AC prediction (scan_probe.py could not set it; random frames settled it): MPEG-4's alternate scans,
    # horizontal when predicting from the top, vertical from the left
    scan_top = [(v, u) for v, u in sorted(((r // 8, r % 8) for r in range(64)), key=lambda vu: _AH[vu[0] * 8 + vu[1]])]
    scan_left = [(v, u) for v, u in sorted(((r // 8, r % 8) for r in range(64)), key=lambda vu: _AV[vu[0] * 8 + vu[1]])]

    def __init__(self, *a, esc3_fixed=True, **kw):
        super().__init__(*a, **kw)
        if esc3_fixed:
            self.esc3 = Esc3Fixed()
        # the escape's second form adds the table's longest run for the code's last and level (WMV 7: that + 1);
        # w7model adds max_run + 1, so its max_run is taken down by one
        for t in [self.tables['luma'], self.tables['chroma']] + [x for ts in self.all_tables for x in ts.values()]:
            if not getattr(t, 'v3_runs', False):
                t.max_run = {k: v - 1 for k, v in t.max_run.items()}
                t.v3_runs = True

    def block(self, pl, bx, by, acpred):
        # w7frame.Model.block with a scale per plane kind (and its predictor outside the picture)
        q = self.q
        s = self.dc_scale(q, pl > 0)
        p0 = (1024 + s // 2) // s
        dcs = self.dc[pl]
        top_ok = not (self.slice_rows and by % ((2 if pl == 0 else 1) * self.slice_rows) == 0)
        a = dcs.get((bx - 1, by), p0)
        b = dcs.get((bx - 1, by - 1), p0) if top_ok or 'dc' not in self.resets else p0
        c = dcs.get((bx, by - 1), p0) if top_ok or 'dc' not in self.resets else p0
        from_top = abs(a - b) <= abs(b - c)  # (ties: from the top, where WMV 7 takes the left)
        d = self.rng.randrange(-8, 9)
        dcs[(bx, by)] = (c if from_top else a) + d
        scan = self.scan_plain if not acpred else (self.scan_top if from_top else self.scan_left)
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
        co = np.zeros((8, 8), np.int64)
        co[0, 0] = dcs[(bx, by)] * s
        for v in range(8):
            for u in range(8):
                if u or v:
                    co[v, u] = self.dequant_ac(int(lv[v, u]), q)
        self.planes[pl][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8] = np.clip(self.idct(co), 0, 255)
        return F7.dc_bits(kind, d, self.dct), ac_bits

    def dequant_ac(self, level, q):
        return M.dequant_ac(level, q)


def check(n, seed, mbw=2, mbh=2, model=Model3, slice_code=23, tables=False, verbose=3, **kw):
    rng = random.Random(seed)
    bad, out = 0, []
    for t in range(n):
        q = kw.get('q') or rng.randrange(1, 32)
        args = {k: v for k, v in kw.items() if k != 'q'}
        if tables:
            args.update(rl=rng.randrange(3), rl_chroma=rng.randrange(3), dc=rng.randrange(2))
        rows = mbh // (slice_code - 22)
        m = model(mbw, mbh, q, rng, slice_rows=rows if rows < mbh else 0, **args)
        bits = m.frame_bits()
        fr, fails, rd = M3.decode([K.L.to_bytes(M3.i_header(q=q, slice_code=slice_code, rl=m.rl, rl_chroma=m.rl_chroma,
                                                            dc=m.dct) + bits)], 16 * mbw, 16 * mbh)
        if not fr:
            bad += 1
            out.append('frame %d (q %d): no picture' % (t, q))
            continue
        d = [fr[0][i].astype(int) - m.planes[i] for i in range(3)]
        if any(x.any() for x in d):
            bad += 1
            out.append('frame %d (q %d): %s' % (t, q, ', '.join('plane %d: %d samples (%s)' % (
                i, int((x != 0).sum()), np.unique(x)[:6].tolist()) for i, x in enumerate(d) if x.any())))
    print('%d of %d frames exact' % (n - bad, n))
    for o in out[:verbose]:
        print('  ', o)
    return bad
