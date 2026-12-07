# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Measures WMV 7's key-frame scan orders: a code of run 0, level 1 that doesn't end the block, repeated k times,
then a known code ending the block: each repeat puts one more coefficient in the next place of the scan. Cases:
intra luma and chroma without AC prediction; luma with AC prediction in block 0 (neighbours outside the picture), in
block 1 after a block 0 of another DC (predicted from the left) and in block 2 after it (from above). Frames are
2x2 macroblocks built by w7lab.mb_bits (pattern codes through the prediction rule).

  python scan_orders.py      writes data/scans.json
"""
import json, os
import numpy as np
import w8lib as L, w7lab as K
import ac_codes as A

AC = json.load(open(os.path.join(L.DATA, 'ac_codes.json')))
DC = json.load(open(os.path.join(L.DATA, 'dc_codes.json')))
DCODE = {v: c for c, v in DC['luma0']['codes'].items()}
Q = 6


def run0(table):
    """A run-0 level-1 code that doesn't end the block, and one that does."""
    codes = AC[table]['codes']
    first = [c for c, e in codes.items() if e[0] == 1 and e[2] == 1 and e[1] == [1, 0]]
    more = [c for c, e in codes.items() if e[0] == 0 and e[2] == 1 and e[1] == [1, 0]]
    return min(more, key=len), min(first, key=len)


def read(block, base):
    d = (block.astype(int) - base).astype(float)
    est = A.A @ d @ A.A.T
    return {(v, u) for v in range(8) for u in range(8) if (u or v) and abs(est[v, u]) > A.QADD + 0.4 * A.QMUL}


def measure(build, plane, y0, x0, base_of):
    scan, prev = [(0, 0)], set()
    for k in range(0, 63):
        f = build(k)
        if f is None:
            print('   broken at %d repeats' % k)
            break
        pos = read(f[plane][y0:y0 + 8, x0:x0 + 8], base_of(f))
        new = pos - prev
        if len(new) != 1:
            print('   %d repeats: %d new positions %s' % (k, len(new), sorted(new)))
            break
        scan.append(new.pop())
        prev = pos
    return scan


def frame(mb0):
    bits = K.mb_bits([mb0] + [(0, K.zero_blocks())] * 3, 2)
    f, _ = K.i_frame(bits, w=32, h=32, q=Q, kbit=40, slice_code=23, rl=0, rl_chroma=0)
    return f


def luma(acpred, block, dc0):
    more, end = run0('intra_luma0')

    def build(k):
        blocks = K.zero_blocks()
        if dc0:
            blocks[0] = (DCODE[abs(dc0)] + ('0' if dc0 > 0 else '1'), '')
        blocks[block] = (blocks[block][0], (more + '0') * k + end + '0')
        return frame((acpred, blocks))
    return build


def main():
    out = {}
    more, end = run0('intra_luma0')
    print('luma table 0: run 0 level 1 not ending %s, ending %s' % (more, end))
    for name, acpred, block, dc0 in (('intra', 0, 0, None), ('intra_acpred_block0', 1, 0, None),
                                     ('intra_acpred_left', 1, 1, 10), ('intra_acpred_top', 1, 2, 10)):
        yy, xx = (block >> 1) * 8, (block & 1) * 8
        base = (lambda f: 128) if dc0 is None else (lambda f: int(f[0][0, 0]))
        scan = measure(luma(acpred, block, dc0), 0, yy, xx, base)
        print('%s: %d positions: %s' % (name, len(scan), ' '.join('%d%d' % p for p in scan)))
        out[name] = scan
    more_c, end_c = run0('intra_chroma0')

    def build_c(k):
        blocks = K.zero_blocks()
        blocks[4] = ('00', (more_c + '0') * k + end_c + '0')
        return frame((0, blocks))
    scan = measure(build_c, 1, 0, 0, lambda f: 128)
    print('intra_chroma: %d positions: %s' % (len(scan), ' '.join('%d%d' % p for p in scan)))
    out['intra_chroma'] = scan
    json.dump({k: [list(p) for p in v] for k, v in out.items()}, open(os.path.join(L.DATA, 'scans.json'), 'w'))


if __name__ == '__main__':
    main()
