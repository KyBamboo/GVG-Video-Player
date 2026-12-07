# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Shared parts of the Microsoft MPEG-4 v1 and v2 probes (MPG4, MP42): Windows' decoder (its "Mpeg4 Decoder MFT",
mpg4decd.dll, through build/wmvoracle.dll) and bit strings."""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'wmv8probe'))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'mp43probe'))
import w8lib as L  # noqa: E402

W = L.W
CLEAN = '9cdf01d8-a0f0-43ba-b077-eaa06cbd728a'
ub, to_bytes = L.ub, L.to_bytes


def decode(units, w, h, tag='MP42', clean=True):
    """Windows' decoding of frames: (list of (y, u, v), failures, chroma row pairs that weren't copies)."""
    W.set_attrs(W.DEC_SAMPLE, [(CLEAN, 1)] if clean else [])
    try:
        fr, fails = L.decode(tag, w, h, b'', [u if isinstance(u, bytes) else to_bytes(u) for u in units])
    finally:
        W.set_attrs(W.DEC_SAMPLE)
    return fr, fails, W.oracle().wv_yuy2_rows_differ()
