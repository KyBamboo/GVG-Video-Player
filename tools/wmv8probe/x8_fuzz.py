# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: random frames from x8model.py's generator put to Windows' decoder; the model's pictures against
Windows', block by block (decoding order).

  python x8_fuzz.py N SEED [W H Q [loop] [alldc] [bit0=ODDS] [zero=ODDS] [final=ODDS] ...]
  (loop: the stream's loop switch on, the model filtering as measured; alldc: all eight DC tables; other k=v: the
  generator's odds)
"""
import sys, random
import numpy as np
import x8lab as X
import x8model as M

M.HYP['dc_tables'] = [0, 2, 3]


def first_diff(m, f, w, h):
    bw = m.bw
    for by in range(h // 8):
        for bx in range(w // 8):
            if not np.array_equal(m.Y[by * 8:by * 8 + 8, bx * 8:bx * 8 + 8], f[0][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8]):
                return 'Y(%d,%d)' % (by, bx)
            if bx & 1 and by & 1:
                for name, P, pl in (('U', m.U, 1), ('V', m.V, 2)):
                    cy, cx = by >> 1, bx >> 1
                    if not np.array_equal(P[cy * 8:cy * 8 + 8, cx * 8:cx * 8 + 8], f[pl][cy * 8:cy * 8 + 8, cx * 8:cx * 8 + 8]):
                        return '%s(%d,%d)' % (name, cy, cx)
    return None


if __name__ == '__main__':
    import w8lab as E
    n, seed = int(sys.argv[1]), int(sys.argv[2])
    w, h, q = (int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])) if len(sys.argv) > 5 else (32, 16, 9)
    opts = sys.argv[6:]
    loop = 'loop' in opts
    if 'hv' in opts:
        M.HYP['lf_order'] = 'hv'
    if 'alldc' in opts:
        M.HYP['dc_tables'] = list(range(8))
    odds = {}
    for o in opts:
        if '=' in o:
            k, v = o.split('=')
            odds[k] = float(v)
    if 'bit0' in odds:
        M.HYP['bit0_odds'] = odds.pop('bit0')
    priv = E.settings(loop=int(loop))
    rng = random.Random(seed)
    same = diff = unknown = broken = 0
    reasons, firsts = {}, {}
    for i in range(n):
        m = M.X8Model(w, h, q, rng=rng, odds=odds, loop=loop)
        try:
            m.run()
        except M.Unknown as e:
            unknown += 1
            reasons[str(e)] = reasons.get(str(e), 0) + 1
            continue
        f = X.frame(m.bits, q, w, h, priv=priv)
        if f is None:
            broken += 1
            continue
        d = first_diff(m, f, w, h)
        if d is None:
            same += 1
        else:
            diff += 1
            firsts[d] = firsts.get(d, 0) + 1
    print('%dx%d q %d: %d the same, %d differ (first differing block: %s), %d refused by Windows, %d not modelled %s' % (
        w, h, q, same, diff, firsts, broken, unknown, reasons))
