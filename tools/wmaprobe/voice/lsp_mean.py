# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""LSF mean offsets of flags bit 14 (10 and 16 LSPs), averaged over well-spaced sets."""
import vdata
import json
import numpy as np
import vlib as V, vparse as P, vcraft as C
import vlsp, vtab, vtab16
C.LSP16_I_BITS = (8, 6, 7, 6, 7)
t0 = V.vtypes()[0]
f = P.Fmt(t0)
out = {}
for p, extra in ((10, 0), (16, 0x1000)):
    if p == 10:
        sets = [(88, 5, 7, 9), (29, 40, 20, 3), (15, 60, 1, 30), (236, 10, 25, 14), (226, 33, 8, 22), (220, 50, 30, 5)]
    else:
        R = json.load(open(vdata.path('lsp16i_random.json')))
        cands = sorted(((np.diff(np.concatenate([[0], vtab16.model(tuple(s)), [np.pi]])).min(), tuple(s)) for s in R['sets'][:3000]), reverse=True)
        sets = [c[1] for c in cands[:6]]
    ws = []
    for nf in ((f.flags | extra) & ~(1 << 14), (f.flags | extra) | (1 << 14)):
        d2 = bytearray(t0.codec_data); d2[18:22] = nf.to_bytes(4, 'little')
        w, res = vlsp.measure(V.Made(t0, d2), sets, reps=4, shifts=(0, 7))
        ws.append(w)
    d = ws[1] - ws[0]
    print('%d LSPs: offset spread over sets %.1e' % (p, np.abs(d - d.mean(0)).max()))
    out[str(p)] = d.mean(0).tolist()
    print('   ', np.round(d.mean(0), 5).tolist())
json.dump(out, open(vdata.path('lsp_def_offset.json'), 'w'))
