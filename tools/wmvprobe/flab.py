# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built interlaced field pairs (FCM 11) for the probes, on ilab.py's private data.

A unit holds a whole pair: the picture header and the first field, then 00 00 01 0C and the second field (from its
PQINDEX). The picture header as hypothesised (the survey, interlace_survey.md, read it up to the quantiser): FCM 11,
FPTYPE (3 bits: I/I, I/P, P/I, P/P, B/B, B/BI, BI/B, BI/BI), TFF, RFF, RNDCTRL, UVSAMP, [REFDIST (I and P pairs, with
REFDIST_FLAG)], [BFRACTION (B pairs)], then the first field's header from PQINDEX.
"""
import numpy as np
import ilab as I, ifp as F

ub = I.ub
FPTYPE = {'I/I': '000', 'I/P': '001', 'P/I': '010', 'P/P': '011', 'B/B': '100', 'B/BI': '101', 'BI/B': '110', 'BI/BI': '111'}
REFDIST = {0: '00', 1: '01', 2: '10', 3: '110', 4: '1110', 5: '11110'}

def pair_head(kind='I/I', tff=1, rff=0, rnd=0, uvsamp=0, refdist=0, bfrac=None):
    s = '11' + FPTYPE[kind] + str(tff) + str(rff) + str(rnd) + str(uvsamp)
    if kind in ('I/I', 'I/P', 'P/I', 'P/P') and refdist is not None:
        s += REFDIST[refdist]
    if bfrac is not None:
        s += bfrac
    return s

def unit(first, second):
    """A pair's unit: the header and first field's bits, the second field's after 00 00 01 0C."""
    return I.unit(first) + bytes([0, 0, 1, 12]) + I.unit(second)

def i_field(rng, mbw, mbh, pq=5, span=14, dcs=None):
    """An I field of flat blocks (random DC differences, no AC): its header from PQINDEX and its macroblocks. The header
    as hypothesised: PQINDEX [HALFQP], ACPRED plane, TRANSACFRM, TRANSACFRM2, TRANSDCTAB; a macroblock: CBPCY, ACPRED,
    the blocks' DCs."""
    s = I.pq_bits(pq, 0) + '00000' + '0' + '0' + '0'
    for k in range(mbw * mbh):
        s += '1' + '0'
        for b in range(6):
            s += F.dc_bits(F.LUMA if b < 4 else F.CHROMA, rng, span)
    return s
