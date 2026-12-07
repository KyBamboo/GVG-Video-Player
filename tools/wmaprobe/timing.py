# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What Windows' decoder drops at a stream's start, and how it stamps its output (tools/wmaprobe).

Streams whose first frame is silent (no channel coded), the encoder's
priming frame (every channel coded, nothing in it), a frame with content, or
one coded channel with nothing in it; a marker block three frames later
shows how many frames the output starts after, and the output's first
timestamp (the input stamped 0) where it is placed.
Usage: timing.py
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmalib as w

FMT = w.Format(44100, 2, 128000)

if __name__ == '__main__':
    c = FMT.codes()
    F = FMT.frame_len
    nb = len(FMT.bands(0))
    coded = lambda chans, coef: {'size': 0, 'coded': chans, 'gain': 60, 'exps': [36] * nb, 'coef': coef,
                                 'coef2': coef}
    firsts = [('silent', {'size': 0}), ('priming (both coded, empty)', coded((1, 1), c.eob)),
              ('content', coded((1, 1), c.coef(0, 1) + c.eob)), ('one channel coded, empty', coded((1, 0), c.eob))]
    marker = coded((1, 0), c.coef(5, 1) + c.eob)
    for label, first in firsts:
        blocks = [first, {'size': 0}, {'size': 0}, marker, {'size': 0}]
        sfs = w.build(FMT, blocks, lead=False, tail=4)
        pcm, stamps = w.decode(FMT, sfs, times=[0, 10000000], stamps=True)
        found = [j for j in range(len(pcm) // F) if abs(w.coefs_at(pcm, j * F, F)[5] / FMT.unit(0) - 1) < 1e-3]
        dropped = 3 - found[0] if found else None
        print('first frame %-27s: %s frame(s) dropped; first output at %d samples' % (
            label, dropped, round(stamps[0][0] * FMT.rate / 1e7)))
