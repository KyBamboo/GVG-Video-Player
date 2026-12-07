# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 DC tables from quantiser 13 (block 0 at mid-grey, 16x16 frames, the boundary test looking 32 bits ahead):
as x8_dc_walk3.py, but an AC-follows code must end its block with each of two different tails (q 13 AC tables:
table 7 '10' and table 3 '100', both last run 0 level 1): one tail alone let final codes of the same length through.

  python x8_dc_walk_hq.py Q TABLES     -> data/x8_dc_w3_qQ.json
"""
import sys, os, json, time
import x8w as W

T1 = '111' + '10' + '0'
T2 = '011' + '100' + '1'


def kind(hdr, S, q, blk=0):
    bits = hdr + S
    if W.ends_at(bits, len(bits), q, blk):
        return 'final', W.value(W.frame(bits, q), blk)
    if W.ends_at(bits + T1, len(bits + T1), q, blk) and W.ends_at(bits + T2, len(bits + T2), q, blk):
        return 'ac', W.value(W.frame(bits + T1, q), blk)
    return None, None


def walk(hdr, q, depth=24, max_extra=8):
    out, left = [], []
    frontier = ['0', '1']
    while frontier:
        S = frontier.pop(0)
        k, v = kind(hdr, S, q)
        if k:
            out.append((S, k, -1, {'': v}))
            continue
        found = None
        for n in range(0, max_extra + 1):
            k0, v0 = kind(hdr, S + '0' * n + '0', q)
            if not k0:
                continue
            vals = {'0' * n + '0': v0}
            ok = True
            for e in ('1' * n + '0', '0' * n + '1', '1' * n + '1', ('01' * n)[:n] + '0', ('10' * n)[:n] + '1'):
                k1, v1 = kind(hdr, S + e, q)
                if k1 != k0:
                    ok = False
                    break
                vals[e] = v1
            if ok:
                found = (S, k0, n, vals)
            break
        if found:
            out.append(found)
            continue
        if len(S) < depth:
            frontier += [S + '0', S + '1']
        else:
            left.append(S)
    return out, left


if __name__ == '__main__':
    q = int(sys.argv[1])
    tables = [int(v) for v in sys.argv[2].split(',')]
    W.setsize(16, 16)
    W.STRICT[0] = False
    W.WINDOW[0] = 32
    path = os.path.join(W.L.DATA, 'x8_dc_w3_q%d.json' % q)
    out = json.load(open(path)) if os.path.exists(path) else {}
    for t in tables:
        t0 = time.time()
        codes, left = walk('0' + W.ub(t, 3), q)
        out[str(t)] = dict(codes=[(c, k, n, {e: (v if not isinstance(v, tuple) else list(v)) for e, v in d.items()}) for c, k, n, d in codes], left=left)
        print('table %d: %d classes (%d final), code space %.6f, %d left, %.0f s' % (
            t, len(codes), sum(c[1] == 'final' for c in codes), W.kraft(codes), len(left), time.time() - t0), flush=True)
        json.dump(out, open(path, 'w'))
