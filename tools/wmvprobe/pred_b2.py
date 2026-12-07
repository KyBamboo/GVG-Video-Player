# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What a B macroblock leaves behind as its vector the way it doesn't use: the later anchor has a long vector at one
macroblock, the B frame's macroblock there goes the other way, and the macroblock after it takes its prediction alone,
found by matching its pixels in the reference.

  python pred_b2.py [TAG]
"""
import sys
import numpy as np
import wmvlib as W, wmvlab as L, compare_frames as C, check_streams as S, fuzz as F

TAG = sys.argv[1] if len(sys.argv) > 1 else 'WMV3'
ADV = TAG == 'WVC1'
w, h = 320, 96
MBW, MBH = 20, 6
units, keys, times, priv = W.encode(TAG, S.pan(w, h, 2), w, h, kbps=6000, props=[W.prop(S.BFRAMES, -1, 1)])
if ADV:
    k = priv.index(bytes([0, 0, 1, 14])) + 4
    PRIV = priv[:k] + bytes([priv[k] & ~8]) + priv[k + 1:]
else:
    PRIV = bytes([priv[0], priv[1] & ~8]) + priv[2:]
LONG = F.MV_C[0][('long', 0, 0)]

def wrap(bits):
    return F.escape_bytes(L.to_bytes(bits + '1')) if ADV else L.to_bytes(bits)

def p_frame(k, dx, dy, mby=0):
    s = ('0' + '00' + '0') if ADV else (L.ub(1, 2) + '1')
    s += L.ub(5, 5) + '0' + '0' + '1' + '0' + '0000' + L.ub(0, 2) + L.ub(0, 2) + '1' + '00' + '0' + '0'
    for j in range(MBW * MBH):
        s += '1' if j != k else '0' + LONG + L.ub(dx & 511, 9) + L.ub(dy & 255, 8)
    return wrap(s + '1' * 64)

def b_frame(k, frac='001', late=False):
    s = ('10' + '00' + '0') if ADV else (L.ub(2, 2) + '00')
    s += frac + L.ub(5, 5) + '0' + '0' + '1' + '0' + '0000' + '0' + '0000' + L.ub(0, 2) + L.ub(0, 2) + '1' + '00' + '0' + '0'
    fw, bk = ('10', '0') if late else ('0', '10')
    for j in range(MBW * MBH):
        s += '0' + '1' + (bk if j == k else fw)  # not direct, skipped, which way
    return wrap(s)

def find(fr, ref, mx, my):
    blk = fr[my * 16:my * 16 + 16, mx * 16:mx * 16 + 16]
    out = []
    for yy in range(0, h - 15):
        for xx in range(0, w - 15):
            if ref[yy, xx] == blk[0, 0] and np.array_equal(ref[yy:yy + 16, xx:xx + 16], blk):
                out.append(((xx - mx * 16) * 4, (yy - my * 16) * 4))
    return out

I = units[0]
base = W.decode(TAG, w, h, PRIV, [I])[0][0][0]
print('private', PRIV.hex()[:20])
for my, mx in ((0, 12), (1, 12)):
    k = my * MBW + mx
    for frac, late, name in (('001', False, '1/3'), ('010', True, '2/3')):
        for (vx, vy) in ((-40, 0), (-96, 0), (-128, 0), (-160, 0), (-184, 0), (-200, 0), (-240, 0), (-256, 0), (40, 0), (96, 0), (128, 0), (200, 0), (252, 0), (-200, -128), (-120, -40), (120, 64)):
            us = [I, p_frame(k, vx, vy), b_frame(k, frac, late), p_frame(k, 0, 0)]
            fr = W.decode(TAG, w, h, PRIV, us)[0]
            gv, dmg = C.ours(TAG, w, h, PRIV, us)
            same = all(np.array_equal(fr[1][c], gv[1][c]) for c in range(3)) if len(gv) > 1 else None
            print('row %d frac %s anchor vector %s: next MB %s, GVG same %s' % (my, name, (vx, vy), find(fr[1][0], base, mx + 1, my)[:2], same), flush=True)
