# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built interlaced Advanced profile (WVC1) pictures for the probes: private data with INTERLACE = 1 and an entry
point of chosen flags, picture headers from named fields, and Windows' decoding of them.

The sequence header comes from Windows' encoder (vc1_interlace.encode at CODING 1): PULLDOWN 1, INTERLACE 1, one HRD
bucket. So every picture header carries TFF and RFF after its type, and UVSAMP after RNDCTRL.
"""
import functools
import numpy as np
import wmvlib as W, wmvlab as L, vc1_interlace as V
import ac_codes as A

ub = L.ub
to_bytes = L.to_bytes
ZL, ZC = A.ZL, A.ZC

def escape_bytes(b):
    out = bytearray()
    zeros = 0
    for x in b:
        if zeros >= 2 and x <= 3:
            out.append(3)
            zeros = 0
        out.append(x)
        zeros = zeros + 1 if x == 0 else 0
    return bytes(out)

@functools.lru_cache(maxsize=None)
def encoder_priv(w, h):
    fr = V.woven(w, h, 2)
    _u, _k, _t, p = V.encode(fr, w, h, 1000, coding=1)
    return p

def entry_bits(loop=0, fastuv=0, extmv=0, dquant=0, vstx=0, overlap=0, quant=0, refdist=1, extdmv=0, panscan=0,
               closed=1):
    s = '0' + str(closed) + str(panscan) + str(refdist) + str(loop) + str(fastuv) + str(extmv) + ub(dquant, 2)
    s += str(vstx) + str(overlap) + ub(quant, 2) + '11111111' + '0'
    if extmv:
        s += str(extdmv)
    return s + '0' + '0' + '1'

def priv(w=64, h=64, bframes=True, **entry):
    """Interlaced private data for a w x h sequence, the entry point's flags as given. Its first byte as Windows' encoder
    writes it with B frames (0x05) or without (0x07): without, Windows shows frames in the order they're decoded."""
    p = encoder_priv(w, h)
    at = p.index(bytes([0, 0, 1, 14]))
    return bytes([0x05 if bframes else 0x07]) + p[1:at + 4] + escape_bytes(to_bytes(entry_bits(**entry)))

def pq_bits(pqindex, half=0, quant=0, uniform=0):
    s = ub(pqindex, 5)
    if pqindex <= 8:
        s += str(half)
    if quant == 1:
        s += str(uniform)
    return s

PTYPE = {'P': '0', 'B': '10', 'I': '110', 'BI': '1110', 'skip': '1111'}

def frame_head(kind='I', rnd=0, uvsamp=0, tff=0, rff=0):
    """An interlaced frame picture's header up to its quantiser: FCM 10, the type, TFF, RFF, RNDCTRL, UVSAMP."""
    return '10' + PTYPE[kind] + str(tff) + str(rff) + str(rnd) + str(uvsamp)

def unit(bits, start=False):
    b = escape_bytes(to_bytes(bits + '1'))
    return (bytes([0, 0, 1, 13]) if start else b'') + b

def decode(p, units, w=64, h=64):
    fr, t, fails, size = W.decode('WVC1', w, h, p, units)
    return fr, fails

def zero(f):
    return f is None or (not f[0].any() and not f[1].any())
