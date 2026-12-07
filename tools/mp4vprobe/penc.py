# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""A model encoder for P frames: random macroblocks (skipped, inter, inter + dquant, four vectors, intra, intra +
dquant) written with the measured tables, and the picture a decoder following the hypotheses gives.

Hypotheses (checked by pcheck.py):
- Vector prediction: per component the median of three candidates; for block 0 (and 1-vector macroblocks) the
  left macroblock's block 1, the above one's block 2, the above-right one's block 2; block 1: own block 0, above's
  block 3, above-right's block 2; block 2: left's block 3, own blocks 0 and 1; block 3: own blocks 2, 0, 1.
  Skipped and intra macroblocks give 0. A candidate outside the picture: one outside counts 0, two outside take
  the third, three outside give 0.
- A vector is prediction + difference wrapped into [-32 s, 32 s - 1] half-pels, s = 2^(f_code - 1); a difference
  code v (|v| > 0) at f_code > 1 is followed by f_code - 1 bits r: sign(v) ((|v| - 1) s + r + 1).
- Chroma: 1 vector as mc.chroma_mv; 4 vectors: the sum s of the four, 2 (|s| >> 4) + R[|s| & 15], R the H.263
  table 0,0,0,1,1,1,1,1,1,1,1,1,1,1,2,2, with s's sign.
- Intra macroblocks in a P frame predict DC and AC only from intra neighbours (the others count as outside).
- Inter residual: inter table from position 0, H.263 dequantisation, added to the prediction, clipped."""
import json, os
import numpy as np
import enc, gmc, ifr, mc, vlc
from mp4vlib import Bits, vop_header, video_packet, Parts, MOTION_MARKER

HERE = os.path.dirname(os.path.abspath(__file__))
MVD = {v: c for c, v in json.load(open(os.path.join(HERE, 'data', 'mvd.json'))).items()}
MCBPC_P = {tuple(m): c for c, m in json.load(open(os.path.join(HERE, 'data', 'mcbpc_p.json')))['codes'].items()}
INTER = vlc.Table('tcoef_inter.json')
R16 = [0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2]


def median(a, b, c):
    return max(min(a, b), min(max(a, b), c))


def chroma4(s):
    v = 2 * (abs(s) >> 4) + R16[abs(s) & 15]
    return v if s >= 0 else -v


def wrap(v, fcode):
    s = 1 << (fcode - 1)
    lo, hi = -32 * s, 32 * s - 1
    while v < lo:
        v += 64 * s
    while v > hi:
        v -= 64 * s
    return v


def put_mvd(b, d, fcode):
    """Writes a difference d (half-pels) at f_code: the code and residual bits."""
    s = 1 << (fcode - 1)
    if d == 0:
        b.code(MVD[0])
        return
    a = abs(d) - 1
    v, r = a // s + 1, a % s
    b.code(MVD[v if d > 0 else -v])
    if fcode > 1:
        b.put(r, fcode - 1)


FIELD_PRED = {  # the field vectors' predictor's vertical from the frame predictor's
    'div': lambda y: int(y / 2), 'shr': lambda y: y >> 1, 'shr_or': lambda y: (y >> 1) | (y & 1), 'same': lambda y: y}
FIELD_STORE = {  # one component of the frame vector kept for a field-predicted macroblock, from the sum of the two
    'shr': lambda s: s >> 1, 'round': lambda s: (s + 1) >> 1, 'or': lambda s: (s >> 1) | (s & 1), 'div': lambda s: int(s / 2),
    'sum': lambda s: s}


QPEL_FIELD_CHROMA = {  # a quarter-sample field vector's chroma vector: hypotheses
    'div': lambda x, y: (mc.chroma_mv(int(x / 2)), mc.chroma_mv(int(y / 2))),
    'shr': lambda x, y: (mc.chroma_mv(x >> 1), mc.chroma_mv(y >> 1)),
    'div_x_shr_y': lambda x, y: (mc.chroma_mv(int(x / 2)), mc.chroma_mv(y >> 1)),
    'shr_x_div_y': lambda x, y: (mc.chroma_mv(x >> 1), mc.chroma_mv(int(y / 2))),
    'or_y': lambda x, y: (mc.chroma_mv(int(x / 2)), mc.chroma_mv((y >> 1) | (y & 1))),
    'or_both': lambda x, y: (mc.chroma_mv((x >> 1) | (x & 1)), mc.chroma_mv((y >> 1) | (y & 1))),
}


def field_rows(y0, k, n=8):
    """Field DCT: the rows of luma block k (0/1 the top field's, 2/3 the bottom's) of the macroblock at row y0."""
    return y0 + k // 2 + 2 * np.arange(n)


def qpel_chroma(mvs, nv):
    """Chroma vector (half-pel chroma units) from quarter-pel luma vectors: a first hypothesis, halving them to
    half-pel luma units (toward zero) and going on as without quarter-pel. Measured in qpel_chroma.py."""
    h = [(int(x / 2), int(y / 2)) for x, y in mvs]
    if nv == 1:
        return mc.chroma_mv(h[0][0]), mc.chroma_mv(h[0][1])
    return chroma4(sum(x for x, _ in h)), chroma4(sum(y for _, y in h))


class PFrame:
    """mbs[my][mx] = dict(kind='skip'|'inter'|'inter4'|'intra', dq=0, mvs=[(x,y)]*4 (the final vectors),
    coefs=[6 lists of (position, level)] for inter, levels=[6 arrays] for intra, ac_pred)."""

    def __init__(self, vol, mbs, qp0, fcode=1, rounding=0, time=1):
        self.v, self.mbs, self.qp0, self.fcode, self.rounding, self.time = vol, mbs, qp0, fcode, rounding, time

    def candidates(self, my, mx, blk):
        """The three candidate vectors for a block, applying the outside rule."""
        mw, mh = len(self.mbs[0]), len(self.mbs)
        where = {0: [(0, -1, 1), (-1, 0, 2), (-1, 1, 2)], 1: [(0, 0, 0), (-1, 0, 3), (-1, 1, 2)],
                 2: [(0, -1, 3), (0, 0, 0), (0, 0, 1)], 3: [(0, 0, 2), (0, 0, 0), (0, 0, 1)]}[blk]
        vals, outside = [], []
        for dy, dx, b in where:
            y, x = my + dy, mx + dx
            if y < 0 or x < 0 or x >= mw or self.mbs[y][x].get('pkt', 0) != self.mbs[my][mx].get('pkt', 0):
                vals.append((0, 0))  # outside the picture, or in another video packet
                outside.append(True)
                continue
            m = self.mbs[y][x]
            zero = m['kind'] == 'intra' or (m['kind'] == 'skip' and not m.get('gmc_vector'))  # an S VOP's skips: the warp's
            vals.append((0, 0) if zero else tuple(m['mvs'][b]))
            outside.append(False)
        n = sum(outside)
        if n == 2:
            inside = [v for v, o in zip(vals, outside) if not o][0]
            return [inside] * 3
        if n == 3:
            return [(0, 0)] * 3
        return vals

    def predictor(self, my, mx, blk):
        c = self.candidates(my, mx, blk)
        return median(c[0][0], c[1][0], c[2][0]), median(c[0][1], c[1][1], c[2][1])

    def encode(self, ref):
        """ref: the reference planes (ints). Returns the P unit; self.picture the expected planes."""
        v, mbs = self.v, self.mbs
        T_intra = vlc.table(True, v.data_partitioned and v.reversible)
        T_inter = vlc.table(False, v.data_partitioned and v.reversible)
        b = Bits()
        # data partitioning: not_coded, mcbpc and the vectors in the first part; ac_pred_flag, cbpy, dquant and the
        # intra DC differences in the second; the coefficients in the third
        parts = Parts(MOTION_MARKER) if v.data_partitioned else None
        w = self.w = (lambda k: parts.p[k]) if parts else (lambda k: b)
        alt = getattr(self, 'alt_scan', 0)
        sprite = getattr(self, 'sprite', None)  # an S VOP: its warping points
        vop_header(v, 'S' if sprite is not None else 'P', self.time, self.qp0, fcode_f=self.fcode, rounding=self.rounding,
                   dc_thr=getattr(self, 'dc_thr', 0), b=b, alt_scan=alt, top_first=getattr(self, 'top_first', 0),
                   trajectory=gmc.trajectory(sprite) if sprite is not None else '')
        warped = gmc.predict(ref, v, sprite, self.rounding) if sprite is not None else None
        gunits = 4 if getattr(self, 'qpel', False) else 2
        out = [np.zeros_like(ref[0]), np.zeros_like(ref[1]), np.zeros_like(ref[2])]
        qp = self.qp0
        intra_grid = [{}, {}, {}]
        packets, self.pkt = getattr(self, 'packets', {}), 0
        mw, mh = len(mbs[0]), len(mbs)
        for my in range(len(mbs)):
            for mx in range(len(mbs[0])):
                m = mbs[my][mx]
                y0, x0 = 16 * my, 16 * mx
                if my * mw + mx in packets:  # a video packet, carrying on with the same quant
                    if parts:
                        parts.flush(b)
                    video_packet(b, v, 'P', my * mw + mx, mw * mh, qp, self.fcode, hec=packets[my * mw + mx], time=self.time,
                                 dc_thr=getattr(self, 'dc_thr', 0))
                    self.pkt += 1
                m['pkt'] = self.pkt
                if m['kind'] == 'skip':
                    w(0).put(1, 1)
                    src = warped if warped is not None else ref  # in an S VOP the warped reference
                    m['gmc_vector'] = warped is not None and getattr(self, 'gmc_skip_vector', True)
                    m['mvs'] = [gmc.mb_vector(v, sprite, mx, my, gunits, getattr(self, 'gmc_mv_rule', None), self.fcode)] * 4 \
                        if m['gmc_vector'] else [(0, 0)] * 4
                    out[0][y0:y0 + 16, x0:x0 + 16] = src[0][y0:y0 + 16, x0:x0 + 16]
                    for i in (1, 2):
                        out[i][y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8] = src[i][y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8]
                    continue
                w(0).put(0, 1)
                dq = m.get('dq', 0)
                qp = qp + dq
                if m['kind'] == 'intra':
                    self.intra_mb(b, m, my, mx, qp, dq, intra_grid, out, T_intra)
                    continue
                coded = [bool(c) for c in m['coefs']]
                cbpc = coded[4] * 2 + coded[5]
                cbpy = coded[0] * 8 + coded[1] * 4 + coded[2] * 2 + coded[3]
                mtype = 2 if m['kind'] == 'inter4' else (1 if dq else 0)
                assert not (mtype == 2 and dq)
                w(0).code(MCBPC_P[(mtype, cbpc)])
                if warped is not None and mtype != 2:
                    w(0).put(1 if m['kind'] == 'gmc' else 0, 1)  # mcsel
                w(1).code(enc.CBPY[15 - cbpy])
                if dq:
                    w(1).code(enc.DQUANT[dq])
                fp = m.get('fpred') if v.interlaced and mtype != 2 else None
                if v.interlaced:
                    if any(coded):
                        w(1).put(1 if m.get('field') else 0, 1)  # dct_type
                    if mtype != 2:
                        w(1).put(1 if fp else 0, 1)  # field_prediction
                    if fp:
                        w(1).put(fp['sel'][0], 1)
                        w(1).put(fp['sel'][1], 1)
                nv = 4 if mtype == 2 else 1
                if m['kind'] == 'gmc':  # the warped reference, no vectors; for the neighbours its average vector
                    m['mvs'] = [gmc.mb_vector(v, sprite, mx, my, gunits, getattr(self, 'gmc_mv_rule', None), self.fcode)] * 4
                    out[0][y0:y0 + 16, x0:x0 + 16] = warped[0][y0:y0 + 16, x0:x0 + 16]
                    for i in (1, 2):
                        out[i][y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8] = warped[i][y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8]
                    nv = 0
                    fp = None
                    gmc_mb = True
                else:
                    gmc_mb = False
                if fp:  # two field vectors from the frame predictor, its vertical halved somehow
                    px, py = self.predictor(my, mx, 0)
                    pyf = FIELD_PRED[getattr(self, 'fpred_rule', 'div')](py)
                    for fx, fy in fp['mvs']:
                        put_mvd(w(0), wrap(fx - px, self.fcode), self.fcode)
                        put_mvd(w(0), wrap(fy - pyf, self.fcode), self.fcode)
                    (tx, ty), (bx_, by_) = fp['mvs']
                    xs, ys = (getattr(self, 'fstore_rule', 'or'), getattr(self, 'fstore_y', 'sum'))
                    m['mvs'] = [(FIELD_STORE[xs](tx + bx_), FIELD_STORE[ys](ty + by_))] * 4
                    nv = 0
                for k in range(nv):
                    px, py = self.predictor(my, mx, k)
                    mvx, mvy = m['mvs'][k]
                    for comp, pred in ((mvx, px), (mvy, py)):
                        d = wrap(comp - pred, self.fcode)
                        put_mvd(w(0), d, self.fcode)
                if nv == 1:
                    m['mvs'] = [m['mvs'][0]] * 4
                # prediction
                if gmc_mb:
                    pass
                elif fp:
                    for f, ((fx, fy), sel) in enumerate(zip(fp['mvs'], fp['sel'])):
                        if getattr(self, 'qpel', False):  # quarter samples of the field; chroma from them halved
                            import qpel
                            out[0][y0 + f:y0 + 16:2, x0:x0 + 16] = qpel.predict_field(ref[0], x0, y0 // 2, 16, 8, fx, fy, sel, self.rounding)
                            cx, cy = QPEL_FIELD_CHROMA[getattr(self, 'qfchroma', 'div_x_shr_y')](fx, fy)
                        else:
                            out[0][y0 + f:y0 + 16:2, x0:x0 + 16] = mc.predict_field(ref[0], x0, y0 // 2, 16, 8, fx, fy, sel, self.rounding)
                            cx, cy = getattr(self, 'fchroma_rule', lambda a, b_: (mc.chroma_mv(a), mc.chroma_mv(b_)))(fx, fy)
                        for i in (1, 2):
                            out[i][y0 // 2 + f:y0 // 2 + 8:2, x0 // 2:x0 // 2 + 8] = mc.predict_field(
                                ref[i], x0 // 2, y0 // 4, 8, 4, cx, cy, sel, self.rounding)
                elif getattr(self, 'qpel', False):
                    import qpel
                    diag = getattr(self, 'diag', 'sep')
                    if nv == 1:  # one 16x16 block: the filter mirrors at its edges
                        out[0][y0:y0 + 16, x0:x0 + 16] = qpel.predict(ref[0], x0, y0, 16, *m['mvs'][0], self.rounding, diag)
                    else:
                        for k in range(4):
                            bx, by = x0 + 8 * (k % 2), y0 + 8 * (k // 2)
                            out[0][by:by + 8, bx:bx + 8] = qpel.predict(ref[0], bx, by, 8, *m['mvs'][k], self.rounding, diag)
                    cx, cy = getattr(self, 'chroma_rule', qpel_chroma)(m['mvs'], nv)
                else:
                    for k in range(4):
                        mvx, mvy = m['mvs'][k]
                        bx, by = x0 + 8 * (k % 2), y0 + 8 * (k // 2)
                        out[0][by:by + 8, bx:bx + 8] = mc.predict(ref[0], bx, by, 8, 8, mvx, mvy, self.rounding)
                    if nv == 1:
                        cx, cy = mc.chroma_mv(m['mvs'][0][0]), mc.chroma_mv(m['mvs'][0][1])
                    else:
                        cx, cy = chroma4(sum(x for x, _ in m['mvs'])), chroma4(sum(y for _, y in m['mvs']))
                if not fp and not gmc_mb:
                    for i in (1, 2):
                        out[i][y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8] = mc.predict(ref[i], x0 // 2, y0 // 2, 8, 8, cx, cy, self.rounding)
                # residual
                for k in range(6):
                    c = m['coefs'][k]
                    if not c:
                        continue
                    w(2).code(T_inter.block(c, start=0))
                    Lr = np.zeros(64, int)
                    for pos, lev in c:
                        Lr[(enc.SCANS['from_left'] if alt else ifr.ZIGZAG)[pos]] = lev  # alternate vertical scan
                    F = enc.dequant_block(Lr, qp, False, getattr(self, 'mpeg', None))
                    res = np.floor(ifr.idct_float(F.reshape(8, 8)) + 0.5 + 1e-9).astype(int)
                    if k < 4 and v.interlaced and m.get('field'):  # field DCT
                        rows, bx = field_rows(y0, k), x0 + 8 * (k % 2)
                        out[0][rows, bx:bx + 8] = np.clip(out[0][rows, bx:bx + 8] + res, 0, 255)
                    elif k < 4:
                        bx, by = x0 + 8 * (k % 2), y0 + 8 * (k // 2)
                        out[0][by:by + 8, bx:bx + 8] = np.clip(out[0][by:by + 8, bx:bx + 8] + res, 0, 255)
                    else:
                        p = out[k - 3]
                        p[y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8] = np.clip(p[y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8] + res, 0, 255)
        if parts:
            parts.flush(b)
        b.stuff()
        self.picture = out
        return b.bytes()

    def intra_mb(self, b, m, my, mx, qp, dq, grids, out, T):
        """An intra macroblock: as enc.IFrame, neighbours only if intra in this frame."""
        coded, bits_blocks = [], []
        for k in range(6):
            p, by, bx = (0, 2 * my + k // 2, 2 * mx + k % 2) if k < 4 else (k - 3, my, mx)
            chroma = k >= 4
            L = np.array(m['levels'][k], dtype=int)
            g = grids[p]
            pk = getattr(self, 'pkt', 0)
            A, B, C = (x if x and x.get('pkt', 0) == pk else None for x in (g.get((by, bx - 1)), g.get((by - 1, bx - 1)), g.get((by - 1, bx))))
            fa, fb, fc = (A['F0'] if A else 1024), (B['F0'] if B else 1024), (C['F0'] if C else 1024)
            from_above = abs(fa - fb) < abs(fb - fc)
            sc = enc.dc_scaler(qp, chroma)
            diff = int(L[0]) - enc.div_round(fc if from_above else fa, sc)
            pred = np.zeros(64, int)
            if m['ac_pred']:
                nb = C if from_above else A
                if nb:
                    for i in range(1, 8):
                        idx = i if from_above else 8 * i
                        pred[idx] = enc.div_round(int(nb['L'][idx]) * nb['qp'], qp)
            resid = L - pred
            with_ac = qp - dq >= enc.DC_THR[getattr(self, 'dc_thr', 0)]  # the quant before this macroblock's dquant
            resid[0] = diff if with_ac else 0
            scan = (enc.SCANS['from_above'] if from_above else enc.SCANS['from_left']) if m['ac_pred'] else enc.ZIGZAG
            if getattr(self, 'alt_scan', 0):
                scan = enc.SCANS['from_left']
            first = 0 if with_ac else 1
            coefs = [(i, int(resid[scan[i]])) for i in range(first, 64) if resid[scan[i]]]
            coded.append(bool(coefs))
            bits_blocks.append((None if with_ac else diff, chroma, T.block(coefs, start=first) if coefs else ''))
            g[(by, bx)] = dict(L=L, qp=qp, F0=int(L[0]) * sc, pkt=getattr(self, 'pkt', 0))
            F = enc.dequant_block(L, qp, True, getattr(self, 'mpeg', None), int(L[0]) * sc)
            img = np.clip(np.floor(ifr.idct_float(F.reshape(8, 8)) + 0.5 + 1e-9), 0, 255).astype(int)
            if k < 4 and self.v.interlaced and m.get('field'):
                out[p][field_rows(16 * my, k), 8 * bx:8 * bx + 8] = img
            else:
                out[p][8 * by:8 * by + 8, 8 * bx:8 * bx + 8] = img
        cbpc = coded[4] * 2 + coded[5]
        cbpy = coded[0] * 8 + coded[1] * 4 + coded[2] * 2 + coded[3]
        w = getattr(self, 'w', lambda k: b)
        w(0).code(MCBPC_P[(4 if dq else 3, cbpc)])
        w(1).put(1 if m['ac_pred'] else 0, 1)
        w(1).code(enc.CBPY[cbpy])
        if dq:
            w(1).code(enc.DQUANT[dq])
        if self.v.interlaced:
            w(1).put(1 if m.get('field') else 0, 1)  # dct_type
        for diff, chroma, ac in bits_blocks:
            if diff is not None:
                enc.put_dc(w(1), diff, chroma)
            w(2).code(ac)
        m['mvs'] = [(0, 0)] * 4
