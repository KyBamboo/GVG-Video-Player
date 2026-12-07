# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Overlap smoothing against Windows' decoder: Main profile streams with the sequence header's overlap flag set and, for a
look at the smoothing alone, the loop filter off. Frames' quantisers are forced high enough for it to act.

  python overlap_check.py
"""
import sys
import numpy as np
import wmvlib as W, compare_frames as C, check_streams as S, flags_check as F

def set_flags(priv, overlap=True, noloop=False):
    p = bytearray(priv)
    if overlap:
        p[:4] = F.set_bits(bytes(p[:4]), F.MAIN['overlap'])
    if noloop:
        p[1] &= ~8
    return bytes(p)

def run(name, w, h, n, kbps, props, noloop):
    frames = S.pan(w, h, n)
    units, keys, times, priv = W.encode('WMV3', frames, w, h, kbps=kbps, props=[W.prop(k, -1, v) for k, v in props])
    p2 = set_flags(priv, True, noloop)
    a, _, fails, _ = W.decode('WMV3', w, h, p2, units)
    b, damaged = C.ours('WMV3', w, h, p2, units)
    same = [all(np.array_equal(a[i][c], b[i][c]) for c in range(3)) for i in range(min(len(a), len(b)))]
    pq = []
    for u in units[:10]:
        bits = ''.join('{:08b}'.format(x) for x in u[:4])
        pq.append(int(bits[3:8], 2) if bits[2] == '1' else int(bits[10:15], 2))
    msg = ''
    if False in same:
        f = same.index(False)
        ms = C.diff_mbs(a[f], b[f], w, h)
        msg = 'first bad %d: %d MBs, %d luma, %d chroma, max %d, e.g. %s' % (f, len(ms), sum(m[2] for m in ms), sum(m[3] for m in ms), max(m[4] for m in ms), [tuple(int(v) for v in m[:2]) for m in ms[:3]])
    print('%-8s noloop %d: PQINDEX %s %s damaged %d; %s' % (name, noloop, pq, ''.join('1' if x else '0' for x in same), damaged, msg), flush=True)

if __name__ == '__main__':
    for noloop in (True, False):
        run('I only', 176, 144, 8, 60, [(S.GOP, 1)], noloop)
        run('I only', 320, 240, 6, 150, [(S.GOP, 1)], noloop)
        run('with P', 176, 144, 16, 80, [], noloop)
        run('with B', 176, 144, 16, 80, [(S.BFRAMES, 1)], noloop)
