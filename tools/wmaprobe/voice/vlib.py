# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The WMA Voice probes' shared parts (Windows' encoder and decoder through the oracle)."""
import ctypes, os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import numpy as np
import wmaprolib as w, wmalllib as L

def vtypes():
    out = []
    for rate in (8000, 11025, 16000, 22050):
        for q in L.qtypes(0x00a, rate, 1, 16, 4, -1):
            if q.tag == 0x00a and q.rate == rate:
                out.append(q)
    return out

def encode(t, x):
    """x: (n, 1) ints. Returns (packets as bytes, stamps)."""
    return L.encode(t, x)

class Made:
    """A Voice type with codec data changed (the rest as t)."""
    def __init__(self, t, codec_data):
        self.__dict__.update(t.__dict__)
        self.codec_data = bytes(codec_data)

def decode(t, data, per=1):
    count = len(data) // t.block_align
    cap = count * 8192 + 65536
    out = (ctypes.c_float * cap)()
    st = (ctypes.c_int64 * (2 * 65536))()
    ns = ctypes.c_int()
    n = w.oracle().wo_decode_ex(t.tag, t.codec_data, len(t.codec_data), t.rate, t.channels, t.bits, 0, t.avg_bytes,
                                t.block_align, data, count, per, None, out, cap, st, 65536, ctypes.byref(ns))
    if n < 0:
        raise RuntimeError('the decoder refused the stream (%d)' % n)
    return np.frombuffer(out, dtype=np.float32, count=n).astype(np.float64) * 32768

def bits(b):
    return ''.join(format(x, '08b') for x in b)

def speechlike(rate, seconds, seed=1):
    """A voiced, vowel-like test signal with pauses (pitch gliding 100-220 Hz, formants)."""
    rng = np.random.default_rng(seed)
    n = int(rate * seconds)
    t = np.arange(n) / rate
    f0 = 140 + 60 * np.sin(2 * np.pi * 0.7 * t)
    ph = 2 * np.pi * np.cumsum(f0) / rate
    src = np.zeros(n)
    for h in range(1, 30):
        src += np.sin(h * ph) / h * (h * f0 < rate / 2)
    # crude formant filter: three resonators
    y = src
    for fc, bw in ((700, 130), (1200, 150), (2600, 250)):
        r = np.exp(-np.pi * bw / rate)
        a1, a2 = -2 * r * np.cos(2 * np.pi * fc / rate), r * r
        out = np.zeros(n)
        y1 = y2 = 0.0
        for i in range(n):
            v = (1 - r) * y[i] - a1 * y1 - a2 * y2
            out[i] = v
            y2, y1 = y1, v
        y = out
    env = (np.sin(2 * np.pi * 0.9 * t) > -0.3).astype(float)
    y = y * env + 0.002 * rng.standard_normal(n)
    y = y / np.abs(y).max() * 12000
    return np.round(y).astype(np.int64).reshape(-1, 1)
