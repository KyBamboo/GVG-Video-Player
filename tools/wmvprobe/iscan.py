# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The intra scan orders of interlaced frame I pictures, measured as cbp_codes.py measures the progressive ones: a run-0
code that doesn't end the block, repeated, each repeat filling the next position in scan order. A macroblock by frame
and one by fields (its luma blocks then read from alternate lines), with AC prediction off and on.

  python iscan.py        prints the orders, and how they compare with the progressive ones (data/scans.json)
"""
import json, os
import numpy as np
import ilab as I, cbp_codes as CB, ac_codes as A, vc1tables as T

W_, H_ = 32, 32
P = I.priv(W_, H_)
CB.CBP = json.load(open(os.path.join(CB.HERE, 'data', 'cbp_intra.json')))
INV = {v: k for k, v in CB.CBP.items()}
RUN0 = CB.code_of('hm_intra', 0, (1, 0), 1)
ZMB = '0' + '1' + '0' + I.ZL * 4 + I.ZC * 2

def frame(mb, pq=3, before=None):
    s = I.frame_head('I') + I.pq_bits(pq) + '00000' + '00000' + '10' + '10' + '0' + (before or ZMB * 3) + mb
    f, fails = I.decode(P, [I.unit(s)], W_, H_)
    return f[0] if f else None

def block_px(f, i, field):
    y, u, v = f
    if i >= 4:
        return (u, v)[i - 4][8:16, 8:16]
    mb = y[16:32, 16:32]
    if field:
        return mb[(i >> 1)::2, (i & 1) * 8:(i & 1) * 8 + 8]
    return mb[(i >> 1) * 8:(i >> 1) * 8 + 8, (i & 1) * 8:(i & 1) * 8 + 8]

class Reader(A.Block):
    """A.Block for Advanced profile intra blocks, which start from 0 and have 128 added: DCs as given, in those units."""
    def read(self, block):
        import vc1model as M
        b = block.astype(np.int64) - 128
        for dc in self.dc_list:
            base = M.idct8(np.array([[dc] + [0] * 7] + [[0] * 8] * 7))
            est = 1024.0 * A.TINV.T @ (b - base).astype(float) @ A.TINV
            c = np.zeros((8, 8), dtype=np.int64)
            c[0, 0] = dc
            out = {}
            for v in range(8):
                for u in range(8):
                    if (u or v) and abs(est[v, u]) > self.q:
                        lv = int(round(abs(est[v, u]) / self.q / 2))
                        if lv >= 1:
                            c[v, u] = 2 * lv * self.q * (1 if est[v, u] > 0 else -1)
                            out[(v, u)] = lv if est[v, u] > 0 else -lv
            if out and np.array_equal(M.idct8(c), b):
                return out
        return None

def chroma_codes():
    """Run-0 codes of level 1, one that doesn't end the block and one that does, from the chroma (inter) table the frame
    selects (a code's position in data/ac_codes.json is its run's in the progressive order)."""
    sc = json.load(open(os.path.join(CB.HERE, 'data', 'scans.json')))
    pos0 = tuple(T.scan_from(sc['normal'], tuple(sc['normal_first']))[1])
    return CB.code_of('hm_inter', 0, pos0, 1), CB.code_of('hm_inter', 1, pos0, 1)

def measure(block, field, acpred, y0=None, before=None):
    prefix = INV[1 << (5 - block)]
    reader = Reader(3, True, [0, -14 * 8, 14 * 8])
    run0, end = (RUN0, CB.TY) if block < 4 else chroma_codes()
    def read(ac):
        s = str(field) + prefix + acpred
        for i in range(6):
            s += (y0 if i == 0 and y0 else I.ZL) if i < 4 else I.ZC
            if i == block:
                s += ac
        f = frame(s, before=before)
        if f is None or I.zero(f):
            return None
        return reader.read(block_px(f, block, field))
    first = read(end + '0')
    scan, prev = [], set()
    for k in range(1, 63):
        r = read((run0 + '0') * k + end + '0')
        if not r:
            break
        new = [p for p in r if p not in prev]
        scan.append(new)
        prev = set(r)
    return (list(first)[0] if first else None), scan

if __name__ == '__main__':
    sc = json.load(open(os.path.join(CB.HERE, 'data', 'scans.json')))
    y0 = next(c for c, v in A.D['luma0']['codes'].items() if v == 14) + '1'
    out = {}
    c14 = next(c for c, v in A.D['chroma0']['codes'].items() if v == 14) + '1'
    cmb = '0' + '1' + '0' + I.ZL * 4 + c14 + I.ZC  # a macroblock whose Cb DC is -14
    chroma_left = ZMB * 2 + cmb    # the macroblock under test (last, at 1, 1) predicts its Cb from the left
    chroma_top = ZMB + cmb + ZMB   # from above
    for name, block, acpred, dc, before in (('normal', 0, '0', None, None), ('left', 1, '1', y0, None), ('top', 2, '1', y0, None),
                                            ('normal', 4, '0', None, None), ('left', 4, '1', None, chroma_left),
                                            ('top', 4, '1', None, chroma_top)):
        prog = T.scan_from(sc[name], tuple(sc[name + '_first']))
        for field in (0, 1):
            first, s = measure(block, field, acpred, dc, before)
            if first is None:
                print(name, 'field' if field else 'frame', ': no reading')
                continue
            order = T.scan_from(s, tuple(first))
            key = '%s_%s' % (name, 'field' if field else 'frame') + ('_chroma' if block >= 4 else '')
            out[key] = [list(p) for p in order]
            print('%-6s %-5s %s %2d positions, %s the progressive order' % (name, 'field' if field else 'frame', 'chroma' if block >= 4 else 'luma', len(order),
                  'same as' if order == prog else 'differs from'), flush=True)
            if order != prog:
                print('   ', order)
    json.dump(out, open(os.path.join(CB.HERE, 'data', 'scans_interlaced_i.json'), 'w'), indent=0)
