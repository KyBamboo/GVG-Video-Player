# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""A model encoder for B frames (between a past reference and a future P frame), and the picture a decoder
following the hypotheses gives. Checked by bcheck.py.

Hypotheses:
- Header: no rounding bit; f_code forward and backward (3 bits each) after the quant.
- A macroblock whose co-located one in the future reference was skipped is skipped too, with no bits: the past
  reference at the same place (vector 0).
- Otherwise modb: '1' (direct, zero delta, nothing else coded), '01' (mb_type, no cbpb), '00' (mb_type and 6-bit cbpb); mb_type:
  '1' direct, '01' interpolated, '001' backward, '0001' forward; dbquant (a type other than direct with cbpb
  != 0): '0' 0, '10' -2, '11' +2; then forward vector (forward, interpolated: f_code forward), backward vector
  (backward, interpolated: f_code backward), direct: one delta vector (f_code 1).
- Vector prediction: per direction the last vector of that direction in this macroblock row (0 at a row's start).
- Direct: per block the co-located block's vector V (0 if that macroblock is intra or skipped): forward
  TRB V / TRD + delta, backward delta == 0 ? (TRB - TRD) V / TRD : forward - V (division toward 0), TRB, TRD in
  time increments; chroma from the sum of the four as a 4-vector macroblock.
- Interpolated: (forward + backward + 1) >> 1. No rounding control in B frames."""
import numpy as np
import enc, ifr, mc, penc, vlc
from mp4vlib import Bits, vop_header, video_packet

INTER = penc.INTER


B_STORE = {  # the row's predictor after a direction's two field vectors (t, b): hypotheses
    'kept': lambda t, b: (penc.FIELD_STORE['or'](t[0] + b[0]), t[1] + b[1]),  # as a P macroblock keeps
    'top2': lambda t, b: (t[0], 2 * t[1]), 'bottom2': lambda t, b: (b[0], 2 * b[1]),
    'top': lambda t, b: t, 'bottom': lambda t, b: b}


def field_times(rule, f, sel, trb, trd, tff):
    """Field direct mode: (TRB, TRD) for field f of the macroblock whose co-located field vector points at field sel
    of the past anchor (hypotheses; tff: top_field_first)."""
    order = lambda p: p if tff else 1 - p  # a field's place in its frame's time
    if rule == 'none':
        return 2 * trb, 2 * trd
    if rule == 'parity':
        d = order(f) - order(sel)
    elif rule == 'parity_rev':
        d = order(sel) - order(f)
    elif rule == 'raw':
        d = f - sel
    elif rule == 'raw_rev':
        d = sel - f
    else:
        raise ValueError(rule)
    return 2 * trb + d, 2 * trd + d


FDIV = {  # field direct mode's division: hypotheses
    'trunc': lambda a, b: tdiv(a, b), 'floor': lambda a, b: a // b,
    'round_away': lambda a, b: (1 if a * b >= 0 else -1) * ((2 * abs(a) + abs(b)) // (2 * abs(b))),
    'round_up': lambda a, b: (2 * a + b) // (2 * b)}


def tdiv(a, b):
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b > 0) else -q


class BFrame:
    """mbs[my][mx] = dict(kind='direct'|'interp'|'back'|'fwd', fmv=(x,y), bmv=(x,y), delta=(x,y),
    coefs=[6 lists], dq=0|-2|2, modb_full=bool (write mb_type even for direct))."""

    def __init__(self, vol, mbs, qp0, pf, trb, trd, time, fcode_f=1, fcode_b=1):
        self.v, self.mbs, self.qp0, self.pf = vol, mbs, qp0, pf
        self.trb, self.trd, self.time, self.fcode_f, self.fcode_b = trb, trd, time, fcode_f, fcode_b

    def colocated(self, my, mx):
        m = self.pf.mbs[my][mx]
        if m['kind'] == 'skip' and m.get('gmc_vector') and getattr(self, 's_skip_rule', 'vector') != 'skip':
            # an S VOP's skipped macroblock: not a skip for the B frame ('vector': direct from its warp vector, 'zero')
            return (list(m['mvs']) if getattr(self, 's_skip_rule', 'vector') == 'vector' else [(0, 0)] * 4), 'inter'
        if m['kind'] in ('skip', 'intra'):
            return [(0, 0)] * 4, m['kind']
        return list(m['mvs']), m['kind']

    def colocated_fields(self, my, mx):
        """The co-located macroblock's field prediction (selects and field vectors), or None."""
        m = self.pf.mbs[my][mx]
        return m.get('fpred') if self.v.interlaced and m['kind'] == 'inter' else None

    def encode(self, past, future):
        v, mbs = self.v, self.mbs
        b = Bits()
        alt = getattr(self, 'alt_scan', 0)
        vop_header(v, 'B', self.time, self.qp0, fcode_f=self.fcode_f, fcode_b=self.fcode_b, b=b, alt_scan=alt,
                   top_first=getattr(self, 'top_first', 0))
        out = [np.zeros_like(past[0]), np.zeros_like(past[1]), np.zeros_like(past[2])]
        qp = self.qp0
        packets = getattr(self, 'packets', {})
        mw, mh = len(mbs[0]), len(mbs)
        for my in range(len(mbs)):
            pred_f = pred_b = (0, 0)
            last_fields = {'f': None, 'b': None}  # a direction's field vectors, if its last vectors in the row were
            for mx in range(len(mbs[0])):
                m = mbs[my][mx]
                y0, x0 = 16 * my, 16 * mx
                if my * mw + mx in packets:  # a video packet: the vector predictors start again
                    video_packet(b, v, 'B', my * mw + mx, mw * mh, qp, self.fcode_f, self.fcode_b, hec=packets[my * mw + mx],
                                 time=self.time)
                    if getattr(self, 'packet_reset', True):
                        pred_f = pred_b = (0, 0)
                        last_fields = {'f': None, 'b': None}
                col, colkind = self.colocated(my, mx)
                if colkind == 'skip':
                    m['kind'] = 'skipped'
                    for i, (bw, s) in enumerate(((16, 1), (8, 2), (8, 2))):
                        out[i][y0 // s:y0 // s + bw, x0 // s:x0 // s + bw] = past[i][y0 // s:y0 // s + bw, x0 // s:x0 // s + bw]
                    continue
                kind = m['kind']
                coefs = m.get('coefs') or [[]] * 6
                cbpb = sum((1 << (5 - k)) for k in range(6) if coefs[k])
                short = kind == 'direct' and not cbpb and not m.get('modb_full') and m.get('delta', (0, 0)) == (0, 0)
                if short:  # modb '1': direct, a zero delta, nothing else coded
                    b.code('1')
                else:
                    b.code('00' if cbpb else '01')
                    b.code({'direct': '1', 'interp': '01', 'back': '001', 'fwd': '0001'}[kind])
                    if cbpb:
                        b.put(cbpb, 6)
                        if kind != 'direct':
                            dq = m.get('dq', 0)
                            b.code({0: '0', -2: '10', 2: '11'}[dq])
                            qp += dq
                fp = m.get('fieldpred') if v.interlaced and kind != 'direct' else None
                if v.interlaced and not short:
                    if cbpb:
                        b.put(1 if m.get('field') else 0, 1)  # dct_type
                    if kind != 'direct':
                        b.put(1 if fp else 0, 1)  # field_prediction
                    if fp and kind in ('fwd', 'interp'):
                        b.put(fp['fsel'][0], 1)
                        b.put(fp['fsel'][1], 1)
                    if fp and kind in ('back', 'interp'):
                        b.put(fp['bsel'][0], 1)
                        b.put(fp['bsel'][1], 1)
                # vectors
                rule = penc.FIELD_PRED[getattr(self, 'fpred_rule', 'div')]
                store = B_STORE[getattr(self, 'bstore_rule', 'top2')]
                for d_, key, fkey, fcode in (('f', 'fmv', 'fmvs', self.fcode_f), ('b', 'bmv', 'bmvs', self.fcode_b)):
                    if kind not in (('fwd', 'interp') if d_ == 'f' else ('back', 'interp')):
                        continue
                    pr = pred_f if d_ == 'f' else pred_b
                    if fp:
                        second = getattr(self, 'bsecond', 'pair')
                        for i, (fx, fy) in enumerate(fp[fkey]):
                            if i == 1 and second == 'first':  # the bottom field's vector from the top one's
                                p_ = fp[fkey][0]
                            elif second == 'pair' and last_fields[d_]:  # after field vectors: each from its own
                                p_ = last_fields[d_][i]
                            else:
                                p_ = (pr[0], rule(pr[1]))
                            penc.put_mvd(b, penc.wrap(fx - p_[0], fcode), fcode)
                            penc.put_mvd(b, penc.wrap(fy - p_[1], fcode), fcode)
                        new = store(*fp[fkey])
                        last_fields[d_] = list(fp[fkey])
                    else:
                        last_fields[d_] = None
                        for comp, p_ in zip(m[key], pr):
                            penc.put_mvd(b, penc.wrap(comp - p_, fcode), fcode)
                        new = tuple(m[key])
                    if d_ == 'f':
                        pred_f = new
                    else:
                        pred_b = new
                if kind == 'direct' and not short:
                    for comp in m['delta']:
                        penc.put_mvd(b, comp, 1)
                # prediction
                cf = self.colocated_fields(my, mx) if kind == 'direct' else None
                if cf:  # field direct mode: per field, the co-located field vector scaled by field times
                    dx, dy = m['delta']
                    rule = getattr(self, 'fdirect_rule', 'parity')
                    tff = getattr(self, 'top_first', 0)
                    parts_f, parts_b = [], []
                    fvs, bvs, fsels = [], [], []
                    ymode = getattr(self, 'fdirect_y', 'frame')
                    for f in (0, 1):
                        (cx, cy), sel = cf['mvs'][f], cf['sel'][f]
                        trb_f, trd_f = field_times(rule, f, sel, self.trb, self.trd, tff)
                        fx = tdiv(trb_f * cx, trd_f) + dx
                        bx = tdiv((trb_f - trd_f) * cx, trd_f) if dx == 0 else fx - cx
                        vy = 2 * cy  # the vertical in frame units, the delta's too; back to the field's by >> 1
                        if ymode == 'frame':  # the delta added in frame units
                            fyf = tdiv(trb_f * vy, trd_f) + dy
                            byf = tdiv((trb_f - trd_f) * vy, trd_f) if dy == 0 else fyf - vy
                            fy, by = fyf >> 1, byf >> 1
                        else:  # 'field': each part back to the field's first
                            fy = (tdiv(trb_f * vy, trd_f) >> 1) + (dy >> 1)
                            by = (tdiv((trb_f - trd_f) * vy, trd_f) >> 1) if dy == 0 else fy - cy
                        fvs.append((fx, fy))
                        bvs.append((bx, by))
                        fsels.append(sel)
                    pf_ = self.predict_fields(past, x0, y0, fvs, fsels)
                    pb_ = self.predict_fields(future, x0, y0, bvs, (0, 1))
                    pred = [(a + c + 1) >> 1 for a, c in zip(pf_, pb_)]
                elif kind == 'direct':
                    dx, dy = m['delta']
                    fv, bv = [], []
                    for (cx, cy) in col:
                        fx = tdiv(self.trb * cx, self.trd) + dx
                        fy = tdiv(self.trb * cy, self.trd) + dy
                        bx = tdiv((self.trb - self.trd) * cx, self.trd) if dx == 0 else fx - cx
                        by = tdiv((self.trb - self.trd) * cy, self.trd) if dy == 0 else fy - cy
                        fv.append((fx, fy))
                        bv.append((bx, by))
                    pf_ = self.predict4(past, x0, y0, fv)
                    pb_ = self.predict4(future, x0, y0, bv)
                    pred = [(a + c + 1) >> 1 for a, c in zip(pf_, pb_)]
                elif fp:
                    parts_ = []
                    if kind in ('fwd', 'interp'):
                        parts_.append(self.predict_fields(past, x0, y0, fp['fmvs'], fp['fsel']))
                    if kind in ('back', 'interp'):
                        parts_.append(self.predict_fields(future, x0, y0, fp['bmvs'], fp['bsel']))
                    pred = parts_[0] if len(parts_) == 1 else [(a + c + 1) >> 1 for a, c in zip(*parts_)]
                elif kind == 'interp':
                    pf_ = self.predict4(past, x0, y0, [m['fmv']] * 4, one=True)
                    pb_ = self.predict4(future, x0, y0, [m['bmv']] * 4, one=True)
                    pred = [(a + c + 1) >> 1 for a, c in zip(pf_, pb_)]
                elif kind == 'fwd':
                    pred = self.predict4(past, x0, y0, [m['fmv']] * 4, one=True)
                else:
                    pred = self.predict4(future, x0, y0, [m['bmv']] * 4, one=True)
                out[0][y0:y0 + 16, x0:x0 + 16] = pred[0]
                out[1][y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8] = pred[1]
                out[2][y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8] = pred[2]
                for k in range(6):
                    c = coefs[k]
                    if not c:
                        continue
                    b.code(vlc.table(False, getattr(self, 'reversible', False)).block(c, start=0))
                    Lr = np.zeros(64, int)
                    for pos, lev in c:
                        Lr[(enc.SCANS['from_left'] if alt else ifr.ZIGZAG)[pos]] = lev
                    F = enc.dequant_block(Lr, qp, False, getattr(self, 'mpeg', None))
                    res = np.floor(ifr.idct_float(F.reshape(8, 8)) + 0.5 + 1e-9).astype(int)
                    windows_quirk = (getattr(self, 'qpel', False) and fp and kind in ('fwd', 'back')
                                     and getattr(self, 'windows_qpel_quirk', False))
                    if k < 4 and v.interlaced and m.get('field') and not windows_quirk:  # field DCT
                        rows, bx_ = penc.field_rows(y0, k), x0 + 8 * (k % 2)
                        out[0][rows, bx_:bx_ + 8] = np.clip(out[0][rows, bx_:bx_ + 8] + res, 0, 255)
                    elif k < 4:
                        bx_, by_ = x0 + 8 * (k % 2), y0 + 8 * (k // 2)
                        out[0][by_:by_ + 8, bx_:bx_ + 8] = np.clip(out[0][by_:by_ + 8, bx_:bx_ + 8] + res, 0, 255)
                    else:
                        p = out[k - 3]
                        p[y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8] = np.clip(p[y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8] + res, 0, 255)
        b.stuff()
        self.picture = out
        return b.bytes()

    def predict_fields(self, ref, x0, y0, mvs, sels):
        """Field prediction: each field of the macroblock from a reference field, by a field vector (no rounding)."""
        y = np.zeros((16, 16), int)
        u, w = np.zeros((8, 8), int), np.zeros((8, 8), int)
        for f, ((fx, fy), sel) in enumerate(zip(mvs, sels)):
            if getattr(self, 'qpel', False):  # quarter samples of the field; chroma from them halved
                import qpel
                y[f::2] = qpel.predict_field(ref[0], x0, y0 // 2, 16, 8, fx, fy, sel)
                cx, cy = penc.QPEL_FIELD_CHROMA['div_x_shr_y'](fx, fy)
            else:
                y[f::2] = mc.predict_field(ref[0], x0, y0 // 2, 16, 8, fx, fy, sel)
                cx, cy = mc.chroma_mv(fx), mc.chroma_mv(fy)
            u[f::2] = mc.predict_field(ref[1], x0 // 2, y0 // 4, 8, 4, cx, cy, sel)
            w[f::2] = mc.predict_field(ref[2], x0 // 2, y0 // 4, 8, 4, cx, cy, sel)
        return [y, u, w]

    def predict4(self, ref, x0, y0, mvs, one=False):
        """Luma from four block vectors; chroma as a 1-vector (one) or 4-vector macroblock. With quarter-pel
        (self.qpel) a 1-vector prediction is one 16x16 block; direct_16 also takes direct mode's four equal
        vectors as one."""
        if getattr(self, 'qpel', False):
            import qpel
            if one or (getattr(self, 'direct_16', False) and len(set(mvs)) == 1):
                y = qpel.predict(ref[0], x0, y0, 16, *mvs[0])
            else:
                y = np.zeros((16, 16), int)
                for k in range(4):
                    bx, by = x0 + 8 * (k % 2), y0 + 8 * (k // 2)
                    y[8 * (k // 2):8 * (k // 2) + 8, 8 * (k % 2):8 * (k % 2) + 8] = qpel.predict(ref[0], bx, by, 8, *mvs[k])
            cx, cy = penc.qpel_chroma(mvs, 1 if one else 4)
        else:
            y = np.zeros((16, 16), int)
            for k in range(4):
                bx, by = x0 + 8 * (k % 2), y0 + 8 * (k // 2)
                y[8 * (k // 2):8 * (k // 2) + 8, 8 * (k % 2):8 * (k % 2) + 8] = mc.predict(ref[0], bx, by, 8, 8, *mvs[k])
            if one:
                cx, cy = mc.chroma_mv(mvs[0][0]), mc.chroma_mv(mvs[0][1])
            else:
                cx, cy = penc.chroma4(sum(x for x, _ in mvs)), penc.chroma4(sum(v for _, v in mvs))
        u = mc.predict(ref[1], x0 // 2, y0 // 2, 8, 8, cx, cy)
        w = mc.predict(ref[2], x0 // 2, y0 // 2, 8, 8, cx, cy)
        return [y, u, w]
