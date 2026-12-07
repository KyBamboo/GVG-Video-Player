# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Stream builders for probes (no side effects on import)."""
import numpy as np
import vlib as V, vcraft as C, vparse as P

C.LSP16_I_BITS = (8, 6, 7, 6, 7)

def pack_frames(t, descs, pad=None):
    """descs: frame dicts for vcraft.Writer.frame (+ 'lsp'). Pads to whole superframes with pad (or the last)."""
    w = C.Writer(t)
    descs = list(descs)
    while len(descs) % 3:
        descs.append(pad if pad is not None else descs[-1])
    sfs = [w.superframe(descs[k:k + 3]) for k in range(0, len(descs), 3)]
    return C.pack(t, sfs)

def silence(lsp, gain):
    return dict(type=0, lsp=lsp, gain=gain)

def hard(lsp, i1, g1, i2, g2):
    return dict(type=1, lsp=lsp, blocks=[dict(idx=i1, gain=g1), dict(idx=i2, gain=g2)])

def prng(frame_cntr, block_num, block_size):
    """Comfort-noise offset hypothesis."""
    x = (block_num * 1877 + frame_cntr) % 0xFFFF
    y = (x % 9) * 5 + 6
    z = ((x * 49995) // y) & 0xFFFF
    return z % (1000 - block_size)

def pack_residual(t, superframes):
    """superframes: list of (residual_fields [(value, bits)...], [3 frame dicts without lsp]); residual packets."""
    w = C.Writer(t)
    sfs = [w.superframe(frames, residual_lsp=fields) for fields, frames in superframes]
    return C.pack(t, sfs, residual=True)

def silence_nolsp(gain):
    return dict(type=0, gain=gain)
