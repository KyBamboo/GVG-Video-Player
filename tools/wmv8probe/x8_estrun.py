# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the coefficient count each block estimates from its neighbours, read from where it switches AC table.
Every block's AC is K run-0 level-1 codes: table 6's ('0000') before the switch, table 3's ('000') after it (three
bits '011' at the frame's first switch), ending with that table's last code. For each block the switch place s
(1 .. K, or none) that makes it end where meant is found by trying, with or without an orientation code (raw 0)
and with or without three DC table bits (another DC mode). 32x16, q 9, frame bit 0 = 0.

  python x8_estrun.py N SEED     random counts; prints per block its count K, the neighbours' counts, and s
"""
import sys, os, json, random
import x8w as W

Q = 9
W.setsize(32, 16)
E6, E3 = '111101111', '11110001000110'   # tables 6 and 3: escape with a 4-bit level
M2, T2_, M3, T3_ = E6 + '0000000000' + '0' + '0', E6 + '0000000000' + '1' + '0', E3 + '0000000000' + '0' + '0', E3 + '0000000000' + '1' + '0'


def ac(K, s, first3):
    """K codes switching before code s (s > K: no switch)."""
    out = ''
    for i in range(1, K + 1):
        if i == s:
            out += '011' if first3 else ''
        last = i == K
        if i < s:
            out += T2_ if last else M2
        else:
            out += T3_ if last else M3
    return out


def block(bits, blk, K, state):
    """Find this block's syntax: returns (bits, choice) or None."""
    oprefixes = ['', '00' + '0'] if not state['orient'] else ['', '0']
    p, y, x = W.ORDER[blk]
    found = []
    for op in oprefixes:
        for dp in ('', '010'):
            pb = bits + op + dp + '1011'
            pf = W.frame(pb, Q)
            if pf is None or not W.ends_at(pb, len(pb), Q, blk):
                continue
            W.PRED[blk] = pf[p][y:y + 8, x:x + 8].astype(int)
            for s in list(range(1, K + 1)) + [K + 1]:
                b = bits + op + dp + '001' + '0' + ac(K, s, not state['mode3'] and s <= K)
                f = W.frame(b, Q)
                if f is None or not W.ends_at(b, len(b), Q, blk):
                    continue
                co = {k: v for k, v in (W.sparse(f, Q, blk) or {}).items() if k != (0, 0)}
                if len(co) == K and all(v == W.ac_mag(Q, 1) for v in co.values()):
                    found.append((b, dict(orient=bool(op), dcbits=bool(dp), s=s if s <= K else None)))
    if len(found) != 1:
        return None if not found else ('several', found)
    return found[0]


if __name__ == '__main__':
    n, seed = int(sys.argv[1]), int(sys.argv[2])
    rng = random.Random(seed)
    rows = []
    for trial in range(n):
        Ks = [rng.randrange(1, 16)] + [rng.randrange(1, 14) for _ in range(5)]
        state = dict(orient=False, mode3=False)
        bits = '0' + '010' + '001' + '0' + '110' + ac(Ks[0], 99, False)
        if not W.ends_at(bits, len(bits), Q, 0):
            continue
        res = [dict(s=None)]
        ok = True
        for blk in range(1, 6):
            r = block(bits, blk, Ks[blk], state)
            if r is None or r[0] == 'several':
                ok = False
                break
            bits, ch = r
            state['orient'] |= ch['orient']
            state['mode3'] |= ch['s'] is not None
            res.append(ch)
        if not ok:
            print('counts', Ks, 'block', blk, 'not found', flush=True)
            continue
        print('counts %s: s %s orient %s dcbits %s' % (Ks, [r['s'] for r in res], [r.get('orient') for r in res],
                                                       [r.get('dcbits') for r in res]), flush=True)
        rows.append((Ks, res))
    json.dump(rows, open(os.path.join(W.L.DATA, 'x8_estrun_%d.json' % seed), 'w'))

