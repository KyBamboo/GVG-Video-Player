# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Intensity compensation in P fields (fp.py's two frames over textured fields: the P field the second frame's bottom,
its references the I field above it, 'opp', and the first frame's bottom field, 'same'). MVMODE's escape 0001, then
as hypothesised MVMODE2, INTCOMPFIELD (1 both, 00 and 01 one), LUMSCALE1, LUMSHIFT1, [LUMSCALE2, LUMSHIFT2]. Every
macroblock copies its reference (NUMREF 0, the vector a whole line's); what each sample value became says which
reference was changed, and by which table.

  python fp_ic.py
"""
import numpy as np
import fp as P, fp_pred as FP, ifp_mode as Mo

N = P.MBW * P.MBH
SEEDS = (100, 101, 102)

def table(lumscale, lumshift):
    if not lumscale:
        scale, shift = -64, (255 - lumshift * 2) * 64 + (128 * 64 if lumshift > 31 else 0)
    else:
        scale, shift = lumscale + 32, (lumshift - 64 if lumshift > 31 else lumshift) * 64
    i = np.arange(256)
    return np.clip((scale * i + shift + 32) >> 6, 0, 255), np.clip((scale * (i - 128) + 128 * 64 + 32) >> 6, 0, 255)

def observed(ref, out):
    """The table ref -> out if out is a function of ref (else None), as {value: value}."""
    t = {}
    for v in np.unique(ref):
        o = np.unique(out[ref == v])
        if len(o) != 1:
            return None
        t[int(v)] = int(o[0])
    return t

def name(t, cands):
    if t is None:
        return 'not a table'
    for k, (ty, tc) in cands.items():
        if all(ty[v] == o for v, o in t.items()):
            return k
    return 'other: ' + str(sorted(t.items())[:6])

def run(reffield, field_bits, scales, m2='1mv', numref=0):
    s = P.p_head(numref=numref, reffield=reffield, mvmode='ic', ic=(m2, field_bits, scales))
    v = (0, -2) if reffield == 0 else (0, 0)
    s += (FP.CODES['1mv'] + Mo.mv_bits(*v) if v != (0, 0) else FP.CODES['1mv0']) + FP.CODES['1mv0'] * (N - 1)
    r = P.decode2(s, seeds=SEEDS)
    if r is None or P.broken(r[1]):
        return 'broken'
    pf = P.field_of(r[1], 1)
    ref = P.ref2('opp' if reffield == 0 else 'same', SEEDS)
    cands = {'none': (np.arange(256), np.arange(256))}
    for k in range(0, len(scales), 2):
        cands['table %d' % (k // 2 + 1)] = table(scales[k], scales[k + 1])
    out = name(observed(ref, pf), cands)
    refc = [P.ref2('opp' if reffield == 0 else 'same', SEEDS, c) for c in (1, 2)]
    pc = [P.field_of(r[1], 1, c) for c in (1, 2)]
    # (chroma copies only from the same parity: the other's half line is a quarter chroma line)
    ch = [name(observed(refc[c], pc[c]), {kk: (vv[1], vv[1]) for kk, vv in cands.items()}) for c in (0, 1)] if reffield else '-'
    return 'luma %s, chroma %s' % (out, ch)

def run_top(reffield, field_bits, scales):
    """The same with TFF 0: the I/P pair's I field the bottom, its P field the top (references: 'opp' that I field,
    'same' the first frame's top)."""
    import flab as FL, ilab as I
    s = P.p_head(numref=0, reffield=reffield, mvmode='ic', ic=('1mv', field_bits, scales))
    v = (0, 2) if reffield == 0 else (0, 0)
    s += (FP.CODES['1mv'] + Mo.mv_bits(*v) if v != (0, 0) else FP.CODES['1mv0']) + FP.CODES['1mv0'] * (N - 1)
    u0 = FL.unit(FL.pair_head('I/I', tff=0) + P.ref_bits(SEEDS[0]), P.ref_bits(SEEDS[1]))
    u1 = FL.unit(FL.pair_head('I/P', tff=0) + P.ref_bits(SEEDS[2]), s + '0' * 16)
    fr, _ = I.decode(P.priv(), [u0, u1], P.W_, P.H_)
    if len(fr) != 2 or P.broken(fr[1]):
        return 'broken'
    ref = P.field_of(fr[1], 1) if reffield == 0 else P.field_of(fr[0], 0)
    cands = {'none': (np.arange(256), np.arange(256))}
    for k in range(0, len(scales), 2):
        cands['table %d' % (k // 2 + 1)] = table(scales[k], scales[k + 1])
    return 'luma ' + name(observed(ref, P.field_of(fr[1], 0)), cands)

if __name__ == '__main__':
    S1, S2 = (20, 10), (40, 60)
    for reffield in (0, 1):
        for bits, sc in (('1', S1 + S2), ('00', S1), ('01', S1)):
            print('bottom P field: REFFIELD', reffield, 'INTCOMPFIELD', bits, 'scales', sc, '->', run(reffield, bits, sc), flush=True)
    for reffield in (0, 1):
        for bits, sc in (('1', S1 + S2), ('00', S1), ('01', S1)):
            print('top P field: REFFIELD', reffield, 'INTCOMPFIELD', bits, 'scales', sc, '->', run_top(reffield, bits, sc), flush=True)
