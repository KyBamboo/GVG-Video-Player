# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Where a block of a four-vector macroblock really reads from when its vector points far outside the frame: each vector, the
position and fraction that reproduce Windows' block.

  python edge_block.py [TAG] [BLOCK] [MX] [VS] [AXIS]
"""
import sys
import numpy as np
import wmvlib as W, wmvlab as L, compare_frames as C, check_streams as S, fuzz as F

TAG = sys.argv[1] if len(sys.argv) > 1 else 'WMV3'
BLOCK = int(sys.argv[2]) if len(sys.argv) > 2 else 1
MX = int(sys.argv[3]) if len(sys.argv) > 3 else 0
VS = eval(sys.argv[4]) if len(sys.argv) > 4 else range(-100, -220, -7)
AXIS = sys.argv[5] if len(sys.argv) > 5 else 'x'
ADV = TAG == 'WVC1'
w, h = 96, 96
MBW, MBH = 6, 6
units, keys, times, priv = W.encode(TAG, S.pan(w, h, 2), w, h, kbps=8000, props=[W.prop(S.BFRAMES, -1, 0)])
PRIV = priv
if ADV:
    k = priv.index(bytes([0, 0, 1, 14])) + 4
    PRIV = priv[:k] + bytes([priv[k] & ~8]) + priv[k + 1:]
else:
    PRIV = bytes([priv[0], priv[1] & ~8]) + priv[2:]
LONG = F.MV_C[0][('long', 0, 0)]
CBP0 = F.CBP_P[0]

def wrap(bits):
    return F.escape_bytes(L.to_bytes(bits + '1')) if ADV else L.to_bytes(bits)

def row0(k, invert):
    return invert + '010' + '1' + ''.join('1' if j == k else '0' for j in range(MBW)) + '0' * (MBH - 1)

TAIL = L.ub(0, 2) + L.ub(0, 2) + '1' + '00' + '0' + '0'

def p_four(k, blocks):
    s = (('0' + '00' + '0') if ADV else (L.ub(1, 2) + '1')) + L.ub(5, 5) + '0' + '0' + '01' + row0(k, '0') + row0(k, '1') + TAIL + CBP0[60]
    for b in blocks:
        s += LONG + L.ub(b[0] & 511, 9) + L.ub(b[1] & 255, 8)
    return wrap(s + '1' * 256)

TAPS = {1: (-4, 53, 18, -3), 2: (-1, 9, 9, -1), 3: (-3, 18, 53, -4)}

def read(ref, sx, sy, fx, fy, rnd):
    def px(y, x):
        return int(ref[min(max(y, 0), h - 1), min(max(x, 0), w - 1)])
    out = np.zeros((8, 8), dtype=int)
    for j in range(8):
        for i in range(8):
            if fx:
                t = TAPS[fx]
                s = sum(t[n] * px(sy + j, sx + i + n - 1) for n in range(4))
                sh, b = (4, 8) if fx == 2 else (6, 32)
                out[j, i] = min(max((s + b - rnd) >> sh, 0), 255)
            elif fy:
                t = TAPS[fy]
                s = sum(t[n] * px(sy + j + n - 1, sx + i) for n in range(4))
                sh, b = (4, 8) if fy == 2 else (6, 32)
                out[j, i] = min(max((s + b - (1 - rnd)) >> sh, 0), 255)
            else:
                out[j, i] = px(sy + j, sx + i)
    return out

I = units[0]
base = W.decode(TAG, w, h, PRIV, [I])[0][0][0].astype(int)
bx, by = MX * 16 + (BLOCK & 1) * 8, (BLOCK >> 1) * 8
print('private', PRIV.hex()[:20], 'block at', bx, by)
for V in VS:
    d = [(0, 0)] * 4
    d[BLOCK] = (V, 0) if AXIS == 'x' else (0, V)
    # the vectors after it would add to it: take it back out
    us = [I, p_four(MX, d)]
    info, extra = C.probe(TAG, w, h, PRIV, us, 1)
    mv = info[MX]['mv'][BLOCK]
    fr = W.decode(TAG, w, h, PRIV, us)[0]
    T = fr[1][0][by:by + 8, bx:bx + 8].astype(int)
    hits = []
    v = mv[0] if AXIS == 'x' else mv[1]
    pos = (bx if AXIS == 'x' else by)
    for s in range(-48, 112):
        for f in range(4):
            a = read(base, s, by, f, 0, extra[0]) if AXIS == 'x' else read(base, bx, s, 0, f, extra[0])
            if np.array_equal(a, T):
                hits.append((s, f))
    print('V', V, 'mv', mv, 'plain position', pos + (v >> 2), 'frac', v & 3, 'rnd', extra[0], 'Windows reads at', hits[:6], flush=True)
