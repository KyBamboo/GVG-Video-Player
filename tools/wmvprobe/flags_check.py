# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Features Windows' encoder leaves unused, tried by changing the sequence header of its streams where the frames' syntax
stays the same: both decoders then rebuild different pictures from the same bits, and must agree on them.

  python flags_check.py [TAG]
"""
import sys
import numpy as np
import wmvlib as W, compare_frames as C, check_streams as S, survey as Y

# Main profile's 32 bits: PROFILE 4, FRMRTQ 3, BITRTQ 5, LOOP, X8, MULTIRES, FASTTX, FASTUV, EXTMV, DQUANT 2, VSTX, TRANSTAB,
# OVERLAP, SYNC, RANGERED, MAXB 3, QUANT 2, FINTERP, RTM
MAIN = {'overlap': 22, 'fastuv': 16, 'quant2': (27, 2), 'quant3': (27, 3)}
# the entry point: 2 flags, PANSCAN, REFDIST, LOOP, FASTUV, EXTMV, DQUANT 2, VSTX, OVERLAP, QUANT 2
ENTRY = {'overlap': 10, 'fastuv': 5, 'quant2': (11, 2), 'quant3': (11, 3)}

def set_bits(b, spec):
    """Sets a bit (or a field of two) in bytes b."""
    v = int.from_bytes(b, 'big')
    n = len(b) * 8
    if isinstance(spec, tuple):
        at, val = spec
        v &= ~(3 << (n - at - 2))
        v |= val << (n - at - 2)
    else:
        v |= 1 << (n - spec - 1)
    return v.to_bytes(len(b), 'big')

def changed(tag, priv, name):
    if tag == 'WMV3':
        return set_bits(priv[:4], MAIN[name]) + priv[4:]
    k = priv.index(bytes([0, 0, 1, 14])) + 4
    return priv[:k] + set_bits(priv[k:k + 2], ENTRY[name]) + priv[k + 2:]

def run(tag, kind, w, h, n, kbps, nb, name):
    frames = Y.CONTENT[kind](w, h, n)
    props = [W.prop(S.BFRAMES, -1, nb)] if nb else []
    units, keys, times, priv = W.encode(tag, frames, w, h, kbps=kbps, props=props)
    p2 = changed(tag, priv, name) if name else priv
    a, _, fails, _ = W.decode(tag, w, h, p2, units)
    b, damaged = C.ours(tag, w, h, p2, units)
    same = [all(np.array_equal(a[i][c], b[i][c]) for c in range(3)) for i in range(min(len(a), len(b)))]
    msg = ''
    if False in same:
        f = same.index(False)
        ms = C.diff_mbs(a[f], b[f], w, h)
        msg = 'first bad %d: %d MBs, %d luma, %d chroma, max %d, e.g. %s' % (f, len(ms), sum(m[2] for m in ms), sum(m[3] for m in ms), max(m[4] for m in ms), ms[0][:2])
    print('%s %-8s %s %dx%d %d kbps B %d: Windows %d (fails %d), GVG %d (damaged %d), identical %d %s' % (tag, name, kind, w, h, kbps, nb, len(a), fails, len(b), damaged, sum(same), msg), flush=True)

if __name__ == '__main__':
    tags = [a for a in sys.argv[1:] if not a.startswith('-')] or ['WMV3', 'WVC1']
    for tag in tags:
        for name in ('overlap', 'fastuv', 'quant2', 'quant3'):
            run(tag, 'pan', 176, 144, 12, 300, 0, name)
            run(tag, 'pan', 176, 144, 12, 2000, 1, name)
            run(tag, 'flash', 176, 144, 16, 150, 1, name)
