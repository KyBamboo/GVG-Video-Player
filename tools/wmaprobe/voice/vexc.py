# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Excitation check: streams of [pulse frame][silence frame] pairs; the silence frames' output depends only on the
synthesis (no postfilter) -> SNR of ours vs Windows there."""
import numpy as np
import vlib as V, vstreams as S, vparse as P, vcraft as C, vours
C.LSP16_I_BITS = (8, 6, 7, 6, 7)

def random_frame(rng, fmt, L, ftype, gain_range=(0, 128), pitch=None, bp=None):
    nb, acb, fcb, dbl = P.TYPES[ftype]
    ob = 5 - (nb.bit_length() - 1)
    fr = dict(type=ftype, lsp=L)
    if acb == 'asym':
        fr['pitch'] = int(rng.integers(1 << fmt.pitch_bits)) if pitch is None else pitch
    blocks = []
    for b in range(nb):
        d_ = dict(gain=int(rng.integers(*gain_range)))
        if fcb == 'exc':
            d_['pulses'] = [(int(rng.integers(2)), int(rng.integers(1 << ob)), int(rng.integers(1 << ob))) for k in range(5)]
        if acb == 'hamming':
            if b == 0:
                d_['bpitch'] = int(rng.integers(fmt.brange)) if bp is None else bp
            else:
                d_['bpitch_delta'] = int(rng.integers(1 << fmt.dbits))
        blocks.append(d_)
    fr['blocks'] = blocks
    return fr

def check(t, frames, L, label, sil_gain=180):
    descs = []
    for fr in frames:
        descs += [fr, S.silence(L, sil_gain)]
    data = S.pack_frames(t, descs, pad=S.silence(L, sil_gain))
    w = V.decode(t, data)
    o = vours.ours(t, data)[0]
    sn = []
    for k in range(len(frames)):
        a_, b_ = w[(2 * k + 1) * 160:(2 * k + 2) * 160], o[(2 * k + 1) * 160:(2 * k + 2) * 160]
        sn.append(vours.snr(a_, b_))
    print('%-40s silence-frame SNR: median %.1f min %.1f' % (label, np.median(sn), min(sn)))
    return sn
