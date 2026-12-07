# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built interlaced frame B pictures (FCM 10) for the probes: anchors an I picture (ifp.py's reference) and a P
picture of chosen macroblocks, then a B picture. Windows' output order is I, B, P.

The B header as hypothesised (checked by ifb_survey.py): FCM 10, PTYPE 10, TFF, RFF, RNDCTRL, UVSAMP, PQINDEX
[HALFQP], BFRACTION, [MVRANGE], [DMVRANGE], DIRECTMB plane, SKIPMB plane, MBMODETAB (2), IMVTAB (2), ICBPTAB (3),
2MVBPTAB (2), 4MVBPTAB (2), [VOPDQUANT], [TTMBF], TRANSACFRM, TRANSDCTAB.
"""
import numpy as np
import ifp as F, ilab as I

ub = I.ub
BFRAC = {'1/2': '000', '1/3': '001', '2/3': '010', '1/4': '011', '3/4': '100'}

def b_header(pq=5, bfrac='1/2', direct='00000', skip='00000', intcomp=None, mbmodetab=0, mvtab=0, cbptab=0, bp2tab=0, bp4tab=None,
             ac='0', dc='0', rnd=0, tail=None):
    s = '10' + '10' + '00' + str(rnd) + '0' + I.pq_bits(pq) + BFRAC[bfrac]
    if intcomp is not None:
        s += intcomp
    s += direct + skip
    if tail is not None:
        return s + tail
    s += ub(mbmodetab, 2) + ub(mvtab, 2) + ub(cbptab, 3) + ub(bp2tab, 2) + (ub(bp4tab, 2) if bp4tab is not None else '') + ac + dc
    return s

def all_set():
    """A bit plane of all ones: inverted, by rows, every row 'nothing set'."""
    return '1' + '010' + '0' * F.MBH

def p_skipped():
    return F.p_header() + '1' * (F.MBW * F.MBH)

def decode(bbits, pbits=None, seed=1):
    p, ref_u, ref = F.setup(seed)
    units = [ref_u, I.unit(pbits if pbits is not None else p_skipped()), I.unit(bbits)]
    fr, fails = I.decode(p, units, F.W_, F.H_)
    return fr, ref
