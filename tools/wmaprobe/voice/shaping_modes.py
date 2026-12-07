# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Shaping filter per LSP set, for one encoder type and shaping mode: hardcoded streams at 40 well-spaced LSP sets, the
filter fitted from our synthesis to Windows' output (vwien.measure); data for the per-mode curves
(shaping_mode_curves.py).

  python shaping_modes.py MODE [TYPE]   MODE 0-7 (written into the codec data's bits 25-27), TYPE the index of the
                                        encoder's type (0: 8 kHz, 4: 16 kHz 12 kbit/s, 5: 16 kHz 16 kbit/s, 6: 22 kHz)

Writes data/wiener_data8k_m<MODE>.json for type 0 (10 LSPs), else data/wiener_data_t<TYPE>_m<MODE>.json."""
import vdata
import json, sys, struct
import numpy as np
import vlib as V, vparse as P, vwien, vtab, vtab16, vread

m = int(sys.argv[1])
ti = int(sys.argv[2]) if len(sys.argv) > 2 else 0
t0 = V.vtypes()[ti]
f0 = struct.unpack('<I', bytes(t0.codec_data[18:22]))[0]
cd = bytearray(t0.codec_data)
cd[18:22] = struct.pack('<I', (f0 & ~(7 << 25)) | (m << 25))
t = V.Made(t0, cd)
p = P.Fmt(t).lsps
rng = np.random.default_rng(5 + ti)
cands = []
D = vtab.lsp10i_tables() if p == 10 else None
while len(cands) < 40:
    if p == 10:
        v = (int(rng.integers(256)), int(rng.integers(64)), int(rng.integers(32)), int(rng.integers(32)))
        w = vtab.stabilize(vtab.lsp10i(v, D))
    else:
        v = (int(rng.integers(256)), int(rng.integers(64)), int(rng.integers(128)), int(rng.integers(64)),
             int(rng.integers(128)))
        w = vtab.stabilize(np.array(vtab16.lsp16i(v)))
    if np.diff(np.concatenate([[0], w, [np.pi]])).min() > (0.08 if p == 10 else 0.05):
        cands.append(v)
data = []
for L in cands:
    f, r, sig = vwien.measure(t, L, taps=64)
    a = vread.lpc_of(t, L, p, reps=3)
    data.append(dict(L=L, f=f.tolist(), a=a.tolist(), res=r, sig=sig))
name = 'wiener_data8k_m%d.json' % m if ti == 0 else 'wiener_data_t%d_m%d.json' % (ti, m)
json.dump(data, open(vdata.path(name), 'w'))
print('type %d mode %d: median residual/signal %.4f' % (ti, m, np.median([d['res'] / d['sig'] for d in data])))
