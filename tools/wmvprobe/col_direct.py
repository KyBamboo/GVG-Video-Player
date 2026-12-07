# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What vectors a direct macroblock really uses: the later anchor's macroblock has a long vector, and the B frame's macroblock
there is direct. Its luma is the average of two blocks, one from each anchor; every pair of horizontal vectors is tried.

  python col_direct.py [TAG] [FRACS] [MXS] [VS]
"""
import sys
import numpy as np
import wmvlib as W, wmvlab as L, compare_frames as C, check_streams as S, fuzz as F

TAG = sys.argv[1] if len(sys.argv) > 1 else 'WMV3'
ADV = TAG == 'WVC1'
w, h = int(sys.argv[5]) if len(sys.argv) > 5 else 320, 96
MBW, MBH = w // 16, 6
units, keys, times, priv = W.encode(TAG, S.pan(w, h, 2), w, h, kbps=8000, props=[W.prop(S.BFRAMES, -1, 1)])
if ADV:
    k = priv.index(bytes([0, 0, 1, 14])) + 4
    PRIV = priv[:k] + bytes([priv[k] & ~8]) + priv[k + 1:]
else:
    PRIV = bytes([priv[0], priv[1] & ~8]) + priv[2:]
LONG = F.MV_C[0][('long', 0, 0)]
FRACS = {'1/2': ('000', 128), '1/3': ('001', 85), '2/3': ('010', 170), '1/4': ('011', 64), '3/4': ('100', 192)}

def wrap(bits):
    return F.escape_bytes(L.to_bytes(bits + '1')) if ADV else L.to_bytes(bits)

def row0(k, invert):
    return invert + '010' + '1' + ''.join('1' if j == k else '0' for j in range(MBW)) + '0' * (MBH - 1)

TAIL = L.ub(0, 2) + L.ub(0, 2) + '1' + '00' + '0' + '0'

def p_one(k, dx, dy):
    s = (('0' + '00' + '0') if ADV else (L.ub(1, 2) + '1')) + L.ub(5, 5) + '0' + '0'
    return wrap(s + '1' + row0(k, '1') + TAIL + LONG + L.ub(dx & 511, 9) + L.ub(dy & 255, 8) + '1' * 256)

def b_frame(k, frac):
    code, n = FRACS[frac]
    fw = '10' if n >= 128 else '0'
    s = ('10' + '00' + '0') if ADV else (L.ub(2, 2) + '00')
    s += code + L.ub(5, 5) + '0' + '0' + '1' + '0' + '0000' + '0' + '0000' + TAIL
    for j in range(MBW * MBH):
        s += '1' + '1' if j == k else '0' + '1' + fw
    return wrap(s)

TAPS = {1: (-4, 53, 18, -3), 2: (-1, 9, 9, -1), 3: (-3, 18, 53, -4)}

def blocks(ref, mx, rnd):
    rows = ref[:16].astype(int)
    pad = np.pad(rows, ((0, 0), (128, 128)), mode='edge')
    vs = list(range(-256, 257))
    out = np.zeros((len(vs), 16, 16), dtype=np.int16)
    for i, v in enumerate(vs):
        xi, fx = (mx * 16 * 4 + v) >> 2, (mx * 16 * 4 + v) & 3
        x0 = xi + 128
        if x0 < 2 or x0 + 18 >= pad.shape[1]:
            out[i] = -30000
            continue
        if not fx:
            out[i] = pad[:, x0:x0 + 16]
            continue
        t = TAPS[fx]
        s = t[0] * pad[:, x0 - 1:x0 + 15] + t[1] * pad[:, x0:x0 + 16] + t[2] * pad[:, x0 + 1:x0 + 17] + t[3] * pad[:, x0 + 2:x0 + 18]
        sh, base = (4, 8) if fx == 2 else (6, 32)
        out[i] = np.clip((s + base - rnd) >> sh, 0, 255)
    return vs, out

def pairs(fr, r0, r1, mx, rnd):
    T = fr[:16, mx * 16:mx * 16 + 16].astype(np.int16)
    vs, A = blocks(r0, mx, rnd)
    _, B = blocks(r1, mx, rnd)
    out = []
    for i, va in enumerate(vs):
        if A[i, 0, 0] < 0:
            continue
        m = (A[i] + B + 1) >> 1
        hit = np.nonzero(np.all(m == T, axis=(1, 2)))[0]
        out += [(va, vs[j]) for j in hit]
    return out

I = units[0]
base = W.decode(TAG, w, h, PRIV, [I])[0][0][0]
print('private', PRIV.hex()[:20])
fr_list = sys.argv[2].split(',') if len(sys.argv) > 2 else ['1/2', '2/3']
MXS = eval(sys.argv[3]) if len(sys.argv) > 3 else (0, 1, 2, 3, 5, 16, 17, 18)
VS = eval(sys.argv[4]) if len(sys.argv) > 4 else (-240, -160, -80, 80, 160, 240)
for frac in fr_list:
    n = FRACS[frac][1]
    for mx in MXS:
        for V in VS:
            us = [I, p_one(mx, V, 0), b_frame(mx, frac), p_one(mx, 0, 0)]
            fr = W.decode(TAG, w, h, PRIV, us)[0]
            gv, dmg = C.ours(TAG, w, h, PRIV, us)
            info, extra = C.probe(TAG, w, h, PRIV, us, 2)
            i = info[mx]
            same = all(np.array_equal(fr[1][c], gv[1][c]) for c in range(3))
            print(frac, 'MB', mx, 'col', V, 'plain scale', (V * n + 128) >> 8, (V * (n - 256) + 128) >> 8, 'Windows', pairs(fr[1][0], base, fr[2][0], mx, extra[0])[:3], 'GVG', i['mv'][0][0], i['mv'][1][0], 'same', same, flush=True)
