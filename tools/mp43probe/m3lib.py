# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Shared parts of the Microsoft MPEG-4 v3 (DivX 3, MP43) probes: Windows' decoder (its "Mpeg43 Decoder MFT", through
build/wmvoracle.dll), the picture headers as found, and the WMV 7 models of tools/wmv8probe (the macroblock layer
the two formats are thought to share), which the scripts here put to Windows' MPEG-4 v3 decoder.

Windows' MPEG-4 v3 decoder gives pictures only for samples marked as clean points (MFSampleExtension_CleanPoint),
and only as packed 4:2:2 (YUY2): wmvoracle.c turns that into I420 from each row pair's first chroma row and counts
the pairs whose second row differs (wv_yuy2_rows_differ)."""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'wmv8probe'))
import w8lib as L  # noqa: E402

W = L.W
CLEAN = '9cdf01d8-a0f0-43ba-b077-eaa06cbd728a'
C012 = ['0', '10', '11']


def decode(units, w, h):
    """Windows' decoding of MP43 frames: (list of (y, u, v), failures, chroma row pairs that weren't copies)."""
    W.set_attrs(W.DEC_SAMPLE, [(CLEAN, 1)])
    try:
        fr, fails = L.decode('MP43', w, h, b'', units)
    finally:
        W.set_attrs(W.DEC_SAMPLE)
    return fr, fails, W.oracle().wv_yuy2_rows_differ()


def i_header(q=4, slice_code=23, rl_chroma=0, rl=0, dc=0):
    """A key frame's header: type 00, quantiser (5), slice code (5), chroma then luma coefficient table selectors
    (0, 10, 11), DC table selector (1)."""
    return '00' + L.ub(q, 5) + L.ub(slice_code, 5) + C012[rl_chroma] + C012[rl] + L.ub(dc, 1)


def p_header(q=4, skip=1, rl=0, dc=0, mv=0):
    """A predicted frame's header: type 01, quantiser (5), skip codes in use (1), coefficient table selector, DC table
    selector (1), vector table selector (1)."""
    return '01' + L.ub(q, 5) + L.ub(skip, 1) + C012[rl] + L.ub(dc, 1) + L.ub(mv, 1)


def trailer(flip, fps=25, kbit=600):
    """What a key frame may end with after its macroblocks (trailer.py): frame rate (5), bit rate (11), rounding flag;
    read by Windows only when 17 bits or more are left, which these 17 always make so."""
    return L.ub(fps, 5) + L.ub(kbit, 11) + L.ub(1 if flip else 0, 1)
