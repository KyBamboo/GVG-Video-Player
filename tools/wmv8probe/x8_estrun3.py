# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 coefficient counts at blocks 8 (row 1, column 2) and 9 (column 3) of a 32x16 frame, after the first
chroma pair (DC only, its bits found by trying): does the top-left neighbour count everywhere?"""
import sys, json, os, random
import x8w as W
import x8_estrun as E

Q = 9
CHROMA = [('010' + '1011', '1011'), ('1011', '1011'), ('010' + '1011', '010' + '1011')]


def chroma(bits):
    for u, v in CHROMA:
        b = bits + u
        if W.frame(b, Q) is not None and W.ends_at(b, len(b), Q, 6) and W.ends_at(b + v, len(b + v), Q, 7):
            return b + v
    return None


if __name__ == '__main__':
    n, seed = int(sys.argv[1]), int(sys.argv[2])
    rng = random.Random(seed)
    rows = []
    for trial in range(n):
        Ks = [rng.randrange(1, 16)] + [rng.randrange(1, 14) for _ in range(5)] + [0, 0] + [rng.randrange(1, 14) for _ in range(2)]
        state = dict(orient=False, mode3=False)
        bits = '0' + '010' + '001' + '0' + '110' + E.ac(Ks[0], 99, False)
        res = {0: None}
        ok = True
        for blk in (1, 2, 3, 4, 5, 6, 8, 9):
            if blk == 6:
                bits = chroma(bits)
                if bits is None:
                    ok = False
                    break
                continue
            r = E.block(bits, blk, Ks[blk], state)
            if r is None or r[0] == 'several':
                ok = False
                break
            bits, ch = r
            state['orient'] |= ch['orient']
            state['mode3'] |= ch['s'] is not None
            res[blk] = ch['s']
        if not ok:
            print('counts', Ks, 'stopped at block', blk, flush=True)
            continue
        print('counts %s: s %s' % (Ks, res), flush=True)
        rows.append((Ks, res))
    json.dump(rows, open(os.path.join(W.L.DATA, 'x8_estrun3_%d.json' % seed), 'w'))
