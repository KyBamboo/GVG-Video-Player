# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""fb_scale.py's targeted values: the backward table of a first B field (BRFD 0-3, and beyond) near its zones and large,
and the forward one at FRFD 2 and 3. Adds to data/fb_scale.json.

  python fb_scale2.py
"""
import json, os, sys
import fb as FB, fb_scale as S

HERE = os.path.dirname(os.path.abspath(__file__))
# (REFDIST, BFRACTION): BRFD 0 (0, 1/2), 1 (2, 1/3), 2 (3, 1/3), 3 (4, 1/5), 4 (5, 1/5); FRFD 2 (3, 3/4), 3 (4, 3/4)
CASES = [(0, '1/2'), (2, '1/3'), (3, '1/3'), (4, '1/5'), (5, '1/5')]
XS = [9, 10, 11, 12, 13, 14, 15, 16, 17, 40, 41, 42, 43, 44, 45, 46, 47, 48, 52, 53, 54, 55, 56, 57, 58, 60, 70, 100, 150, 200, 255]
YS = [3, 4, 5, 6, 9, 10, 11, 12, 13, 14, 15, 16, 17, 20, 30, 40, 50, 63]

def vals():
    out = [(x, 1) for x in XS] + [(-x, 1) for x in XS] + [(1, y) for y in YS] + [(1, -y) for y in YS]
    return out

if __name__ == '__main__' and '--zones' in sys.argv:
    # the zones' untested values, and large ones for the last table's scale and offset
    path = os.path.join(HERE, 'data', 'fb_scale.json')
    data = json.load(open(path))
    FB.B.BFRAC.update({'1/5': '101', '2/5': '110'})
    more = {(2, '1/3'): [(x, 1) for x in (49, 50, 51, -49, -50, -51)] + [(1, y) for y in (13, 14, 15, 16, -13, -14, -15, -16)],
            (3, '1/3'): [(x, 1) for x in (59, 60, 61, 62, -59, -60)] + [(1, y) for y in range(12, 21)] + [(1, -y) for y in range(12, 21)],
            (4, '1/5'): [(x, 1) for x in list(range(57, 71)) + [100, 150, 200, 255]] + [(-x, 1) for x in (57, 60, 64, 70, 100, 200)] +
                        [(1, y) for y in range(14, 31, 2)] + [(1, -y) for y in range(14, 31, 2)] + [(1, 40), (1, 63), (1, -63)]}
    for (rd, bf), vs in more.items():
        FB.REFDIST = rd
        for v in vs:
            r = S.trial(v, 1, 'B', 0, bf)
            if r:
                r['refdist'] = rd
                data.append(r)
        json.dump(data, open(path, 'w'), indent=0)
        print('done', rd, bf, flush=True)
    sys.exit()

if __name__ == '__main__':
    path = os.path.join(HERE, 'data', 'fb_scale.json')
    data = json.load(open(path))
    import fb as FB2
    FB2.B.BFRAC.update({'1/5': '101', '2/5': '110'})
    for rd, bf in CASES:
        FB.REFDIST = rd
        for v in vals():
            for flag in (0, 1):
                r = S.trial(v, flag, 'B', 0, bf)
                if r:
                    r['refdist'] = rd
                    data.append(r)
        json.dump(data, open(path, 'w'), indent=0)
        print('done', rd, bf, flush=True)
    for rd, bf in ((3, '3/4'), (4, '3/4')):
        FB.REFDIST = rd
        for v in vals():
            for flag in (0, 1):
                r = S.trial(v, flag, 'F', 0, bf)
                if r:
                    r['refdist'] = rd
                    data.append(r)
        json.dump(data, open(path, 'w'), indent=0)
        print('done F', rd, bf, flush=True)
