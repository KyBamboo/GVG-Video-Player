# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random Microsoft MPEG-4 v2 sequences (a key frame from m2key.Key2, then P frames) and the pictures a decoder
following the hypotheses should make of them, put to Windows' decoder (check).

Hypotheses (H.263 and MPEG-4 Part 2's P-frame macroblock layer, as far as Windows agrees):
- Header: type 01, quantiser (5), skip bits in use (1).
- Vectors: the prediction plus the difference (-32..32 half samples), less 64 from 64 up and plus 64 from -64 down
  (so -63..63).
- Macroblock: a skip bit (1 skipped) when in use; type and chroma pattern (MBTYPE_P), cbpy (inter: 15 minus the
  pattern, but not with both chroma blocks coded); an
  inter macroblock's vector difference (H.263's Table 14, x then y); an intra one's ac_pred_flag and blocks as in key frames, DC and AC predicted from this
  frame's intra blocks only.
- Vector prediction: the median of the left, above and above-right macroblocks' vectors (skipped and intra ones 0;
  outside the picture 0, but on the top row the left one alone).
- Half-sample motion compensation, rounding 0, the reference's edges extended; chroma vector (m >> 1) | (m & 1).
- Inter blocks: MPEG-4's inter codes (luma and chroma) from the first place, zigzag, H.263 dequantisation; escapes
  as in key frames (the second form adding the longest run, not + 1 as MPEG-4 v3 inter blocks do)."""
import json, os, random, sys
import numpy as np
import m2lib as M2, m2key as K

sys.path.insert(0, os.path.join(os.path.dirname(M2.HERE), 'mp4vprobe'))
import mc as MC  # noqa: E402

D = os.path.join(os.path.dirname(M2.HERE), 'mp4vprobe', 'data')
MVD = {v: c for c, v in json.load(open(os.path.join(D, 'mvd.json'))).items()}
# P frames' macroblock type and chroma pattern (bit 1 Cb, bit 0 Cr), a code of their own (m2_pwalk): (0 inter,
# 3 intra; pattern) -> code. A complete code: no quantiser changes, no four-vector macroblocks.
MBTYPE_P = {(0, 0): '1', (0, 1): '00', (0, 2): '011', (0, 3): '01001',
            (3, 0): '0101', (3, 1): '0100001', (3, 2): '0100000', (3, 3): '010001'}


def median(a, b, c):
    return max(min(a, b), min(max(a, b), c))


def wrap(v):
    """A vector component (prediction + difference): kept to [-63, 63] half samples by 64."""
    return v - 64 if v >= 64 else v + 64 if v <= -64 else v


H263_MCBPC_P = {tuple(m): c for c, m in json.load(open(os.path.join(D, 'mcbpc_p.json')))['codes'].items()}


def p_header(q, skip=1, version=2, v1_skip_flag=True):
    if version == 1:
        return K.V1_START + '01' + M2.ub(q, 5) + (M2.ub(skip, 1) if v1_skip_flag else '')
    return '01' + M2.ub(q, 5) + M2.ub(skip, 1)


class P2(K.Key2):
    def __init__(self, ref, mbw, mbh, q, rng, use_skip=1, odds=(0.3, 0.5, 0.2), vrange=12, inside=False,
                 inter_run_extra=0, inter_table='inter', mcbpc=None, v1_dc_reset='row', mv_slices=None, **kw):
        super().__init__(mbw, mbh, q, rng, **kw)
        self.ref = [np.asarray(x, int) for x in ref]
        self.planes = [x.copy() for x in self.ref]
        self.use_skip, self.odds, self.vrange, self.inside = use_skip, odds, vrange, inside
        self.inter_run_extra, self.inter_t = inter_run_extra, K.TABLES[inter_table]
        self.mcbpc = mcbpc or (H263_MCBPC_P if self.version == 1 else MBTYPE_P)
        self.v1_dc_reset = v1_dc_reset
        self.mv_slices = (self.version != 1) if mv_slices is None else mv_slices  # (version 1: slices change nothing)
        self.mv = {}     # (mx, my): the vector, for prediction (0 for skipped and intra)
        self.kinds = {}

    def predictor(self, mx, my):
        def get(x, y):
            if x < 0 or y < 0 or x >= self.mbw:
                return None
            return self.mv[(x, y)]
        a, b, c = get(mx - 1, my), get(mx, my - 1), get(mx + 1, my - 1)
        top_row = my == 0 or (self.slice_rows and my % self.slice_rows == 0 and self.mv_slices)
        if top_row:
            return a or (0, 0)
        a, b, c = a or (0, 0), b or (0, 0), c or (0, 0)
        return median(a[0], b[0], c[0]), median(a[1], b[1], c[1])

    def pick_difference(self, mx, my, pv):
        """A random difference (each component -32..32, at most vrange) and the vector it makes."""
        r = min(self.vrange, 32)
        for _ in range(1000):
            d = (self.rng.randrange(-r, r + 1), self.rng.randrange(-r, r + 1))
            v = (wrap(pv[0] + d[0]), wrap(pv[1] + d[1]))
            if not self.inside:
                return d, v
            x, y = 32 * mx + v[0], 32 * my + v[1]  # half samples
            if 0 <= x and 0 <= y and x + 32 <= 32 * self.mbw and y + 32 <= 32 * self.mbh:
                return d, v
        return (-pv[0], -pv[1]), (0, 0)

    def inter_mb(self, mx, my):
        pv = self.predictor(mx, my)
        (dx, dy), mv = self.pick_difference(mx, my, pv)
        self.mv[(mx, my)] = mv
        cmv = (MC.chroma_mv(mv[0]), MC.chroma_mv(mv[1]))
        blocks = []
        for k in range(6):
            if k < 4:
                pl, x0, y0, v = 0, 16 * mx + 8 * (k % 2), 16 * my + 8 * (k // 2), mv
            else:
                pl, x0, y0, v = k - 3, 8 * mx, 8 * my, cmv
            pred = MC.predict(self.ref[pl], x0, y0, 8, 8, v[0], v[1], getattr(self, "rnd", 0))
            coefs = self.events(0, self.inter_t) if self.rng.random() < self.coded_odds else []
            F = np.zeros(64, np.int64)
            for pos, x in coefs:
                F[K.ZIGZAG[pos]] = K.E.dequant_h263(x, self.q)
            res = K.IF.mpeg2_ref(F.reshape(8, 8)) if coefs else 0
            self.planes[pl][y0:y0 + 8, x0:x0 + 8] = np.clip(pred + res, 0, 255)
            blocks.append(self.ac_bits(coefs, 0, self.inter_t, self.inter_run_extra) if coefs else '')
        coded = [bool(b) for b in blocks]
        cbpc = coded[4] * 2 + coded[5]
        cbpy = coded[0] * 8 + coded[1] * 4 + coded[2] * 2 + coded[3]
        # cbpy is 15 minus the luma pattern, except with both chroma blocks coded (Windows' table has that entry
        # marked as an intra one's for this, it seems)
        inv = self.version == 1 or cbpc != 3
        return (self.mcbpc[(0, cbpc)] + K.E.CBPY[15 - cbpy if inv else cbpy] + MVD[dx] + MVD[dy] + ''.join(blocks))

    def intra_mb(self, mx, my):
        self.mv[(mx, my)] = (0, 0)
        if self.v1_dc_reset == 'mb' or (self.v1_dc_reset == 'after_inter' and self.kinds.get((mx - 1, my)) != 'intra'):
            self.prev_dc = [1024 // self.dc_scale] * 3
        acpred = 1 if self.rng.random() < self.acpred_odds else 0
        blocks = []
        for k in range(6):
            pl, bx, by = (0, 2 * mx + k % 2, 2 * my + k // 2) if k < 4 else (k - 3, mx, my)
            blocks.append(self.block(pl, bx, by, acpred))
        coded = [bool(b[1]) for b in blocks]
        cbpc = coded[4] * 2 + coded[5]
        cbpy = coded[0] * 8 + coded[1] * 4 + coded[2] * 2 + coded[3]
        if self.version == 1:  # (cbpy inverted here too: every macroblock of a version 1 P frame has it so)
            # any code but plain inter's is read as intra with its chroma pattern, no quantiser change (types 1-4, and
            # the stuffing code as pattern 0)
            codes = [c for (t, p), c in self.mcbpc.items() if t != 0 and p == cbpc] + (['000000001'] if cbpc == 0 else [])
            return self.rng.choice(codes) + K.E.CBPY[15 - cbpy] + ''.join(d + a for d, a in blocks)
        return self.mcbpc[(3, cbpc)] + str(acpred) + K.E.CBPY[cbpy] + ''.join(d + a for d, a in blocks)

    def frame_bits(self):
        out = []
        for my in range(self.mbh):
            self.prev_dc = [1024 // self.dc_scale] * 3
            for mx in range(self.mbw):
                r = self.rng.random()
                kind = 'skip' if r < self.odds[0] and self.use_skip else ('inter' if r < self.odds[0] + self.odds[1] or
                                                                          (r < self.odds[0] and not self.use_skip) else 'intra')
                self.kinds[(mx, my)] = kind
                if kind == 'skip':
                    self.mv[(mx, my)] = (0, 0)
                    out.append('1')
                    continue
                cod = '0' if self.use_skip else ''
                out.append(cod + (self.inter_mb(mx, my) if kind == 'inter' else self.intra_mb(mx, my)))
        return ''.join(out)


def check(n, seed, mbw=3, mbh=3, frames=2, verbose=3, slice_code=23, everything=False, version=2, v1_skip_flag=True, **kw):
    rng = random.Random(seed)
    bad = 0
    for t in range(n):
        if everything:
            frames = rng.randrange(1, 5)
            slice_code = rng.randrange(23, 23 + mbh)
        rows = mbh // (slice_code - 22)
        rows = rows if rows < mbh else 0
        q0 = rng.randrange(1, 32)
        im = K.Key2(mbw, mbh, q0, rng, acpred_odds=0.3, slice_rows=rows, esc_odds=0.1, version=version)
        units = [K.i_header(q0, slice_code, version) + im.frame_bits()]
        want, models, prev = [im.planes], [None], im.planes
        for j in range(frames):
            q = rng.randrange(1, 32)
            args = dict(kw)
            if everything:
                a, b = sorted((rng.random(), rng.random()))
                args.update(use_skip=rng.randrange(2), esc_odds=rng.choice([0, 0.1, 0.3]), odds=(a, b - a, 1 - b),
                            coded_odds=rng.random(), max_codes=rng.randrange(1, 8), vrange=rng.choice([2, 8, 31]),
                            acpred_odds=rng.random())
            pm = P2(prev, mbw, mbh, q, rng, slice_rows=rows, version=version, **args)
            if version == 1 and not v1_skip_flag:
                pm.use_skip = 1
            units.append(p_header(q, pm.use_skip, version, v1_skip_flag) + pm.frame_bits())
            want.append(pm.planes)
            models.append(pm)
            prev = pm.planes
        fr, fails, rd = M2.decode(units, 16 * mbw, 16 * mbh, 'MPG4' if version == 1 else 'MP42')
        msgs = []
        if len(fr) != frames + 1:
            msgs.append('%d of %d pictures' % (len(fr), frames + 1))
        for j, f in enumerate(fr[:frames + 1]):
            d = [np.argwhere(f[i].astype(int) != want[j][i]) for i in range(3)]
            if any(len(x) for x in d):
                msgs.append('picture %d: %s' % (j, ', '.join('plane %d %d samples' % (i, len(x)) for i, x in enumerate(d) if len(x))))
                if models[j] is not None:
                    mbsz = (16, 8, 8)
                    bad_mbs = sorted({(int(x) // mbsz[i], int(y) // mbsz[i]) for i in range(3) for y, x in d[i]}, key=lambda m: (m[1], m[0]))
                    msgs.append('macroblocks %s' % ', '.join('(%d,%d) %s' % (a, b, models[j].kinds.get((a, b))) for a, b in bad_mbs[:4]))
                break
        if msgs:
            bad += 1
            if bad <= verbose:
                print('  sequence %d: %s' % (t, '; '.join(msgs)))
    print('%d of %d sequences exact' % (n - bad, n))
    return bad


if __name__ == '__main__':
    check(int(sys.argv[1]) if len(sys.argv) > 1 else 20, int(sys.argv[2]) if len(sys.argv) > 2 else 1)
