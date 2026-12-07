# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""How far the vector a B macroblock leaves for its neighbours may reach, the macroblock having gone the other way: the later
anchor's macroblock has a long vector, one or four, and the next macroblock takes its forward prediction alone. Its vector is
found by trying each horizontal quarter-pel position on the reference with the bicubic filters already measured.

  python col_limit.py [TAG]
"""
import sys
import numpy as np
import wmvlib as W, wmvlab as L, compare_frames as C, check_streams as S, fuzz as F

TAG = sys.argv[1] if len(sys.argv) > 1 else 'WMV3'
ADV = TAG == 'WVC1'
w, h = 320, 96
MBW, MBH = 20, 6
units, keys, times, priv = W.encode(TAG, S.pan(w, h, 2), w, h, kbps=8000, props=[W.prop(S.BFRAMES, -1, 1)])
if ADV:
    k = priv.index(bytes([0, 0, 1, 14])) + 4
    PRIV = priv[:k] + bytes([priv[k] & ~8]) + priv[k + 1:]
else:
    PRIV = bytes([priv[0], priv[1] & ~8]) + priv[2:]
CODES = F.MV_C[0]
LONG = CODES[('long', 0, 0)]
INTRA = CODES[('intra', 0, 0)]
CBP0 = F.CBP_P[0]
ZL, ZC = F.DC_C['luma0'][0], F.DC_C['chroma0'][0]
FRACS = {'1/2': ('000', 128), '1/3': ('001', 85), '2/3': ('010', 170), '1/4': ('011', 64), '3/4': ('100', 192)}

def wrap(bits):
    return F.escape_bytes(L.to_bytes(bits + '1')) if ADV else L.to_bytes(bits)

def row0(k, invert):
    return invert + '010' + '1' + ''.join('1' if j == k else '0' for j in range(MBW)) + '0' * (MBH - 1)

def head():
    return (('0' + '00' + '0') if ADV else (L.ub(1, 2) + '1')) + L.ub(5, 5) + '0' + '0'

TAIL = L.ub(0, 2) + L.ub(0, 2) + '1' + '00' + '0' + '0'

def p_one(k, dx, dy):
    return wrap(head() + '1' + row0(k, '1') + TAIL + LONG + L.ub(dx & 511, 9) + L.ub(dy & 255, 8) + '1' * 256)

def p_four(k, blocks):
    s = head() + '01' + row0(k, '0') + row0(k, '1') + TAIL + CBP0[60]
    intras = 0
    for b in blocks:
        if b is None:
            s += INTRA
            intras += 1
        else:
            s += LONG + L.ub(b[0] & 511, 9) + L.ub(b[1] & 255, 8)
    if intras:
        if (blocks[0] is None and (blocks[1] is None or blocks[2] is None)) or (blocks[3] is None and (blocks[1] is None or blocks[2] is None)):
            s += '0'
        for i in range(6):
            if i < 4 and blocks[i] is None:
                s += ZL
            elif i >= 4 and intras >= 3:
                s += ZC
    return wrap(s + '1' * 256)

def b_frame(k, frac):
    code, n = FRACS[frac]
    late = n >= 128
    fw, bk = ('10', '0') if late else ('0', '10')
    s = ('10' + '00' + '0') if ADV else (L.ub(2, 2) + '00')
    s += code + L.ub(5, 5) + '0' + '0' + '1' + '0' + '0000' + '0' + '0000' + TAIL
    for j in range(MBW * MBH):
        s += '0' + '1' + (bk if j == k else fw)
    return wrap(s)

TAPS = {1: (-4, 53, 18, -3), 2: (-1, 9, 9, -1), 3: (-3, 18, 53, -4)}

def find_x(fr, ref, mx, my=0):
    """Horizontal vectors (quarter pels) that give this macroblock's luma."""
    blk = fr[my * 16:my * 16 + 16, mx * 16:mx * 16 + 16].astype(int)
    out = []
    rows = ref[my * 16:my * 16 + 16].astype(int)
    pad = np.pad(rows, ((0, 0), (128, 128)), mode='edge')
    for v in range(-256, 257):
        xi, fx = (mx * 16 * 4 + v) >> 2, (mx * 16 * 4 + v) & 3
        x0 = xi + 128
        if x0 < 2 or x0 + 18 >= pad.shape[1]:
            continue
        if not fx:
            if np.array_equal(pad[:, x0:x0 + 16], blk):
                out.append(v)
            continue
        t = TAPS[fx]
        s = t[0] * pad[:, x0 - 1:x0 + 15] + t[1] * pad[:, x0:x0 + 16] + t[2] * pad[:, x0 + 1:x0 + 17] + t[3] * pad[:, x0 + 2:x0 + 18]
        sh, base = (4, 8) if fx == 2 else (6, 32)
        for rnd in (0, 1):
            if np.array_equal(np.clip((s + base - rnd) >> sh, 0, 255), blk):
                out.append(v)
                break
    return out

I = units[0]
base = W.decode(TAG, w, h, PRIV, [I])[0][0][0]
print('private', PRIV.hex()[:20])
which = sys.argv[2].split(',') if len(sys.argv) > 2 else ['1/2', '2/3', '1/3']
MXS = eval(sys.argv[3]) if len(sys.argv) > 3 else (1, 2, 3, 4, 5, 6, 8)
VS = eval(sys.argv[4]) if len(sys.argv) > 4 else (-240, -200, -160, -120, -80, -40)
for frac in which:
    n = FRACS[frac][1]
    for mx in MXS:
        out = []
        for V in VS:
            one = [I, p_one(mx, V, 0), b_frame(mx, frac), p_one(mx, 0, 0)]
            f1 = W.decode(TAG, w, h, PRIV, one)[0]
            # four vectors: block 1 intra, the rest give V through their differences (block 0 from nothing, the others predicted from it)
            info, _x = C.probe(TAG, w, h, PRIV, [I, p_four(mx, [(V, 0), None, (0, 0), (0, 0)])], 1)
            mv = info[mx]['mv']
            four = [I, p_four(mx, [(V, 0), None, (V - mv[2][0], -mv[2][1]), (V - mv[3][0], -mv[3][1])]), b_frame(mx, frac), p_one(mx, 0, 0)]
            f4 = W.decode(TAG, w, h, PRIV, four)[0]
            out.append('%d(%d): %s %s' % (V, (V * n + 128) >> 8, find_x(f1[1][0], base, mx + 1)[:2], find_x(f4[1][0], base, mx + 1)[:2]))
        print(frac, 'MB', mx, ' | '.join(out), flush=True)
