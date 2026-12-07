# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 DC tables from quantiser 13, strict walk in block 0 (16x16 frames, mid-grey): a code ends at P when
flipping its last bit changes block 0 and no flip in the 32 bits after changes block 0 (x8w.ends_at, STRICT); an
AC-follows code must end so with each of two tails (q 13 AC table 7 '10', table 3 '100': last, run 0, level 1 at
(1, 0), magnitude 2 q + ((q - 1) | 1)). A class is a prefix S and n extra bits then a sign (n = -1: one code, no
sign) when S + 0..0 + sign and S + 0..01 + sign end and their levels are one apart; levels are read as they go
(final: the flat value, 128 + ((q L + 4) >> 3); AC-follows: the DC coefficient q L through the transform with the
tail's coefficient, exactly). Where block 0 saturates (|L| about 78 and up at q 13) nothing ends strictly: those
prefixes are left for a second context.

Below q 13 the same works with the low-q AC set's escape (level 50) for the tail.

  python x8_dc_hq2.py Q TABLES        -> data/x8_dc_strict_qQ.json {table: {classes: [[S, kind, n, base]], left: [...]}}
"""
import sys, os, json, time
import numpy as np
import x8w as W
import idct_fit as F

# tails of one large coefficient (block 0's AC table 6's 7-bit escape: level ESC_LV, run 0, last, sign): its ramp keeps
# part of block 0 unsaturated whatever the DC, so AC-follows levels up to 256 read exactly
ESC_LV = 100
TA = TB = None


def set_tails(q):
    global TA, TB, ESC_LV
    tab = json.load(open(os.path.join(W.L.DATA, 'x8_tables.json')))['ac']['hq_b0' if q >= 13 else 'lq_b0']['6']
    ESC_LV = 100 if q >= 13 else 50
    TA = '110' + tab['esc7'] + format(ESC_LV - 1, '07b') + '000000' + '1' + '0'
    TB = '110' + tab['esc7'] + format(ESC_LV - 1, '07b') + '000000' + '1' + '1'


def level_final(f, q):
    b = f[0][:8, :8].astype(int)
    v = int(b[0, 0])
    if not (b == v).all() or v in (0, 255):
        return None
    for L in range(-256, 257):
        if abs(L) <= 1:
            P = 128
            m = q
            want = ((L + ((P * (65536 // m) + 4096) >> 13)) * m + 4) >> 3
        else:
            want = 128 + ((q * L + 4) >> 3)
        if want == v:
            return L
    return None


def level_ac(f, q, sign=1):
    """the DC level of block 0 ending in tail TA (sign 1) or TB (-1): every level tried through the transform"""
    b = f[0][:8, :8].astype(int)
    mag = (2 * q * ESC_LV + ((q - 1) | 1)) * sign
    hits = []
    for L in range(-260, 261):
        c = np.zeros((8, 8), int)
        c[0, 0] = q * L
        c[1, 0] = mag
        if np.array_equal(np.clip(128 + F.mpeg2_ref(c), 0, 255), b):
            hits.append(L)
    return hits[0] if len(hits) == 1 else None


def kind(hdr, S, q):
    """('final', level) / ('ac', level) if a code ends after S (strictly), else (None, None); level None if unread"""
    bits = hdr + S
    if W.ends_at(bits, len(bits), q, 0):
        return 'final', level_final(W.frame(bits, q), q)
    if W.ends_at(bits + TA, len(bits + TA), q, 0) and W.ends_at(bits + TB, len(bits + TB), q, 0):
        a, b = level_ac(W.frame(bits + TA, q), q, 1), level_ac(W.frame(bits + TB, q), q, -1)
        return 'ac', a if a == b else None
    return None, None


def saturated(hdr, S, q):
    """every way on from S leaves block 0 (nearly) saturated: a region of large levels, left for another context"""
    seen = 0
    fills = [('0' * 8, ''), ('0' * 6, ''), ('00000001', ''), ('0' * 4, ''), ('', ''), ('01' * 4, ''), ('10' * 4, ''),
             ('0011' * 2, ''), ('001', ''), ('0001', '')]
    fills += [('0' * k, TA) for k in range(0, 12)] + [('0' * k + '1', TA) for k in range(0, 11)]
    for fill, tail in fills:
        if True:
            f = W.frame(hdr + S + fill + tail, q)
            if f is None:
                continue
            seen += 1
            b = f[0][:8, :8]
            if ((b > 0) & (b < 255)).mean() > 0.1:
                return False
    return seen >= 4


def walk(hdr, q, depth=20, max_extra=8):
    classes, left = [], []
    frontier = ['0', '1']
    while frontier:
        S = frontier.pop(0)
        k, lv = kind(hdr, S, q)
        if k:
            classes.append([S, k, -1, lv])
            continue
        if len(S) >= 3 and saturated(hdr, S, q):
            left.append(S)
            continue
        found = None
        for n in range(0, max_extra + 1):
            k0, l0 = kind(hdr, S + '0' * n + '0', q)
            if not k0:
                continue
            k1, l1 = kind(hdr, S + '0' * n + '1', q)
            if k1 != k0:
                break
            if n == 0:
                ok = l0 is not None and l1 is not None and l0 == -l1 and l0 > 0
                found = [S, k0, 0, l0] if ok else None
                break
            k2, l2 = kind(hdr, S + '0' * (n - 1) + '1' + '0', q)
            if k2 != k0:
                break
            ok = l0 is not None and l1 == -l0 and l0 > 0 and (l2 is None or l2 == l0 + 1)
            if ok and l2 is not None:
                kl, ll = kind(hdr, S + '1' * n + '1', q)     # the last code of the class, if readable
                ok = kl == k0 and (ll is None or ll == -(l0 + 2 ** n - 1))
            for j in range(1, n):                           # every extra bit alone: a code of this class (saturated too)
                if not ok:
                    break
                kj, lj = kind(hdr, S + W.ub(1 << j, n) + '0', q)
                ok = kj == k0 and (lj is None or lj == l0 + (1 << j))
            found = [S, k0, n, l0] if ok else None
            break
        if found:
            classes.append(found)
            continue
        if len(S) < depth:
            frontier += [S + '0', S + '1']
        else:
            left.append(S)
    return classes, left


if __name__ == '__main__':
    q = int(sys.argv[1])
    tables = [int(v) for v in sys.argv[2].split(',')]
    set_tails(q)
    W.setsize(16, 16)
    W.STRICT[0] = True
    W.WINDOW[0] = 32
    path = os.path.join(W.L.DATA, 'x8_dc_strict_q%d.json' % q)
    out = json.load(open(path)) if os.path.exists(path) else {}
    for t in tables:
        t0 = time.time()
        cl, left = walk('0' + W.ub(t, 3), q)
        out[str(t)] = dict(classes=cl, left=left)
        ks = sum(2.0 ** -(len(c[0]) + c[2] + 1) * (2 ** (c[2] + 1) if c[2] >= 0 else 1) for c in cl)
        print('table %d: %d classes, code space %.6f, %d prefixes left (shortest %s), %.0f s' % (
            t, len(cl), ks, len(left), min(left, key=len) if left else '-', time.time() - t0), flush=True)
        json.dump(out, open(path, 'w'))
