# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The two pitch interpolation filters, by Gauss-Newton on synthesis readouts (8 kHz, 10 LSPs).

  python pitch_filters.py quarter [ITERATIONS]   the Hamming block pitch's (quarter samples, 8 taps a side)
  python pitch_filters.py eighth [ITERATIONS]    the asymmetric pitch's (eighth samples, 9 taps a side)

Streams of groups [hardcoded frame, pulse frame(s) at fractional pitches, silence frame]: a silence frame's output is
a pure synthesis from the state the frames before left, so it depends on the pitch filter through their excitation
and nothing else of the postfilter. Our decoder (with its synthesis output, raw) is fitted to Windows' output over
the silence frames: each step measures the Jacobian by finite differences of the filter's taps (float output) and
solves the least squares. The quarter-sample filter is used at fractions 1-3 only (a whole-sample pitch copies);
the eighth-sample one at every fraction, 0 included (at 0 it is a mild low-pass, not a copy). Starts from the table
in our decoder; writes data/ipol2_gn_8.json or data/ipol1_gn_9f0.json (tables.py makes them wv_ipol2, wv_ipol1)."""
import vdata
import json, sys
import numpy as np
import vlib as V, vstreams as S, vparse as P, vours, vexc

kind = sys.argv[1] if len(sys.argv) > 1 else 'quarter'
iters = int(sys.argv[2]) if len(sys.argv) > 2 else 6
t = V.vtypes()[0]
fmt = P.Fmt(t)
rng = np.random.default_rng(7 if kind == 'quarter' else 8)
sets = [(88, 0, 0, 0), (29, 40, 20, 3), (236, 10, 25, 14)]
descs, sil = [], []
for g in range(120 if kind == 'eighth' else 90):
    L = sets[g % 3]
    descs.append(S.hard(L, int(rng.integers(256)), 50, int(rng.integers(256)), 50))
    if kind == 'quarter':
        ft = [11, 14, 8][g % 3 if g % 2 else 1]
        fr = vexc.random_frame(rng, fmt, L, ft, gain_range=(55, 70), bp=int(rng.integers(0, 60)))  # quarter, half
        for b in fr['blocks'][1:]:
            b['bpitch_delta'] = int(rng.integers(fmt.dhr - 3, fmt.dhr + 4))
        descs.append(fr)
    else:  # two asymmetric frames: the second's pitch glides from the first's
        ft = [5, 3, 6, 4, 7][g % 5]
        p1 = int(rng.integers(0, 100))
        p2 = int(np.clip(p1 + rng.integers(-4, 5), 0, (1 << fmt.pitch_bits) - 1))
        descs.append(vexc.random_frame(rng, fmt, L, ft, gain_range=(55, 70), pitch=p1))
        descs.append(vexc.random_frame(rng, fmt, L, ft, gain_range=(55, 70), pitch=p2))
    sil.append(len(descs))
    descs.append(S.silence(L, 180))
data = S.pack_frames(t, descs)
sel = np.concatenate([np.arange(i * 160, i * 160 + 160) for i in sil])
yw = V.decode(t, data)[sel]

which = vours.IPOL2 if kind == 'quarter' else vours.IPOL1
c = vours.get_table(which)
prec = 4 if kind == 'quarter' else 8
free = [k for k in range(len(c) - 1) if k % prec] if kind == 'quarter' else list(range(len(c)))

def run(c):
    for k, v in enumerate(c):
        vours.table(which, k, v)
    vours.raw(1)
    y = vours.ours_f(t, data)[sel]
    vours.raw(0)
    return y

def snr(r):
    return 10 * np.log10((yw ** 2).sum() / (r ** 2).sum())

for it in range(iters):
    y0 = run(c)
    print('step %d: readout SNR %.2f dB' % (it, snr(yw - y0)), flush=True)
    J = np.zeros((len(yw), len(free)))
    for j, k in enumerate(free):
        c2 = c.copy()
        c2[k] += 1e-3
        J[:, j] = (run(c2) - y0) / 1e-3
    dc, *_ = np.linalg.lstsq(J, yw - y0, rcond=None)
    c[free] += dc
    if np.abs(dc).max() < 1e-4:
        break
print('final readout SNR %.2f dB' % snr(yw - run(c)))
name = 'ipol2_gn_8.json' if kind == 'quarter' else 'ipol1_gn_9f0.json'
json.dump(dict(len=8 if kind == 'quarter' else 9, c=c.tolist()), open(vdata.path(name), 'w'))
print('wrote', vdata.path(name), np.round(c[:12], 4).tolist())
