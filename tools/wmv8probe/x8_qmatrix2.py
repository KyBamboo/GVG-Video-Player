# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 quantisation matrix, exactly: block 1 after orientation code 5 (the other AC mode's table 0, scan B),
frame bit 0 = 1; one coefficient by the 7-bit escape at each place and level, read alone and beside a known one
at (1, 0) (its place has no matrix effect); the magnitudes both readings allow (x8fast's batch transform).

  python x8_qmatrix2.py Q     writes data/x8_qmatrix2_qQ.json: {place index: {level: [magnitudes]}}
"""
import sys, os, json
import numpy as np
import x8w as W
import x8fast as XF

q = int(sys.argv[1]) if len(sys.argv) > 1 else 9
W.setsize(32, 16)
E = '111101111'
ESC7 = '1111101101111'
SCAN = [tuple(p) for p in json.load(open(os.path.join(W.L.DATA, 'x8_ac_lq_m0.json')))['0']['scan']]
CTX = ('1' + '010' + '001' + '0' + '110' + E + '0001' + '000000' + '0' + '0' + E + '0001' + '000001' + '0' + '1' + E
       + '0000' + '000011' + '1' + '0' + '00' + '11101')
f = W.frame(CTX + '1011', q)
PRED = f[0][:8, 8:16].astype(int)
REF = 6
REFMAG = 2 * q * REF + ((q - 1) | 1)


def candidates(bits, place, extra):
    g = W.frame(bits, q)
    if g is None:
        return None
    r = g[0][:8, 8:16].astype(int) - PRED
    if (g[0][:8, 8:16] == 0).any() or (g[0][:8, 8:16] == 255).any():
        return None
    est = np.linalg.solve(W._BASIS, r.reshape(64).astype(float)).reshape(8, 8)[place]
    ms = np.arange(int(est) - 12, int(est) + 13)
    c = np.zeros((len(ms), 8, 8), dtype=np.int64)
    for p, v in extra:
        c[:, p[0], p[1]] = v
    c[:, place[0], place[1]] += ms
    ok = (XF.idct(c) == r[None]).all(axis=(1, 2))
    return set(int(m) for m in ms[ok])


out = {}
for idx in range(1, 64):
    place = SCAN[idx]
    out[idx] = {}
    for L in (1, 2, 3, 4, 6, 8, 12, 16, 24):
        alone = candidates(CTX + '0000' + '000' + ESC7 + W.ub(L - 1, 7) + W.ub(idx - 1, 6) + '1' + '0', place, [])
        if idx > 1:
            withref = candidates(CTX + '0000' + '000' + ESC7 + W.ub(REF - 1, 7) + W.ub(0, 6) + '0' + '0' +
                                 ESC7 + W.ub(L - 1, 7) + W.ub(idx - 2, 6) + '1' + '0', place, [(SCAN[1], REFMAG)])
        else:
            withref = alone
        both = sorted(alone & withref) if alone is not None and withref is not None else None
        out[idx][L] = both
    print('place %2d %s: %s' % (idx, place, ' '.join('%d:%s' % (L, v[0] if v and len(v) == 1 else v) for L, v in out[idx].items())), flush=True)
json.dump(out, open(os.path.join(W.L.DATA, 'x8_qmatrix2_q%d.json' % q), 'w'))
