# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""How far a B frame's predicted vector may reach: a textured reference, a vector given to one macroblock of the top row,
and the next macroblock skipped so that its vector is the prediction alone. Found by matching its pixels in the reference.

  python pred_b.py [TAG]
"""
import sys
import numpy as np
import wmvlib as W, wmvlab as L, mv_codes as V, compare_frames as C, check_streams as S, fuzz as F

TAG = sys.argv[1] if len(sys.argv) > 1 else 'WMV3'
ADV = TAG == 'WVC1'
w, h = 160, 96
MBW, MBH = 10, 6
units, keys, times, priv = W.encode(TAG, S.pan(w, h, 2), w, h, kbps=4000, props=[W.prop(S.BFRAMES, -1, 1)])
if ADV:
    k = priv.index(bytes([0, 0, 1, 14])) + 4
    PRIV = priv[:k] + bytes([priv[k] & ~8]) + priv[k + 1:]
else:
    PRIV = bytes([priv[0], priv[1] & ~8]) + priv[2:]
LONG = F.MV_C[0][('long', 0, 0)]

def wrap(bits):
    return F.escape_bytes(L.to_bytes(bits + '1')) if ADV else L.to_bytes(bits)

def p_all_skip():
    s = ('0' + '00' + '0') if ADV else (L.ub(1, 2) + '1')
    s += L.ub(5, 5) + '0' + '0' + '0000' + '0' + '010' + '0' * MBH + L.ub(0, 2) + L.ub(0, 2) + '1' + '00' + '0' + '0'
    return wrap(s)

def b_frame(mb, dx, dy, skip_at=None):
    """B frame, a third of the way, quarter pels; row 0: macroblock mb has a vector difference, the others skipped forward."""
    s = ('10' + '00' + '0') if ADV else (L.ub(2, 2) + '00')
    s += '001' + L.ub(5, 5) + '0' + '0' + '1' + '0' + '0000' + '0' + '0000' + L.ub(0, 2) + L.ub(0, 2) + '1' + '00' + '0' + '0'
    for k in range(MBW * MBH):
        if k == mb:
            s += '0' + '0' + LONG + L.ub(dx & 511, 9) + L.ub(dy & 255, 8) + '0'
        else:
            s += '0' + '1' + '0'
    return wrap(s)

def find(fr, ref, mx, my):
    blk = fr[my * 16:my * 16 + 16, mx * 16:mx * 16 + 16]
    out = []
    for yy in range(0, h - 15):
        for xx in range(0, w - 15):
            if ref[yy, xx] == blk[0, 0] and np.array_equal(ref[yy:yy + 16, xx:xx + 16], blk):
                out.append(((xx - mx * 16) * 4, (yy - my * 16) * 4))
    return out

i_unit = units[0]
pu = p_all_skip()
base = W.decode(TAG, w, h, PRIV, [i_unit])[0][0][0]
print('private', PRIV.hex()[:24])
for m in (1, 3, 7):
    for v in (-60, -80, -100, -120, -160, -200, -256, 60, 100, 160, 200, 256):
        bu = b_frame(m, v, 0)
        fr = W.decode(TAG, w, h, PRIV, [i_unit, pu, bu, pu])[0]
        gv, dmg = C.ours(TAG, w, h, PRIV, [i_unit, pu, bu, pu])
        f = fr[1]
        same = all(np.array_equal(f[c], gv[1][c]) for c in range(3))
        print('MB %d given %5d: itself %s, next %s, GVG same %s' % (m, v, find(f[0], base, m, 0)[:2], find(f[0], base, m + 1, 0)[:2], same), flush=True)
    for v in (-30, -60, -100, -160, 60, 100, 160):
        bu = b_frame(m, 0, v)
        fr = W.decode(TAG, w, h, PRIV, [i_unit, pu, bu, pu])[0]
        gv, dmg = C.ours(TAG, w, h, PRIV, [i_unit, pu, bu, pu])
        f = fr[1]
        same = all(np.array_equal(f[c], gv[1][c]) for c in range(3))
        print('MB %d given dy %5d: itself %s, next %s, GVG same %s' % (m, v, find(f[0], base, m, 0)[:2], find(f[0], base, m + 1, 0)[:2], same), flush=True)
