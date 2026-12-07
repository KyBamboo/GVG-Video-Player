# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Silence gains re-measured through a resonant LPC (output far above 16-bit rounding): per index, the LS scale of
Windows' output against our synthesis with the current table, over many frames."""
import vdata
import json
import numpy as np
import vlib as V, vstreams as S, vours
t = V.vtypes()[2]
cands = [(88, 0, 0, 0), (101, 53, 0, 18), (0, 3, 4, 31), (146, 26, 4, 1)]
# the set with the largest synthesis gain
best = None
for L in cands:
    d = S.pack_frames(t, [S.silence(L, 100)] * 6)
    w = V.decode(t, d)
    r = np.sqrt((w[160:] ** 2).mean())
    print('L%s: rms at gain 100: %.1f' % (L, r))
    if best is None or r > best[0]:
        best = (r, L)
L = best[1]
print('using', L)
gs = json.load(open(vdata.path('gain_silence.json')))['gain']
for i, v in enumerate(gs):   # measure against the first table (src/wmavoice_tab.h holds the corrected one)
    vours.table(vours.GAIN_SILENCE, i, v)
scale = np.zeros(256)
for g0 in range(0, 256, 16):
    descs = []
    for g in range(g0, g0 + 16):
        descs += [S.silence(L, g)] * 4
    d = S.pack_frames(t, descs)
    w = V.decode(t, d)
    vours.raw(1); s = vours.ours_f(t, d); vours.raw(0)
    for k, g in enumerate(range(g0, g0 + 16)):
        sl = slice((4 * k + 1) * 160, (4 * k + 4) * 160)   # skip the first frame of each run (LPC interpolation from the last run)
        a, b = w[sl], s[sl]
        scale[g] = np.dot(a, b) / max(np.dot(b, b), 1e-12)
        rw = np.sqrt((a ** 2).mean())
        if g % 8 == 0 or g < 80:
            print('gain %3d: table %.6g, W rms %.2f, scale %.4f' % (g, gs[g], rw, scale[g]))
json.dump(dict(L=list(L), scale=scale.tolist()), open(vdata.path('gain_silence_rescale.json'), 'w'))
# the corrected table: the low indices scaled (normalized by the high ones, measured well before, which keep their
# values: there the scale is 1 to within this LSP set's own error, about 0.3%)
gs0 = np.array(json.load(open(vdata.path('gain_silence.json')))['gain'])
new = gs0.copy()
new[:64] = gs0[:64] * scale[:64] / np.median(scale[100:])
json.dump(dict(gain=new.tolist(), note='gain_silence.json rescaled per index (gain_silence_fix.py)'),
          open(vdata.path('gain_silence2.json'), 'w'))
print('wrote', vdata.path('gain_silence2.json'))
