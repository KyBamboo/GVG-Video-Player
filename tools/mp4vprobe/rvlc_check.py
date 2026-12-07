# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The reversible tables, settled: the intra walk's 169 codewords (rvlc_codes.py intra), each read in both kinds of
block with both signs, and the escape.

The inter walk can't be trusted: in P frames Windows decodes a partition backwards from its end when the forward
reading breaks (what reversible codes are for), so block 1 comes out right after garbage and strings that are no
codes pass. The two tables share their codewords (as the format is generally described), with different meanings.

The escape (rvlc_esc search, measured): 00001, last, run (6 bits), marker, the level's magnitude (11 bits), marker,
0000 and the sign: read forwards or backwards the same. (0000 is the one short prefix no codeword uses.)

rvlc_check.py      writes data/rvlc.json: [[code, intra last, run, level, inter last, run, level], ...], escape"""
import json, os, sys
import numpy as np
import rvlc_codes as R
from mp4vlib import decode

HERE = os.path.dirname(os.path.abspath(__file__))


def meaning(c, inter):
    """(last, run, level) of codeword c in this kind of block, checked with both signs; None if it doesn't read."""
    for last in (1, 0):
        pos = R.test(c, inter, not last)
        if pos is None:
            continue
        # the other sign: the same coefficient negated
        start = 0 if inter else 1
        r = R.decoded(c + '1' + R.K + ('' if last else R.K), inter)
        if r is None:
            return None
        e, p, lev = R.identify(r[0], not last, inter)
        if e > 2 or p - start != pos[0] or lev != -pos[1]:  # (IDCT rounding at the larger levels)
            return None
        return last, pos[0], pos[1]
    return None


def escape(inter, esc, last, run, level, form):
    start = 0 if inter else 1
    if form == 'esc-s':  # the second escape's fifth bit is the sign
        bits = esc + str(last) + format(run, '06b') + '1' + format(abs(level), '011b') + '1' + esc[:4] + ('1' if level < 0 else '0')
    elif form == 'sign-first':
        bits = esc + str(last) + format(run, '06b') + '1' + format(abs(level), '011b') + '1' + ('1' if level < 0 else '0') + esc
    else:
        raise ValueError(form)
    r = R.decoded(bits + R.K + ('' if last else R.K), inter)
    if r is None:
        return False
    e, p, lev = R.identify(r[0], not last, inter)
    return e <= 1 and p - start == run and lev == level


def main():
    f, *_ = decode([R.build_i(None)], R.W, R.H)
    R.REF = [x.astype(int) for x in f[0]]
    codes = json.load(open(os.path.join(HERE, 'data', 'rvlc_intra.json')))['codes']
    out, bad = [], []
    for c, *_ in sorted(codes, key=lambda c: (len(c[0]), c[0])):
        a, b = meaning(c, False), meaning(c, True)
        if a is None or b is None:
            bad.append((c, a, b))
            continue
        out.append([c, *a, *b])
    print('%d codewords read in both kinds with both signs; %d not: %s' % (len(out), len(bad), bad[:5]))
    for kind, idx in (('intra', 1), ('inter', 4)):
        seen = {}
        for o in out:
            seen.setdefault(tuple(o[idx:idx + 3]), []).append(o[0])
        dup = {k: v for k, v in seen.items() if len(v) > 1}
        print('%s: %d meanings, duplicates %s' % (kind, len(seen), dup))
    esc = None
    for cand in ('0000', '00000', '00001'):
        for form in ('esc-s', 'sign-first'):
            ok = all(escape(inter, cand, last, run, lev, form) for inter in (False, True)
                     for last, run, lev in ((0, 2, 30), (1, 5, -20), (0, 0, 35), (1, 20, 7)))  # levels identify() reaches
            print('escape %s, %s: %s' % (cand, form, 'reads' if ok else 'no'))
            if ok and esc is None:
                esc = (cand, form)
    json.dump({'codes': out, 'escape': esc}, open(os.path.join(HERE, 'data', 'rvlc.json'), 'w'), indent=0)


if __name__ == '__main__':
    main()
