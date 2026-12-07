# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Frames that repeat the one before, against Windows' decoder: empty and one-byte access units in Main profile, and in
Advanced profile the frame type that says so. How many frames come out, and what's in them.

  python skip_check.py
"""
import numpy as np
import wmvlib as W, compare_frames as C, check_streams as S

w, h = 176, 144
FR = S.pan(w, h, 8)

def run(tag, name, units, priv):
    a, _, fails, _ = W.decode(tag, w, h, priv, units)
    b, damaged = C.ours(tag, w, h, priv, units)
    same = [all(np.array_equal(a[i][c], b[i][c]) for c in range(3)) for i in range(min(len(a), len(b)))]
    print('%s %-26s units %d: Windows %d (failures %d), GVG %d (damaged %d), identical %d' % (
        tag, name, len(units), len(a), fails, len(b), damaged, sum(same)), flush=True)

for tag, nb in (('WMV3', 0), ('WMV3', 1), ('WVC1', 0), ('WVC1', 1)):
    props = [W.prop(S.BFRAMES, -1, nb)] if nb else []
    units, keys, times, priv = W.encode(tag, FR, w, h, kbps=800, props=props)
    print('B frames', nb, 'times', [t // 10000 for t in times[:8]])
    run(tag, 'as they are', units, priv)
    run(tag, 'an empty unit in the middle', units[:3] + [b''] + units[3:], priv)
    run(tag, 'a one-byte unit', units[:3] + [b'\x00'] + units[3:], priv)
    if tag == 'WVC1':
        # type 1111, then the fields before the rest: the frame's repeats (this encoder has them)
        run(tag, 'a skipped frame', units[:3] + [bytes([0b11110000])] + units[3:], priv)
