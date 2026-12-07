# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: each orientation table's code -> symbol (raw orientation 0-11). Block 1 (top row) shows which code is
raw 1 (its prediction there is table 00's code 1's); blocks 1-4 then all take that code (prediction 0, so block 5
reads row M0) and block 5's 12 codes, matched to the 12 exact predictions, give each code's symbol.

  python x8_orient_tables.py SET     SET lq (q 9: tables 00 01 10 11) or hq (q 13: tables 0 1)
"""
import sys, os, json, random
import numpy as np
import x8w as W
import x8_orient_map as OM

TABLES = {
    'lq': dict(q=9, pre0='0' + '010' + '001', mode2='110', esc='111101111', dcac='001', dc0='1011',
               tables={'00': ['0', '100', '101', '1100', '1101', '11101', '111000', '111001', '111100', '111101', '111110', '111111'],
                       '01': ['01', '10', '110', '0010', '0011', '1110', '00000', '00001', '00010', '00011', '11110', '11111'],
                       '10': ['00', '01', '100', '101', '110', '11101', '111000', '111001', '111100', '111101', '111110', '111111'],
                       '11': ['01', '10', '000', '0010', '0011', '1101', '11000', '11001', '11100', '11101', '11110', '11111']}),
    'hq': dict(q=13, pre0='0' + '011' + '001', mode2='000', esc='11111011', dcac='001', dc0='11101',
               tables={'0': ['00', '01', '100', '101', '110', '11101', '111000', '111001', '111100', '111101', '111110', '111111'],
                       '1': ['0', '10', '110', '11100', '11101', '111101', '1111000', '1111001', '1111100', '1111101', '1111110', '1111111']}),
}


def coefs(rng, k, esc, maxplace=30):
    places = sorted(rng.sample(range(1, maxplace), k))
    s, pos = '', 0
    for i, p in enumerate(places):
        s += esc + W.ub(rng.randrange(0, 3), 4) + W.ub(p - pos - 1, 6) + ('1' if i == k - 1 else '0') + rng.choice('01')
        pos = p
    return s


def block0(rng, S):
    b = S['pre0'] + rng.choice('01') + S['mode2'] + coefs(rng, 6, S['esc'])
    return b if W.ends_at(b, len(b), S['q'], 0) else None


def neighbours(rng, S, tbits, code):
    bits = block0(rng, S)
    if bits is None:
        return None
    for blk, (pre, n) in enumerate(((tbits, 5), ('', 4), ('', 3), ('', 5)), 1):
        b = bits + pre + code + S['dcac'] + rng.choice('01') + coefs(rng, n, S['esc'])
        if W.frame(b, S['q']) is None or not W.ends_at(b, len(b), S['q'], blk):
            return None
        bits = b
    return bits


if __name__ == '__main__':
    S = TABLES[sys.argv[1]]
    q = S['q']
    W.setsize(32, 16)
    rng = random.Random(4)
    ref_t = list(S['tables'])[0] if sys.argv[1] == 'hq' else '00'
    out = {}
    for t, codes in S['tables'].items():
        # block 1: which code predicts as the reference table's raw 1 (table 00's '100' below q 13)?
        raw1 = None
        for trial in range(20):
            b0 = block0(rng, S)
            if b0 is None:
                continue
            def p1(tb, c):
                b = b0 + tb + c + S['dc0']
                g = W.frame(b, q)
                return g[0][:8, 8:16].astype(int).tobytes() if g is not None and W.ends_at(b, len(b), q, 1) else None
            want = p1('00', S['tables']['00'][1]) if sys.argv[1] == 'lq' else p1('0', '01')
            preds = [p1(t, c) for c in codes]
            if want is None:
                # q 13: the smooth prediction is the one no other code shares and that is not flat or a copy
                cands = [i for i, p in enumerate(preds) if p is not None and preds.count(p) == 1]
            else:
                cands = [i for i, p in enumerate(preds) if p == want]
            if len(cands) == 1:
                raw1 = cands[0]
                break
        if raw1 is None:
            print('table', t, ': no unique raw-1 code')
            continue
        rows = []
        for trial in range(60):
            bits = neighbours(rng, S, t, codes[raw1])
            if bits is None:
                continue
            ctx = W.frame(bits, q)[0][:16, :32].astype(int)
            row = []
            for c in codes:
                b = bits + c + S['dc0']
                g = W.frame(b, q)
                if g is None or not W.ends_at(b, len(b), q, 5):
                    row = None
                    break
                h = OM.match(ctx, g[0][8:16, 8:16].astype(int))
                row.append(h[0] if len(h) == 1 else '?')
            if row:
                rows.append(tuple(row))
            if len(rows) >= 4:
                break
        print('table %s: raw-1 code %s; block 5 predictions per code: %s' % (t, codes[raw1], sorted(set(rows))), flush=True)
        out[t] = dict(codes=codes, raw1=raw1, rows=[list(r) for r in set(rows)])
    json.dump(out, open(os.path.join(W.L.DATA, 'x8_orient_%s.json' % sys.argv[1]), 'w'))
