# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writes src/wmavoice_tab.h from the measurements in data/ (Windows' decoder as a black box); --check compares
instead."""
import json, os, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
CHECK = '--check' in sys.argv
ARGS = [a for a in sys.argv[1:] if a != '--check']
OUT = ARGS[0] if ARGS else os.path.join(HERE, '..', '..', '..', 'src', 'wmavoice_tab.h')

def load(name):
    return json.load(open(os.path.join(HERE, 'data', name)))

def fmt_array(name, arr, fmtv, per_line=10, ctype='float'):
    arr = np.asarray(arr, dtype=float)
    dims = ''.join('[%d]' % n for n in arr.shape)
    def rows(a, ind):
        if a.ndim == 1:
            return [ind + ', '.join(fmtv % v for v in a[k:k + per_line]) + ',' for k in range(0, len(a), per_line)]
        out = []
        for sub in a:
            inner = rows(sub, ind + '    ')
            if sub.ndim == 1 and len(sub) <= per_line:
                out.append(ind + '{ ' + inner[0].strip()[:-1] + ' },')
            else:
                out += [ind + '{'] + inner + [ind + '},']
        return out
    return 'static WV_TABLE %s %s%s = {\n%s\n};\n' % (ctype, name, dims, '\n'.join(rows(arr, '    ')))

out = []
out.append('// SPDX-License-Identifier: MIT\n'
           '// Copyright (c) 2026 Kyle Tucker. See LICENSE.\n'
           '// wmavoice_tab.h - tables for wmavoice.c, measured from Windows\' WMA Voice\n'
           '// decoder as a black box and written by tools/wmaprobe/voice/tables.py.\n'
           '// Do not edit. LSFs are in radians; the comfort-noise sequence and the gains\n'
           '// are in output units (full scale 32768).\n'
           '#pragma once\n'
           '#ifndef WV_TABLE\n'
           '#define WV_TABLE const // writable in the probes\' build\n'
           '#endif\n')

# comfort-noise / hardcoded excitation sequence (scale: silence gain table below)
seq = np.array(load('seq_silence2.json')['s'])
out.append(fmt_array('wv_seq', seq, '%.2f'))
gs = np.array(load('gain_silence2.json')['gain'])
out.append(fmt_array('wv_gain_silence', gs, '%.6g', 8))
# hardcoded gains: ratios to index 40 times the absolute level of index 40 (chain-model fit)
gu = np.array(load('gain_universal.json')['ratio']) * 0.2553
out.append(fmt_array('wv_gain_hard', gu, '%.6g', 8))
# fixed-codebook log gains: cb = ln(gain after a predictor reset, output units) - (ln 32768 - 5.2409161640),
# measured through the synthesis-state readout (gains16_bg.json)
gr = np.array(load('gains16_bg.json')['g_reset'])
cb = np.log(np.maximum(gr, 1e-9)) - (np.log(32768) - 5.2409161640)
out.append(fmt_array('wv_fcb_cb', cb, '%.5f', 8))
# adaptive-codebook gains: two-decimal values (readout, gp_readout16.json)
gp = np.round(np.array(load('gp_readout16.json')['gp']), 2)
out.append(fmt_array('wv_acb_gain', gp, '%.2f', 8))

# 10 LSPs, independent: stage 0 includes the constant; stages 1-3 relative to entry 0
raw = load('lsp10i_s123_final.json')
D = {}
for s in (1, 2, 3):
    A = np.array(raw['b88_s%d' % s]); B = np.array(raw['b29_s%d' % s])
    D[s] = ((A - A[0]) + (B - B[0])) / 2
E0 = np.array(load('lsp10i_s0_final.json')['D0'])
out.append(fmt_array('wv_lsp10i_0', E0, '%.5f'))
for s in (1, 2, 3):
    out.append(fmt_array('wv_lsp10i_%d' % s, D[s], '%.5f'))
DEF = load('lsp_def_offset.json')
out.append(fmt_array('wv_lsp10_def', DEF['10'], '%.5f'))

# 10 LSPs, residual mode: interpolation coefficients per q mode, residual stages (20 dims: frame 1 | frame 2)
ip = np.zeros((2, 32, 2, 10))
for q in (0, 1):
    J = load('lsp10r_interp_q%d.json' % q)
    for j in range(32):
        ip[q, j, 0] = J[str(j)]['c0']
        ip[q, j, 1] = J[str(j)]['c1']
out.append(fmt_array('wv_lsp10r_ipol', ip, '%.4f'))
R = load('lsp10r_res.json')
sizes = (128, 64, 64)
for s in range(3):
    T = np.array([R[str(s)][str(v)] for v in range(sizes[s])])
    if s > 0:
        T = T - T[0]
    out.append(fmt_array('wv_lsp10r_%d' % s, T, '%.5f'))

# 16 LSPs, independent (global least-squares fit) and residual mode
G = load('lsp16i_global.json')
out.append(fmt_array('wv_lsp16i_0', G['E0'], '%.5f', 8))
for s in range(1, 5):
    out.append(fmt_array('wv_lsp16i_%d' % s, G['D'][str(s)], '%.5f', 8))
out.append(fmt_array('wv_lsp16_def', DEF['16'], '%.5f', 8))
ip = np.zeros((2, 32, 2, 16))
for q in (0, 1):
    J = load('lsp16r_interp_q%d.json' % q)
    for j in range(32):
        ip[q, j, 0] = J[str(j)]['c0']
        ip[q, j, 1] = J[str(j)]['c1']
out.append(fmt_array('wv_lsp16r_ipol', ip, '%.4f', 8))
R16 = load('lsp16r_res.json')
for s in range(3):
    T = np.array([R16[str(s)][str(v)] for v in range(128)])
    if s > 0:
        T = T - T[0]
    out.append(fmt_array('wv_lsp16r_%d' % s, T, '%.5f', 8))

# shaping filter: log10 magnitude per unit of (spectral range x 5/13) against the normalized log-spectral depth of the
# LPC (32 bins over [0, 1]); then per mode group (codec data bits 25-27: modes 0-4, 5, 6, 7) that times a scale, plus
# a fixed log10 magnitude per bin (65 over [0, pi]) and tilts sum_j (t0 + t1 range + t2 r1) cos(j w), j = 1-3, r1 the
# LPC's lag-1 correlation (shaping_mode_curves.py: mode_shape2.json)
out.append(fmt_array('wv_shape_curve', load('wiener_curve8k.json')['curve'], '%.5f', 8))
S2 = load('mode_shape2.json')
# (modes 0-4 keep the curve alone: a fitted fixed curve made Windows' real streams match worse)
out.append(fmt_array('wv_shape_scale', [1.0] + [S2[str(m)]['alpha'] for m in (5, 6, 7)], '%.5f', 8))
out.append(fmt_array('wv_shape_eq', [[0.0] * 65] + [S2[str(m)]['g'] for m in (5, 6, 7)], '%.5f', 8))
tilts = []
for m in (0, 5, 6, 7):
    tl = np.zeros(9)
    if m:
        t_ = np.array(S2[str(m)]['tilt']).reshape(-1)
        tl[:len(t_)] = t_
    tilts.append(tl)
out.append(fmt_array('wv_shape_tilt', np.array(tilts), '%.6f', 9))

# pitch interpolation filters (Gauss-Newton fits to synthesis readouts): the quarter-sample one (Hamming block
# pitches) c[k] at k / 4 samples, 8 taps a side; the eighth-sample one (asymmetric pitch) at k / 8, 9 a side, applied
# at a fraction of 0 too
out.append(fmt_array('wv_ipol2', load('ipol2_gn_8.json')['c'], '%.5f', 8))
out.append(fmt_array('wv_ipol1', load('ipol1_gn_9f0.json')['c'], '%.5f', 8))

text = '\n'.join(out)
if CHECK:
    same = os.path.exists(OUT) and open(OUT, newline='\n').read() == text
    print('%s: %s' % (OUT, 'the same' if same else 'DIFFERS'))
    sys.exit(0 if same else 1)
open(OUT, 'w', newline='\n').write(text)
print('wrote', OUT)
