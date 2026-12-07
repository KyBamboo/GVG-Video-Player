# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Shared parts of the WMV 7 and 8 probes (WMV1, WMV2): Windows' encoders and decoder through build/wmvoracle.dll
(tools/wmvprobe/wmvoracle.c, via its wmvlib.py), bit strings, and frames by blocks."""
import os, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(os.path.dirname(HERE), 'wmvprobe'))  # last: our modules of the same names win
import wmvlib as W  # noqa: E402

DATA = os.path.join(HERE, 'data')


def bits_of(data):
    """Bytes as a bit string."""
    return ''.join(format(b, '08b') for b in data)


def to_bytes(bits, pad='0'):
    """A bit string as bytes (padded to a whole byte)."""
    bits = bits + pad * (-len(bits) % 8)
    return int(bits, 2).to_bytes(len(bits) // 8, 'big') if bits else b''


def ub(v, n):
    return format(v, '0%db' % n) if n else ''


class Reader:
    """Reads fields from a bit string."""

    def __init__(self, bits):
        self.bits, self.pos = bits, 0

    def u(self, n):
        v = int(self.bits[self.pos:self.pos + n] or '0', 2)
        self.pos += n
        return v

    def peek(self, n):
        return self.bits[self.pos:self.pos + n]


def encode(tag, frames, w, h, kbps=300, fps=(30, 1), props=()):
    return W.encode(tag, frames, w, h, kbps, fps, props)


def decode(tag, w, h, priv, units):
    """Windows' decoder: (list of (y, u, v) arrays, failures)."""
    fr, t, fails, size = W.decode(tag, w, h, priv, units)
    return fr, fails


def flat(w, h, y=128, u=128, v=128, n=1):
    """n I420 frames of one colour."""
    cw, ch = (w + 1) // 2, (h + 1) // 2
    return (bytes([y]) * (w * h) + bytes([u]) * (cw * ch) + bytes([v]) * (cw * ch)) * n


def ramp(w, h, n=1, seed=1):
    return W.ramp(w, h, n, seed)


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
