# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Interlaced frame P pictures: the macroblock mode code and the coded block pattern code together. Every string X up
to a length is tried in the last macroblock as X + DC coefficients (no vector data) and as X + a vector of 2 pels left
+ DC coefficients; where the output is the prediction with flat offsets on whole blocks, with either padding, the
pattern, the luma blocks' layout (frame or field) and the vector are printed. Strings with a shorter such string in
front are left out.

  python ifp_joint.py [MAXLEN] [--four F] [--tab T]
"""
import sys, json
import numpy as np
import ifp as F, ifp_mode as Mo

def check(X, hdr):
    out = []
    for mv, cont in (((0, 0), ''), ((-8, 0), Mo.mv_bits(-8, 0))):
        r = [Mo.offsets(Mo.last(X + cont + Mo.DC3 * 6, pad=p, **hdr), mv) for p in '01']
        if r[0] and r[0] == r[1] and r[0][0]:
            out.append((mv, r[0]))
    return out

if __name__ == '__main__':
    a = sys.argv[1:]
    four = int(a[a.index('--four') + 1]) if '--four' in a else 0
    tab = int(a[a.index('--tab') + 1]) if '--tab' in a else 0
    maxlen = int(a[0]) if a and a[0].isdigit() else 9
    hdr = dict(four=four, mbmodetab=tab)
    found = {}
    frontier = ['0', '1']
    while frontier:
        X = frontier.pop(0)
        if X.startswith('00'):  # (1mv, no coefficients)
            continue
        r = check(X, hdr)
        if r:
            found[X] = r
            print('%-12s %s' % (X, '  '.join('mv %s: pattern %s %s' % (mv, format(p, '06b'), lay) for mv, (p, lay) in r)), flush=True)
            continue
        if len(X) < maxlen:
            frontier += [X + '0', X + '1']
    json.dump({k: [[list(mv), list(v)] for mv, v in r] for k, r in found.items()}, open('data/ifp_joint_%d%d.json' % (four, tab), 'w'), indent=0)
