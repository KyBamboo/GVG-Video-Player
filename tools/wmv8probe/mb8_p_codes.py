# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks WMV 8's P-frame macroblock codes, as mb_p_codes.py walked WMV 7's: on a known WMV 8 key frame (every
switch off), one interior macroblock coded (the column skip map), the header's coded-pattern table selector given
(0, 10, 11), the string under test read as an inter macroblock (then WMV 7's vector code for (0, 0) and known
block-ending codes) or an intra one (AC prediction 0, DC zero codes, known codes): the one (intra, pattern) Windows
shows, with both paddings.

  python mb8_p_codes.py [SEL [Q]]      writes data/mb8_p_codes_SEL[_qQ].json ({code: [intra, pattern]})
"""
import json, os, sys, time
import w8lib as L, w8p
import mb_p_codes as B


def walk(sel, q=4):
    t0 = time.time()
    ref = w8p.Ref8(3, 3, seed=1)
    k = 4
    one = lambda bits, pad: ref.one(k, bits, pad, q=q, cbp=sel)
    codes, frontier = {}, ['0', '1']
    while frontier:
        S = frontier.pop(0)
        hits = []
        for intra in (0, 1):
            for pat in range(64):
                b = B.bits(S, intra, pat)
                if B.shows(ref, one(b, '0'), k, intra, pat, q) and B.shows(ref, one(b, '1'), k, intra, pat, q):
                    hits.append((intra, pat))
                    if len(hits) > 1:
                        break
            if len(hits) > 1:
                break
        if len(hits) == 1:
            codes[S] = list(hits[0])
            continue
        if len(hits) > 1:
            print('  %-14s ambiguous %s' % (S, hits), flush=True)
        longest = max([10] + [len(c) for c in codes])
        if len(S) < longest + 3:
            frontier += [S + '0', S + '1']
        elif len(S) == longest + 3:
            print('  %-14s left open' % S, flush=True)
    kraft = sum(2.0 ** -len(c) for c in codes)
    vals = [tuple(v) for v in codes.values()]
    print('selector %s, q %d: %d codes (%d intra, %d inter; %d distinct), longest %d, kraft %.6f, %d tests, %.0f s' % (
        sel, q, len(codes), sum(v[0] for v in vals), sum(1 - v[0] for v in vals), len(set(vals)),
        max(map(len, codes)) if codes else 0, kraft, ref.tests, time.time() - t0), flush=True)
    inv = {tuple(v): c for c, v in codes.items()}
    print('   inter nothing coded %s, intra nothing coded %s' % (inv.get((0, 0)), inv.get((1, 0))))
    return codes


if __name__ == '__main__':
    sels = [sys.argv[1]] if len(sys.argv) > 1 else ['0', '10', '11']
    q = int(sys.argv[2]) if len(sys.argv) > 2 else 4
    for sel in sels:
        codes = walk(sel, q)
        json.dump(codes, open(os.path.join(L.DATA, 'mb8_p_codes_%s%s.json' % (sel, '_q%d' % q if q != 4 else '')), 'w'),
                  indent=0)
