# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks WMV 7's two motion vector tables through Windows' decoder: on a known textured key frame, a predicted frame
skips every macroblock but one (interior, its neighbours' vectors 0, so the prediction is 0), which is inter with no
coded blocks (code 01) and holds the string under test as its vector. The output macroblock is matched against every
displacement of the reference (w7p.Ref.vector_of). A string that isn't a whole code takes bits of the skip codes
after it and the frame goes. The escape is the string after which 6 + 6 bits (value + 32) give the vector.

  python mv_codes.py [TABLE...]     writes data/mv_codes.json
"""
import json, os, sys, time
import w8lib as L
import w7p as P

DATA = os.path.join(L.DATA, 'mv_codes.json')


def walk(table, ref, k):
    t0 = time.time()
    codes, esc, left = {}, None, []
    frontier = ['0', '1']
    while frontier:
        S = frontier.pop(0)
        v = ref.vector_of(ref.one(k, P.INTER0 + S, mv=table), k)
        if v is not None and ref.vector_of(ref.one(k, P.INTER0 + S, '1', mv=table), k) == v:
            codes[S] = list(v)
            continue
        if esc is None and len(S) >= 2:  # (table 1's escape is 4 bits)
            a = ref.vector_of(ref.one(k, P.INTER0 + S + L.ub(32 + 5, 6) + L.ub(32 - 7, 6), mv=table), k)
            b = ref.vector_of(ref.one(k, P.INTER0 + S + L.ub(32 - 12, 6) + L.ub(32 + 3, 6), mv=table), k)
            if a == (5, -7) and b == (-12, 3):
                esc = S
                print('  escape %s' % S, flush=True)
                continue
        if len(S) < max([14] + [len(c) for c in codes]) + 3:  # (a floor: a short code early mustn't stop the walk)
            frontier += [S + '0', S + '1']
        else:
            left.append(S)
    if left:
        print('  left open: %d strings, e.g. %s' % (len(left), left[:5]), flush=True)
    vals = [tuple(v) for v in codes.values()]
    kraft = sum(2.0 ** -len(c) for c in codes) + (2.0 ** -len(esc) if esc else 0)
    print('table %d: %d codes (%d distinct vectors), longest %d, escape %s, kraft %.6f, %d tests, %.0f s' % (
        table, len(codes), len(set(vals)), max(map(len, codes)), esc, kraft, ref.tests, time.time() - t0), flush=True)
    return codes, esc


def main():
    out = json.load(open(DATA)) if os.path.exists(DATA) else {}
    ref = P.Ref(6, 5, seed=1)
    k = 2 * 6 + 2
    for table in [int(a) for a in sys.argv[1:]] or [0, 1]:
        codes, esc = walk(table, ref, k)
        out[str(table)] = {'codes': codes, 'escape': esc}
        json.dump(out, open(DATA, 'w'), indent=0)


if __name__ == '__main__':
    main()
