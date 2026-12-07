# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""How Windows limits out-of-range samples: a key frame whose first luma block has only a DC (difference d, by
code or escape) at quantiser 31 gives one value v = ((49 + d) * 21 + 4) >> 3 everywhere in the block; its output
against v, for d over -255..255. Prints where the output stops being v clamped to 0-255.

  python clip_map.py      writes data/clip_map.json
"""
import json, os
import w8lib as L, w7lab as K, w7model as M

DC = json.load(open(os.path.join(L.DATA, 'dc_codes.json')))['luma0']
codes = {v: c for c, v in DC['codes'].items()}
q, s, p0 = 31, M.dc_scale(31), M.dc_pred0(31)
out = {}
for d in range(-255, 256):
    m = abs(d)
    code = codes[m] if m in codes else DC['escape'] + L.ub(m, 8)
    code += '' if d == 0 else ('0' if d > 0 else '1')
    blocks = K.zero_blocks()
    blocks[0] = (code, '')
    f, _ = K.i_frame(K.mb_bits([(0, blocks)] + [(0, K.zero_blocks())] * 3, 2), w=32, h=32, q=q, kbit=40,
                     slice_code=23)
    v = ((p0 + d) * s + 4) >> 3
    out[v] = None if f is None else int(f[0][0, 0])
prev = None
for v in sorted(out):
    o = out[v]
    clamp = max(0, min(255, v))
    state = 'clamp' if o == clamp else ('broken' if o is None else 'other')
    if state != prev:
        print('from v = %5d: %s (output %s)' % (v, state, o))
        prev = state
json.dump({str(k): v for k, v in out.items()}, open(os.path.join(L.DATA, 'clip_map.json'), 'w'))
others = [(v, o) for v, o in sorted(out.items()) if o is not None and o != max(0, min(255, v))]
print('values not clamped: %d, e.g. %s' % (len(others), others[:12]))
