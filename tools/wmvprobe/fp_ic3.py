# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Intensity compensation of a frame's own first field by its second (fp_ic2.py's copies): an I/I pair, then an I/P
pair whose P field (bottom) compensates the top reference, its own I field, and copies it; then a P/P pair copying the
I/P pair's top field (its first field from the same parity, its second from the other), and between them a B/B pair
whose first field copies the same. Each compared with that I field as shown, and through the table.

  python fp_ic3.py
"""
import numpy as np
import fp as P, fp_pred as FP, fb as FB, flab as FL, ilab as I, ifb as B
from fp_ic import observed, table
from fp_ic2 import copy_p, copy_b, names, T, B_INTRA, SEEDS, N

def run(bits, with_b):
    u0 = FL.unit(FL.pair_head('I/I') + P.ref_bits(SEEDS[0]), P.ref_bits(SEEDS[1]))
    u1 = FL.unit(FL.pair_head('I/P') + P.ref_bits(SEEDS[2]), copy_p(1, 0, (bits, ('T1', 'T2') if bits == '1' else ('T1',))) + '0' * 16)
    u2 = FL.unit(FL.pair_head('P/P') + copy_p(0, 1) + '0' * 16, copy_p(1, 0) + '0' * 16)
    units = [u0, u1, u2]
    if with_b:
        b1 = copy_b(0, 'same')
        b2 = FB.b_head(fwd='00000') + B_INTRA * N
        units.append(FL.unit(FL.pair_head('B/B', bfrac=B.BFRAC['1/2']) + b1 + '0' * 16, b2 + '0' * 16))
    fr, _ = I.decode(P.priv(), units, P.W_, P.H_)
    if len(fr) != len(units):
        return 'broken (%d frames)' % len(fr)
    # shown: u0, u1, [B], u2
    a1 = fr[1]
    a2 = fr[3] if with_b else fr[2]
    top = P.field_of(a1, 0)
    used = ['T1', 'T2'] if bits == '1' else ['T1']
    out = 'I/P shown: top %s vs I field as decoded alone?' % ('-',)
    # the I field as decoded with no P field after it
    ref = P.field_of(I.decode(P.priv(), [u0, FL.unit(FL.pair_head('I/I') + P.ref_bits(SEEDS[2]), P.ref_bits(SEEDS[2]))], P.W_, P.H_)[0][1], 0)
    out = 'I/P top shown: %s; its P field: %s; next P top: %s; its bottom: %s' % (
        names(ref, top, used), names(ref, P.field_of(a1, 1), used), names(ref, P.field_of(a2, 0), used),
        names(P.field_of(a2, 0), P.field_of(a2, 1), used))
    if with_b:
        out += '; B top (forward same): %s' % names(ref, P.field_of(fr[2], 0), used)
    return out

if __name__ == '__main__':
    for bits in ('00', '1'):
        for with_b in (False, True):
            print('INTCOMPFIELD', bits, 'B' if with_b else '-', '->', run(bits, with_b), flush=True)
