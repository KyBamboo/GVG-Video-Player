# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 7's DC scale by quantiser: for each quantiser 1-31 the output level of a flat 32x32 key frame whose first block
(luma, or the first chroma block) codes DC difference d, for several d. With a block of DC level D and scale s the
output should be (D s + 4) >> 3 (an exact inverse transform of the DC alone); the predictor at the picture's corner
is the level nearest 1024 / s. Prints each quantiser's outputs and the scale and predictor that explain them.

  python dc_scale.py      writes data/dc_scale.json
"""
import json, os
import w8lib as L, w7lab as K

DC = json.load(open(os.path.join(L.DATA, 'dc_codes.json')))
DS = (0, 1, 2, 3, -1, -2, -3, 10, -10, 40, -40)


def frame(q, kind, d):
    codes = {v: c for c, v in DC['%s0' % kind]['codes'].items()}
    code = codes[abs(d)] + ('' if d == 0 else ('0' if d > 0 else '1'))
    blocks = K.zero_blocks()
    blocks[0 if kind == 'luma' else 4] = (code, '')
    f, _ = K.i_frame(K.mb_bits([(0, blocks)] + [(0, K.zero_blocks())] * 3, 2), w=32, h=32, q=q, kbit=40,
                     slice_code=23)
    if f is None:
        return None
    p = f[0 if kind == 'luma' else 1]
    return int(p[0, 0]) if p.min() == p.max() else ('mixed', int(p.min()), int(p.max()))


def explain(outs):
    """Scales s (1-80) and predictors P giving out(d) = clip((P + d) s + 4 >> 3) for every d."""
    fits = []
    for s in range(1, 81):
        for P in range(0, 1025):
            if all(o == max(0, min(255, ((P + d) * s + 4) >> 3)) for d, o in outs.items()):
                fits.append((s, P))
    return fits


out = {}
for kind in ('luma', 'chroma'):
    out[kind] = {}
    for q in range(1, 32):
        outs = {d: frame(q, kind, d) for d in DS}
        if any(not isinstance(o, int) for o in outs.values()):
            print('%s q %2d: %s' % (kind, q, outs))
            continue
        fits = explain(outs)
        print('%s q %2d: outputs %s  -> scale, predictor %s' % (kind, q, [outs[d] for d in DS], fits[:4]))
        out[kind][q] = fits
json.dump(out, open(os.path.join(L.DATA, 'dc_scale.json'), 'w'))
