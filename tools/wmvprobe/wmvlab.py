# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built WMV3 frames for the probes: a sequence header (the private data) and frame headers from named fields,
bit strings for the rest, and block averages of what Windows' decoder makes of them."""
import numpy as np
import wmvlib as W

def to_bytes(bits, pad='0'):
    """A bit string as bytes (padded to a whole byte)."""
    bits = bits + pad * (-len(bits) % 8)
    return int(bits, 2).to_bytes(len(bits) // 8, 'big') if bits else b''

def ub(v, n):
    return format(v, '0%db' % n) if n else ''

def seq(profile=4, frmrtq=7, bitrtq=7, loop=0, x8=0, multires=0, fasttx=1, fastuv=0, extmv=0, dquant=0, vstx=0, transtab=0,
        overlap=0, sync=0, rangered=0, maxb=0, quant=0, finterp=0, rtm=1):
    """The sequence header bits, as the encoder's private data holds them (with its fifth byte)."""
    s = ub(profile, 4) + ub(frmrtq, 3) + ub(bitrtq, 5) + ub(loop, 1) + ub(x8, 1) + ub(multires, 1) + ub(fasttx, 1)
    s += ub(fastuv, 1) + ub(extmv, 1) + ub(dquant, 2) + ub(vstx, 1) + ub(transtab, 1) + ub(overlap, 1) + ub(sync, 1)
    s += ub(rangered, 1) + ub(maxb, 3) + ub(quant, 2) + ub(finterp, 1) + ub(rtm, 1)
    return to_bytes(s) + b'\x20'

def i_header(pq=5, half=0, ac=0, ac2=0, dctab=0, count=0, bf=0, maxb=0, pquantizer=None):
    """An I frame's header: frame count, type, buffer fullness, quantiser index, half step, the table selectors."""
    s = ub(count, 2) + ('01' if maxb else '0') + ub(bf, 7) + ub(pq, 5)
    if pq <= 8:
        s += ub(half, 1)
    if pquantizer is not None:
        s += ub(pquantizer, 1)
    s += ['0', '10', '11'][ac] + ['0', '10', '11'][ac2] + ub(dctab, 1)
    return s

def decode(priv, units, w=32, h=32):
    fr, t, fails, size = W.decode('WMV3', w, h, priv, units)
    return fr, fails

def i_frame(mb_bits, w=32, h=32, priv=None, pad='0', **hdr):
    """Windows' decoding of one I frame with these macroblock bits: (y, u, v) or None, failures."""
    p = priv if priv is not None else seq()
    fr, fails = decode(p, [to_bytes(i_header(**hdr) + mb_bits, pad)], w, h)
    return (fr[0] if fr else None), fails

def blocks(plane, size=8):
    """The rounded mean of each size x size block of a plane, and whether each block is flat."""
    h, w = plane.shape
    m = np.zeros((h // size, w // size), dtype=int)
    f = np.zeros_like(m, dtype=bool)
    for y in range(h // size):
        for x in range(w // size):
            b = plane[y * size:(y + 1) * size, x * size:(x + 1) * size]
            m[y, x] = int(round(float(b.mean())))
            f[y, x] = b.min() == b.max()
    return m, f
