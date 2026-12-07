# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Interlaced video, step by step against Windows' decoder.

  il_check.py intra [seed] [count]   random intra frames (intra_check) with field or frame DCT per macroblock, and
                                      alternate_vertical_scan_flag set or not (which blocks it applies to: --alt-mode)
  il_check.py rules [seed] [count]   field prediction's vector rules: macroblock 0 a frame vector, 1 field vectors
                                      predicted from it, 2 a frame vector predicted from 1's (over a reference whose
                                      fields differ: field DCT, DC only); every combination of the rules penc.py has
                                      written and decoded, which ones Windows gives the model's picture for
  il_check.py p [seed] [count]       random P frames (pcheck) made interlaced: field DCT, field prediction with any
                                      field selects, alternate scan, rounding; over the field reference
  il_check.py brules [seed] [count]  B field prediction's rules: macroblock 0 field vectors (forward, backward or
                                      both), 1 and 2 frame vectors forward and backward after it in the row
  il_check.py direct [seed] [count]  field direct mode: the next anchor's macroblocks field-predicted (random selects
                                      and vectors), every B macroblock direct (random deltas); which field-time rule
                                      (benc.field_times) Windows agrees with, both top_field_first values
  il_check.py b [seed] [count]       random B frames (bcheck) made interlaced, after a random interlaced P frame (no
                                      residual): field DCT, field prediction, direct over field and frame co-located
                                      macroblocks, alternate scan
  (--ours: ours as well, which must equal the model)

Measured (brules, direct): B field vectors are predicted as in P frames; after a direction's field vectors the row's
predictor is the top field's vector, its vertical doubled. Field direct mode (the co-located macroblock field-
predicted): per field f, the co-located field vector V (pointing at field s of the past anchor) scaled by field times,
TRB = 2 trb + o(f) - o(s), TRD = 2 trd + o(f) - o(s), o(p) a field's place in time (top_field_first); horizontally as
in frame direct mode; vertically in frame units (2 V, the delta as it is), then >> 1; forward from field s of the past
anchor, backward from field f of the next.

Measured (rules): the field vectors' predictor is the frame one with its vertical halved toward zero; the frame vector
kept for the neighbours is ((x0 + x1) >> 1) | ((x0 + x1) & 1), y0 + y1; each field's chroma vector as a one-vector
macroblock's; a field reads past the picture's edges what the reference padded as a frame has there (above the
top, frame row 0 for either field).

Hypotheses: dct_type after cbpy and dquant; with field DCT a macroblock's luma blocks 0/1 are its top field's rows,
2/3 its bottom field's; DC and AC prediction by block position as ever; alternate_vertical_scan_flag puts blocks in
the alternate vertical scan (enc.ALT_V, else the column-first order of AC prediction from the left)."""
import sys
import numpy as np
import itertools
import benc, enc, intra_check, pcheck, penc

QPEL = '--qpel' in sys.argv  # quarter samples (p, b)
from mp4vlib import Vol, vos_vo_vol, decode, ours


def random_interlaced_p(rng, v, residual):
    """pcheck.random_p, then field DCT, field prediction (any selects) and the VOP's interlaced flags at random."""
    pf = pcheck.random_p(rng, v, residual)
    for my, row in enumerate(pf.mbs):
        for mx, m in enumerate(row):
            m['field'] = bool(rng.random() < 0.5)
            if m['kind'] == 'inter' and rng.random() < 0.5:
                s = 1 << (pf.fcode - 1)
                right = 2 * (v.w + 16 - 16 * (mx + 1))  # Windows' right edge (pcheck)
                lim = min(12 * s, 32 * s - 1)
                mv = lambda: (int(rng.integers(-lim, min(lim, right))), int(rng.integers(-lim, lim)))
                m['fpred'] = dict(sel=(int(rng.integers(0, 2)), int(rng.integers(0, 2))), mvs=[mv(), mv()])
    pf.alt_scan = int(rng.integers(0, 2))
    pf.top_first = int(rng.integers(0, 2))
    pf.rounding = int(rng.integers(0, 2))
    return pf


def future_p(rng, v, ref):
    """A P frame of frame-predicted macroblocks, small random vectors, nothing coded: no B macroblock is skipped."""
    mbs = [[dict(kind='inter', mvs=[(int(rng.integers(-4, 5)), int(rng.integers(-4, 5)))] * 4, coefs=[[]] * 6)
            for _ in range(v.w // 16)] for _ in range(v.h // 16)]
    pf = penc.PFrame(v, mbs, 4)
    return pf


def brules(seed, n):
    rng = np.random.default_rng(seed)
    w, h = 64, 48
    combos = list(itertools.product(['div', 'shr', 'same'], benc.B_STORE))
    score = {c: 0 for c in combos}
    for t in range(n):
        v = Vol(w, h, interlaced=True)
        b0 = vos_vo_vol(v)
        ref = field_reference(rng, v, b0)
        pf = future_p(rng, v, ref)
        trd, trb = 2, 1
        pf.time = trd
        up = pf.encode(ref)
        r = lambda lim: (int(rng.integers(-lim, lim + 1)), int(rng.integers(-lim, lim + 1)))
        kind0 = ['fwd', 'back', 'interp'][t % 3]
        fp = dict(fsel=(int(rng.integers(0, 2)), int(rng.integers(0, 2))), fmvs=[r(6), r(6)],
                  bsel=(int(rng.integers(0, 2)), int(rng.integers(0, 2))), bmvs=[r(6), r(6)])
        F1, B2 = r(8), r(8)
        start_f, start_b = (2 * int(rng.integers(-3, 4)) + 1, r(5)[0]), (r(5)[0], 2 * int(rng.integers(-3, 4)) + 1)
        for combo in combos:
            mbs = [[dict(kind='fwd', fmv=(0, 0)) for _ in range(w // 16)] for _ in range(h // 16)]
            mbs[0][0] = dict(kind='interp', fmv=start_f[::-1], bmv=start_b)  # odd verticals before the field macroblock
            mbs[0][1] = dict(kind=kind0, fmv=(0, 0), bmv=(0, 0), fieldpred=dict(fp))
            mbs[0][2] = dict(kind='fwd', fmv=F1)
            mbs[0][3] = dict(kind='back', bmv=B2)
            bf = benc.BFrame(v, mbs, 4, pf, trb, trd, trb)
            bf.fpred_rule, bf.bstore_rule = combo
            ub = bf.encode(ref, pf.picture)
            win, *_ = decode([b0.bytes(), up, ub], w, h)
            if len(win) == 3 and all((win[1][i].astype(int) == bf.picture[i]).all() for i in range(3)):
                score[combo] += 1
    print('of %d trials, the combinations (predictor, row predictor after) Windows agrees with:' % n)
    for c, k in sorted(score.items(), key=lambda kv: -kv[1])[:8]:
        print('  %-24s %d' % (c, k))


def direct(seed, n):
    rng = np.random.default_rng(seed)
    w, h = 64, 48
    rules = ['none', 'parity', 'parity_rev', 'raw', 'raw_rev']
    score = {(r, tff): [0, 0] for r in rules for tff in (0, 1)}
    for t in range(n):
        v = Vol(w, h, interlaced=True)
        b0 = vos_vo_vol(v)
        ref = field_reference(rng, v, b0)
        tff = t % 2
        trd = int(rng.integers(2, 5))
        trb = int(rng.integers(1, trd))
        r = lambda lim: (int(rng.integers(-lim, lim + 1)), int(rng.integers(-lim, lim + 1)))
        pm = [[dict(kind='inter', mvs=[(0, 0)] * 4, coefs=[[]] * 6,
                    fpred=dict(sel=(int(rng.integers(0, 2)), int(rng.integers(0, 2))), mvs=[r(8), r(8)]))
               for _ in range(w // 16)] for _ in range(h // 16)]
        deltas = [[r(2) for _ in range(w // 16)] for _ in range(h // 16)]
        for rule in rules:
            pf = penc.PFrame(v, [[dict(m, fpred=dict(m['fpred'])) for m in row] for row in pm], 4)
            pf.time, pf.top_first = trd, tff
            up = pf.encode(ref)
            mbs = [[dict(kind='direct', delta=deltas[my][mx], modb_full=True) for mx in range(w // 16)] for my in range(h // 16)]
            bf = benc.BFrame(v, mbs, 4, pf, trb, trd, trb)
            bf.fdirect_rule, bf.top_first = rule, tff
            ub = bf.encode(ref, pf.picture)
            win, *_ = decode([b0.bytes(), up, ub], w, h)
            sc = score[(rule, tff)]
            sc[1] += 1
            if len(win) == 3 and all((win[1][i].astype(int) == bf.picture[i]).all() for i in range(3)):
                sc[0] += 1
    for (rule, tff), (k, c) in sorted(score.items(), key=lambda kv: -kv[1][0]):
        print('  %-12s top_field_first %d: %d of %d' % (rule, tff, k, c))


def bframes(seed, n, with_ours):
    import bcheck
    rng = np.random.default_rng(seed)
    res = {}
    for t in range(n):
        w, h = 16 * int(rng.integers(2, 6)), 16 * int(rng.integers(2, 5))
        v = Vol(w, h, interlaced=True, verid=2, quarter=True, vot=17, profile=0xF5) if QPEL else Vol(w, h, interlaced=True)
        b0 = vos_vo_vol(v)
        ref = field_reference(rng, v, b0)
        trd = int(rng.integers(2, 6))
        trb = int(rng.integers(1, trd))
        pf = random_interlaced_p(rng, v, False)
        pf.qpel = QPEL
        pf.time = trd
        up = pf.encode(ref)
        residual = t % 2 == 1
        bf = bcheck.random_b(rng, v, pf, trb, trd, residual)
        for my, row in enumerate(bf.mbs):
            for mx, m in enumerate(row):
                m['field'] = bool(rng.random() < 0.5)
                if m['kind'] != 'direct' and rng.random() < 0.5:
                    right = 2 * (v.w + 16 - 16 * (mx + 1))
                    mv = lambda: (int(rng.integers(-10, min(10, right))), int(rng.integers(-10, 10)))
                    m['fieldpred'] = dict(fsel=(int(rng.integers(0, 2)), int(rng.integers(0, 2))), fmvs=[mv(), mv()],
                                          bsel=(int(rng.integers(0, 2)), int(rng.integers(0, 2))), bmvs=[mv(), mv()])
                if m['kind'] == 'direct':  # field direct mode's vectors stay within Windows' right edge
                    m['delta'] = (min(m['delta'][0], 0), m['delta'][1])
        bf.alt_scan = int(rng.integers(0, 2))
        bf.top_first = pf.top_first
        bf.qpel = QPEL
        qp = bf.qp0  # the quant as the model will go (macroblocks skipped by the rule and direct ones change none):
        for my, row in enumerate(bf.mbs):  # no change may take it out of range
            for mx, m in enumerate(row):
                if pf.mbs[my][mx]['kind'] == 'skip' or m['kind'] == 'direct' or not any(m.get('coefs') or []):
                    continue
                if not 1 <= qp + m.get('dq', 0) <= 31:
                    m['dq'] = 0
                qp += m.get('dq', 0)
        ub = bf.encode(ref, pf.picture)
        units, model = [b0.bytes(), up, ub], [ref, bf.picture, pf.picture]
        win, *_ = decode(units, w, h)
        tol = 1 if residual else 0
        good = len(win) == 3 and all(int(np.abs(a[i].astype(int) - m[i]).max()) <= tol for a, m in zip(win, model) for i in range(3))
        key = 'B%s' % (' residual' if residual else '')
        r = res.setdefault(key, [0, 0, 0])
        r[0] += 1
        r[1] += good
        if not good and len(win) == 3:
            d = np.abs(win[1][0].astype(int) - bf.picture[0])
            ys, xs = np.nonzero(d > tol)
            if len(ys):
                my, mx = int(ys[0]) // 16, int(xs[0]) // 16
                m = bf.mbs[my][mx]
                col = pf.mbs[my][mx]
                print('t%d %dx%d: first luma difference MB (%d, %d): %s%s%s, co-located %s%s' % (
                    t, w, h, my, mx, m['kind'], ' field pred' if m.get('fieldpred') else '',
                    ' field dct' if m.get('field') else '', col['kind'], ' field pred' if col.get('fpred') else ''))
            else:
                print('t%d: chroma only' % t)
        elif not good:
            print('t%d: Windows gave %d frames' % (t, len(win)))
        if with_ours:
            try:
                got, damaged, size = ours(units)
            except RuntimeError as e:
                got = []
            r[2] += len(got) == 3 and all((g[i].astype(int) == m[i]).all() for g, m in zip(got, model) for i in range(3))
    for k, (c, g, o) in res.items():
        print('%s: Windows as the model %d of %d%s' % (k, g, c, (', ours %d' % o) if with_ours else ''))


def pframes(seed, n, with_ours):
    rng = np.random.default_rng(seed)
    res = {}
    for t in range(n):
        w, h = 16 * int(rng.integers(2, 6)), 16 * int(rng.integers(2, 5))
        v = Vol(w, h, interlaced=True, verid=2, quarter=True, vot=17, profile=0xF5) if QPEL else Vol(w, h, interlaced=True)
        b0 = vos_vo_vol(v)
        ref = field_reference(rng, v, b0)
        residual = t % 2 == 1
        pf = random_interlaced_p(rng, v, residual)
        pf.qpel = QPEL
        unit = pf.encode(ref)
        units, model = [b0.bytes(), unit], [ref, pf.picture]
        win, *_ = decode(units, w, h)
        tol = 1 if residual else 0
        good = len(win) == 2 and all(int(np.abs(a[i].astype(int) - m[i]).max()) <= tol for a, m in zip(win, model) for i in range(3))
        key = 'P%s' % (' residual' if residual else '')
        r = res.setdefault(key, [0, 0, 0])
        r[0] += 1
        r[1] += good
        if not good and len(win) == 2:
            d = np.abs(win[1][0].astype(int) - pf.picture[0])
            ys, xs = np.nonzero(d > tol)
            if len(ys):
                my, mx = int(ys[0]) // 16, int(xs[0]) // 16
                m = pf.mbs[my][mx]
                print('t%d %dx%d: first luma difference MB (%d, %d): %s%s%s' % (t, w, h, my, mx, m['kind'],
                      ' field pred' if m.get('fpred') else '', ' field dct' if m.get('field') else ''))
            else:
                print('t%d: chroma only' % t)
        elif not good:
            print('t%d: Windows gave %d frames' % (t, len(win)))
        if with_ours:
            try:
                got, damaged, size = ours(units)
            except RuntimeError as e:
                got = []
            r[2] += len(got) == 2 and all((g[i].astype(int) == m[i]).all() for g, m in zip(got, model) for i in range(3))
    for k, (c, g, o) in res.items():
        print('%s: Windows as the model %d of %d%s' % (k, g, c, (', ours %d' % o) if with_ours else ''))


def field_reference(rng, v, b):
    """An I frame of field-DCT macroblocks with DC-only blocks (exact in any IDCT): the two fields differ."""
    mbs = []
    for my in range(v.h // 16):
        row = []
        for mx in range(v.w // 16):
            blocks = []
            for k in range(6):
                L = np.zeros(64, int)
                L[0] = int(rng.integers(10, 250))
                blocks.append(L)
            row.append(dict(qp=2, ac_pred=False, blocks=blocks, field=True))
        mbs.append(row)
    fr = enc.IFrame(v, mbs, 2)
    fr.encode(b)
    return fr.picture


def rules(seed, n):
    rng = np.random.default_rng(seed)
    w, h = 64, 48
    combos = list(itertools.product(penc.FIELD_PRED, ['shr', 'round', 'or', 'div'], ['sum', 'shr', 'round', 'or']))
    score = {c: 0 for c in combos}
    for t in range(n):
        v = Vol(w, h, interlaced=True)
        b0 = vos_vo_vol(v)
        ref = field_reference(rng, v, b0)
        r = lambda lim: (int(rng.integers(-lim, lim + 1)), int(rng.integers(-lim, lim + 1)))
        A = (int(rng.integers(-6, 7)), 2 * int(rng.integers(-3, 4)) + 1)  # an odd vertical
        fp = dict(sel=(int(rng.integers(0, 2)), int(rng.integers(0, 2))), mvs=[r(6), r(6)])
        C = r(8)
        for combo in combos:
            mbs = [[dict(kind='skip') for _ in range(w // 16)] for _ in range(h // 16)]
            mbs[0][0] = dict(kind='inter', mvs=[A] * 4, coefs=[[]] * 6)
            mbs[0][1] = dict(kind='inter', mvs=[(0, 0)] * 4, coefs=[[]] * 6, fpred=dict(sel=fp['sel'], mvs=list(fp['mvs'])))
            mbs[0][2] = dict(kind='inter', mvs=[C] * 4, coefs=[[]] * 6)
            pf = penc.PFrame(v, mbs, 4)
            pf.fpred_rule, pf.fstore_rule, pf.fstore_y = combo
            unit = pf.encode(ref)
            win, *_ = decode([b0.bytes(), unit], w, h)
            if len(win) == 2 and all((win[1][i].astype(int) == pf.picture[i]).all() for i in range(3)):
                score[combo] += 1
    best = sorted(score.items(), key=lambda kv: -kv[1])
    print('of %d trials, the combinations (predictor, kept x, kept y) Windows agrees with:' % n)
    for c, k in best[:8]:
        print('  %-28s %d' % (c, k))


def intra(seed, n, alt_mode):
    rng = np.random.default_rng(seed)
    res = {}
    for t in range(n):
        w, h = 16 * int(rng.integers(2, 6)), 16 * int(rng.integers(2, 5))
        fr = intra_check.random_frame(rng, w, h)
        fr.v = Vol(w, h, interlaced=True)
        for row in fr.mbs:
            for m in row:
                m['field'] = bool(rng.random() < 0.5)
                for L in m['blocks']:
                    L[1:] = np.clip(L[1:], -20, 20)
        fr.alt_scan = t % 2
        fr.alt_mode = alt_mode
        fr.top_first = int(rng.integers(0, 2))
        unit = fr.encode()
        win, *_ = decode([unit], w, h)
        good = len(win) == 1 and all(int(np.abs(win[0][i].astype(int) - fr.picture[i]).max()) <= 1 for i in range(3))
        key = 'alternate scan' if fr.alt_scan else 'zigzag'
        r = res.setdefault(key, [0, 0, 0])
        r[0] += 1
        r[1] += good
        try:
            got, *_ = ours([unit])
        except RuntimeError:
            got = []
        r[2] += len(got) == 1 and all((got[0][i].astype(int) == fr.picture[i]).all() for i in range(3))
    for k, (c, g, o) in res.items():
        print('intra, %s (%s): Windows as the model %d of %d, ours %d' % (k, alt_mode, g, c, o))


def main():
    what = sys.argv[1]
    args = [a for a in sys.argv[2:] if not a.startswith('--')]
    seed = int(args[0]) if args else 1
    n = int(args[1]) if len(args) > 1 else 20
    alt_mode = sys.argv[sys.argv.index('--alt-mode') + 1] if '--alt-mode' in sys.argv else 'all'
    if what == 'intra':
        intra(seed, n, alt_mode)
    elif what == 'rules':
        rules(seed, n)
    elif what == 'direct':
        direct(seed, n)
    elif what == 'brules':
        brules(seed, n)
    elif what == 'b':
        bframes(seed, n, '--ours' in sys.argv)
    elif what == 'p':
        pframes(seed, n, '--ours' in sys.argv)


if __name__ == '__main__':
    main()
