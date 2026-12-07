# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""A model encoder for MPEG-4 Part 2 intra frames: from the levels each block should end up with, it writes
the bits (DC and AC prediction taken off, the scan prediction implies) and works out the picture a decoder
following the hypotheses should give (exact IDCT).

Hypotheses (each checked by intra_check.py against Windows):
- DC: predicted from the left or above block by the gradient rule on their DC coefficients F (1024 outside, or
  for a block not intra), as F // dc_scaler of the current block (// rounding halves away from zero).
- AC (ac_pred_flag): the first column from the left block, or the first row from the block above (whichever the
  DC came from), as level * its quant // this quant; 0 from outside. The block's levels are what was coded plus that.
- Scan: zigzag; with ac_pred_flag, the column-first order when predicting from the left, row-first from above.
- H.263 dequantisation; DC F = level * dc_scaler; coefficients clipped to [-2048, 2047]."""
import json, os
import numpy as np
import ifr, vlc
from mp4vlib import Bits, Vol, vos_vo_vol, vop_header, video_packet, Parts, DC_MARKER

HERE = os.path.dirname(os.path.abspath(__file__))
SCANS = json.load(open(os.path.join(HERE, 'data', 'ac_scans.json')))
ZIGZAG = ifr.ZIGZAG
LUMA = ['011', '11', '10', '010', '001', '0001', '00001', '000001', '0000001', '00000001', '000000001',
        '0000000001', '00000000001']
CHROMA = ['11', '10', '01', '001', '0001', '00001', '000001', '0000001', '00000001', '000000001', '0000000001',
          '00000000001', '000000000001']
MCBPC_I = {(3, 0): '1', (3, 1): '001', (3, 2): '010', (3, 3): '011',
           (4, 0): '0001', (4, 1): '000001', (4, 2): '000010', (4, 3): '000011'}
CBPY = {0: '0011', 1: '00101', 2: '00100', 3: '1001', 4: '00011', 5: '0111', 6: '000010', 7: '1011', 8: '00010',
        9: '000011', 10: '0101', 11: '1010', 12: '0100', 13: '1000', 14: '0110', 15: '11'}
DQUANT = {-1: '00', -2: '01', 1: '10', 2: '11'}
ALT_V = None  # the alternate vertical scan: a hypothesis (il_check.py): the column-first one AC prediction uses
DC_THR = [32, 13, 15, 17, 19, 21, 23, 0]  # intra_dc_vlc_thr: the quant from which the DC goes with the AC (dcthr_check)


def div_round(a, b):
    """a // b rounded to nearest, halves away from zero."""
    q = (abs(a) + b // 2) // b
    return q if a >= 0 else -q


def dc_scaler(qp, chroma):
    return ifr.dc_scaler(qp, chroma)


def put_dc(b, diff, chroma):
    size = abs(diff).bit_length()
    b.code((CHROMA if chroma else LUMA)[size])
    if size:
        b.put(diff if diff > 0 else diff + (1 << size) - 1, size)
        if size > 8:
            b.put(1, 1)


def dequant_h263(L, qp):
    if L == 0:
        return 0
    m = qp * (2 * abs(L) + 1) - (0 if qp % 2 else 1)
    return m if L > 0 else -m


def dequant_block(L, qp, intra, mpeg=None, dc=None):
    """64 levels (raster) to coefficients: H.263, or with mpeg = (intra matrix, inter matrix) MPEG quantisation
    (intra 2 L W Q / 16, inter (2 L + sign) W Q / 16, toward 0) with mismatch control. dc: the intra DC F."""
    if mpeg is None:
        F = np.array([dequant_h263(int(x), qp) for x in L], dtype=np.int64)
    else:
        W = mpeg[0] if intra else mpeg[1]
        F = np.zeros(64, np.int64)
        for i in range(64):
            l = int(L[i])
            if l:
                a = (2 * abs(l) + (0 if intra else 1)) * W[i] * qp // 16
                F[i] = a if l > 0 else -a
    if dc is not None:
        F[0] = dc
    F = np.clip(F, -2048, 2047)
    if mpeg is not None and F.sum() % 2 == 0:
        F[63] += -1 if F[63] % 2 else 1
    return F.astype(float)


class IFrame:
    """mbs[my][mx] = dict(qp=, ac_pred=, blocks=[6 arrays of 64 levels in raster order (8 v + u)])."""

    def __init__(self, vol, mbs, qp0):
        self.v, self.mbs, self.qp0 = vol, mbs, qp0

    def encode(self, b=None):
        v, mbs = self.v, self.mbs
        mh, mw = len(mbs), len(mbs[0])
        T = vlc.table(True, v.data_partitioned and v.reversible)
        b = vos_vo_vol(v) if b is None else b
        # data partitioning: the mcbpc, dquant and DC differences in the first part, ac_pred_flag and cbpy in the
        # second, the coefficients in the third
        parts = Parts(DC_MARKER) if v.data_partitioned else None
        w = (lambda k: parts.p[k]) if parts else (lambda k: b)
        dc_thr = getattr(self, 'dc_thr', 0)
        alt, alt_mode = getattr(self, 'alt_scan', 0), getattr(self, 'alt_mode', 'all')
        vop_header(v, 'I', getattr(self, 'time', 0), self.qp0, dc_thr=dc_thr, b=b, alt_scan=alt,
                   top_first=getattr(self, 'top_first', 0))
        # per plane block grid: the final levels, F of the DC, qp
        grids = [{}, {}, {}]
        pic = [np.zeros((v.h, v.w)), np.zeros((v.h // 2, v.w // 2)), np.zeros((v.h // 2, v.w // 2))]
        qp_prev = self.qp0
        packets, pkt = getattr(self, 'packets', {}), 0
        for my in range(mh):
            for mx in range(mw):
                mb = mbs[my][mx]
                qp = mb['qp']
                if my * mw + mx in packets:  # a video packet: its quant_scale is this macroblock's
                    if parts:
                        parts.flush(b)
                    video_packet(b, v, 'I', my * mw + mx, mw * mh, qp, hec=packets[my * mw + mx], time=getattr(self, 'time', 0),
                                 dc_thr=dc_thr)
                    qp_prev = qp
                    pkt += 1
                dq = qp - qp_prev
                assert dq == 0 or dq in DQUANT
                with_ac = qp_prev >= DC_THR[dc_thr]  # the quant before this macroblock's dquant
                qp_prev = qp
                coded = []
                bits_blocks = []
                for k in range(6):
                    p, by, bx = (0, 2 * my + k // 2, 2 * mx + k % 2) if k < 4 else (k - 3, my, mx)
                    chroma = k >= 4
                    L = np.array(mb['blocks'][k], dtype=int)
                    g = grids[p]
                    A, B, C = (x if x and x['pkt'] == pkt else None for x in (g.get((by, bx - 1)), g.get((by - 1, bx - 1)), g.get((by - 1, bx))))
                    fa, fb, fc = (A['F0'] if A else 1024), (B['F0'] if B else 1024), (C['F0'] if C else 1024)
                    from_above = abs(fa - fb) < abs(fb - fc)
                    sc = dc_scaler(qp, chroma)
                    pred_dc = div_round(fc if from_above else fa, sc)
                    diff = int(L[0]) - pred_dc
                    # AC prediction
                    pred = np.zeros(64, int)
                    if mb['ac_pred']:
                        nb = C if from_above else A
                        if nb:
                            for i in range(1, 8):
                                idx = i if from_above else 8 * i  # first row (u) / first column (v)
                                pred[idx] = div_round(int(nb['L'][idx]) * nb['qp'], qp)
                    resid = L - pred
                    resid[0] = diff if with_ac else 0
                    scan = (SCANS['from_above'] if from_above else SCANS['from_left']) if mb['ac_pred'] else ZIGZAG
                    if alt and (alt_mode == 'all' or not mb['ac_pred']):
                        scan = ALT_V or SCANS['from_left']
                    first = 0 if with_ac else 1
                    coefs = [(i, int(resid[scan[i]])) for i in range(first, 64) if resid[scan[i]]]
                    coded.append(bool(coefs))
                    bits_blocks.append((None if with_ac else diff, chroma, T.block(coefs, start=first) if coefs else ''))
                    g[(by, bx)] = dict(L=L, qp=qp, F0=int(L[0]) * sc, pkt=pkt)
                    # reconstruction
                    F = dequant_block(L, qp, True, getattr(self, 'mpeg', None), int(L[0]) * sc)
                    img = ifr.idct_float(F.reshape(8, 8))
                    if mb.get('field') and k < 4:  # field DCT: blocks 0/1 the top field's rows, 2/3 the bottom's
                        rows = 16 * my + k // 2 + 2 * np.arange(8)
                        pic[p][rows, 8 * bx:8 * bx + 8] = img
                    else:
                        pic[p][8 * by:8 * by + 8, 8 * bx:8 * bx + 8] = img
                cbpc = coded[4] * 2 + coded[5]
                cbpy = coded[0] * 8 + coded[1] * 4 + coded[2] * 2 + coded[3]
                w(0).code(MCBPC_I[(4 if dq else 3, cbpc)])
                w(1).put(1 if mb['ac_pred'] else 0, 1)
                w(1).code(CBPY[cbpy])
                if dq:
                    w(0).code(DQUANT[dq])
                if v.interlaced:
                    w(1).put(1 if mb.get('field') else 0, 1)  # dct_type
                for diff, chroma, ac in bits_blocks:
                    if diff is not None:
                        put_dc(w(0), diff, chroma)
                    w(2).code(ac)
        if parts:
            parts.flush(b)
        b.stuff()
        self.picture = [np.clip(np.floor(x + 0.5 + 1e-9), 0, 255).astype(int) for x in pic]
        return b.bytes()
