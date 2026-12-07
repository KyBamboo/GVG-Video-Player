# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 at quantisers 1-5: block 0 read exactly as a DC and one coefficient (every pair tried through the
transform, x8fast's batch IDCT): AC-follows DC code (level L) + X (one bit) + table 0 bits + lq_b0 table 0's last
run 0 level 1 code + sign S + what follows (F).

  python x8_lowq_ac4.py Q
"""
import sys, os, json
import numpy as np
import x8w as W
import x8fast as XF

q = int(sys.argv[1]) if len(sys.argv) > 1 else 5
W.setsize(32, 16)
LQ = json.load(open(os.path.join(W.L.DATA, 'x8_dc_lq_full.json')))
TAB = json.load(open(os.path.join(W.L.DATA, 'x8_tables.json')))
acdc = {r[2]: r[0] for r in LQ['0'] if r[1] == 'ac' and r[2] is not None}
fin = {r[2]: r[0] for r in LQ['0'] if r[1] == 'final' and r[2] is not None}
code = [c for c in TAB['ac']['lq_b0']['0']['codes'] if c[1] and c[2] == 0 and c[3] == 1][0][0]
DCS = np.arange(-400, 401)
ACS = np.arange(-120, 121)


def read(f, place):
    b = f[0][:8, :8].astype(int)
    c = np.zeros((len(DCS), len(ACS), 8, 8), dtype=np.int64)
    c[:, :, 0, 0] = DCS[:, None]
    c[:, :, place[0], place[1]] = ACS[None, :]
    out = np.clip(128 + XF.idct(c.reshape(-1, 8, 8)), 0, 255).reshape(len(DCS), len(ACS), 8, 8)
    ok = np.argwhere((out == b[None, None]).all(axis=(2, 3)))
    return sorted(set((int(DCS[i]), int(ACS[j])) for i, j in ok))


def main():
    for L in (5, -5, 9, 2, 1, -1):
        for X in '01':
            for S in '01':
                for F in ('0', '1'):
                    f = W.frame('0' + '000' + acdc[L] + X + '000' + code + S + F, q)
                    r = None if f is None else read(f, (1, 0))
                    print('L %3d X %s S %s then %s: %s' % (L, X, S, F, 'refused' if f is None else r[:4]), flush=True)
    print('final codes, DC alone (then X):')
    for L in (5, -5, 1, -1, 0):
        for X in ('0', '1', '00', '11'):
            f = W.frame('0' + '000' + fin[L] + X, q)
            print('  L %d then %s: %s' % (L, X, 'refused' if f is None else W.value(f, 0)), flush=True)


if __name__ == '__main__':
    main()

