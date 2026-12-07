# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walking WMV 8 X8 codes through Windows' decoder, second version (x8walk.py was the first). Frames are x8lab.py's
(the X8 flag, the bits, then 1s), cached. The primitive: changed(bits, i) - flipping bit i, the first block (in decoding
order) whose pixels change, 'none' or 'broken'. A block's code ends before P when flipping P changes a later block first
and flipping P - 1 changes that block or nothing (a bit of a clipped value changes nothing).

Decoding order (x8_survey.py): 8x8 luma blocks in raster order, the U and V blocks after each 2x2 group's last one.

  python x8w.py dc Q TABLE [BLOCK]     a DC table's codes (block 0's three bits, or block 1's after block 0's '1111')
"""
import sys
import numpy as np
import w8lib as L
import x8lab as X

W, H = 64, 48
_cache = {}


def frame(bits, q, w=None, h=None):
    w, h = w or W, h or H
    key = (bits.rstrip('1'), q, w, h)
    if key not in _cache:
        if len(_cache) > 200000:
            _cache.clear()
        _cache[key] = X.frame(key[0], q, w, h)
    return _cache[key]


def order(w=W, h=H):
    """[(plane, y, x)] of 8x8 blocks in decoding order."""
    out = []
    for by in range(h // 8):
        for bx in range(w // 8):
            out.append((0, by * 8, bx * 8))
            if bx & 1 and by & 1:
                out.append((1, (by >> 1) * 8, (bx >> 1) * 8))
                out.append((2, (by >> 1) * 8, (bx >> 1) * 8))
    return out


ORDER = order()
NAME = ['%s%d' % ('YUV'[p], (y // 8) * ((W if p == 0 else W // 2) // 8) + x // 8) for p, y, x in ORDER]


def setsize(w, h):
    """Frames of w x h from here on (a small frame has fewer blocks after the one probed to go wrong on the 1s)."""
    global W, H, ORDER
    W, H = w, h
    ORDER = order(w, h)
    _cache.clear()


def first_diff(f, g):
    """The first block (decoding order index) where pictures f and g differ, or None."""
    for i, (p, y, x) in enumerate(ORDER):
        if not np.array_equal(f[p][y:y + 8, x:x + 8], g[p][y:y + 8, x:x + 8]):
            return i
    return None


def changed(bits, i, q, base=None):
    if base is None:
        base = frame(bits, q)
    if base is None:
        return 'nobase'
    b = bits[:i] + ('1' if bits[i] == '0' else '0') + bits[i + 1:]
    f = frame(b, q)
    if f is None:
        return 'broken'
    d = first_diff(base, f)
    return 'none' if d is None else d


STRICT = [True]  # the last bit of a block must change it (False: or change nothing, for clipped values)
WINDOW = [8]


def ends_at(bits, P, q, blk):
    """Whether block blk's bits end just before position P of bits (+ 1s): flipping bit P - 1 changes block blk
    (or, not STRICT, nothing), and no flip of the WINDOW bits from P on changes it or a block before it (a block's
    first bits can change nothing visible: an orientation choice whose predictions agree)."""
    full = bits + '1' * max(0, P + WINDOW[0] + 8 - len(bits))
    base = frame(full, q)
    if base is None:
        return None
    a = changed(full, P - 1, q, base)
    if not (a == blk or (a == 'none' and not STRICT[0])):
        return False
    seen = False
    for i in range(P, P + WINDOW[0]):
        c = changed(full, i, q, base)
        if isinstance(c, int):
            if c <= blk:
                return False
            seen = True
    return seen


def value(f, k):
    """Block k (decoding order) of picture f: its value if flat, else ('tex', mean)."""
    p, y, x = ORDER[k]
    b = f[p][y:y + 8, x:x + 8].astype(int)
    return int(b[0, 0]) if (b == b[0, 0]).all() else ('tex', round(float(b.mean()), 2))


import idct_fit as F
import w7model as M7

_BASIS = np.array([np.kron(M7._COS[:, v], M7._COS[:, u]) for v in range(8) for u in range(8)]).T  # pixel x coef


def coefs(f, k=0, pred=128, tries=3):
    """Block k's residual against a flat prediction read back as the integer coefficients Windows' transform
    (MPEG-2's reference one, idct_fit.mpeg2_ref) turns into it: {(v, u): value}, or None if no near rounding fits."""
    p, y, x = ORDER[k]
    r = f[p][y:y + 8, x:x + 8].astype(int) - pred
    est = np.linalg.solve(_BASIS, r.reshape(64).astype(float)).reshape(8, 8)
    c = np.round(est).astype(int)
    if np.array_equal(F.mpeg2_ref(c), r):
        return {(v, u): int(c[v, u]) for v in range(8) for u in range(8) if c[v, u]}
    big = sorted(((abs(est[v, u]), v, u) for v in range(8) for u in range(8) if abs(est[v, u]) > 0.6), reverse=True)[:6]
    import itertools
    for d in itertools.product(*[(0, -1, 1, -2, 2)[:tries + 2] for _ in big]):
        cc = c.copy()
        for (a, v, u), dd in zip(big, d):
            cc[v, u] += dd
        if np.array_equal(F.mpeg2_ref(cc), r):
            return {(v, u): int(cc[v, u]) for v in range(8) for u in range(8) if cc[v, u]}
    return None


def ac_mag(q, L):
    return 2 * q * L + ((q - 1) | 1)


PRED = {}  # block -> its 8x8 prediction, for sparse() (default flat 128)
FREE = [False]  # sparse(): AC magnitudes of any value, not only 2 q L + ((q - 1) | 1)


def sparse(f, q, k=0, pred=None, dc_step=None):
    """Block k's residual against its prediction (pred, PRED[k] or flat 128) as AC coefficients of the dequantised
    magnitudes 2 q L + ((q - 1) | 1) and a DC coefficient (any integer, or a multiple of dc_step): {(v, u): value}
    that Windows' transform turns exactly into it, the fewest coefficients first; None if none found."""
    if pred is None:
        pred = PRED.get(k, 128)
    p, y, x = ORDER[k]
    r = f[p][y:y + 8, x:x + 8].astype(int) - pred
    est = np.linalg.solve(_BASIS, r.reshape(64).astype(float)).reshape(8, 8)
    mags = [ac_mag(q, L) for L in range(1, 200)]
    if FREE[0]:   # any magnitude (a quantisation matrix): the estimate rounded, and its neighbours
        mags = list(range(2, 3000))
    cands = []
    for v in range(8):
        for u in range(8):
            e = est[v, u]
            if v == 0 and u == 0:
                if abs(e) > 0.5:
                    base = int(round(e))
                    opts = [base + d for d in (0, -1, 1, -2, 2)]
                    if dc_step:
                        opts = [int(round(e / dc_step)) * dc_step + d * dc_step for d in (0, -1, 1)]
                    cands.append(((0, 0), opts, abs(e)))
            elif abs(e) > 0.6 * mags[0]:
                m = min(mags, key=lambda m: abs(m - abs(e)))
                i = mags.index(m)
                opts = [int(np.sign(e)) * mags[j] for j in (i, i - 1, i + 1) if 0 <= j < len(mags)]
                cands.append(((v, u), opts, abs(e)))
    cands.sort(key=lambda c: -c[2])
    import itertools

    def test(vals):
        c = np.zeros((8, 8), int)
        for (pos, _, _), val in zip(cands, vals):
            c[pos] = val
        return np.array_equal(F.mpeg2_ref(c), r)

    first = [s[1][0] for s in cands]
    if cands and test(first):
        return {s[0]: v for s, v in zip(cands, first)}
    for i in range(len(cands)):
        for alt in cands[i][1][1:] + [0]:
            vals = first[:i] + [alt] + first[i + 1:]
            if test(vals):
                return {s[0]: v for s, v in zip(cands, vals) if v}
    for n in range(len(cands) + 1):
        for keep in itertools.combinations(range(len(cands)), n):
            sets = [cands[i] for i in keep]
            for vals in itertools.product(*[s[1] for s in sets]):
                c = np.zeros((8, 8), int)
                for (pos, _, _), val in zip(sets, vals):
                    c[pos] = val
                if np.array_equal(F.mpeg2_ref(c), r):
                    return {s[0]: int(val) for s, val in zip(sets, vals)}
        if n >= 4:
            break
    return None


NF_TAIL = '000' + '1' * 14  # (q 6-12) AC table 0, then 14 1s: one coefficient (an escape), last


def kind(hdr, S, q, blk=0, tail=NF_TAIL):
    """('final', value) if block blk ends right after hdr + S, ('ac', value) if it does after hdr + S + tail, else
    (None, None)."""
    bits = hdr + S
    if ends_at(bits, len(bits), q, blk):
        return 'final', value(frame(bits, q), blk)
    if tail is not None and ends_at(bits + tail, len(bits + tail), q, blk):
        return 'ac', value(frame(bits + tail, q), blk)
    return None, None


def walk_dc(hdr, q, blk=0, depth=20, max_extra=10, tail=NF_TAIL, log=False):
    """DC codes after hdr: [(code, kind, extra bits (-1: none, no sign), {extras+sign: value} for a few)]; prefixes
    left over."""
    out, left = [], []
    frontier = ['0', '1']
    while frontier:
        S = frontier.pop(0)
        k, v = kind(hdr, S, q, blk, tail)
        if k:
            out.append((S, k, -1, {'': v}))
            if log:
                print('  %-20s %s %s' % (S, k, v), flush=True)
            continue
        found = None
        for n in range(0, max_extra + 1):
            k0, v0 = kind(hdr, S + '0' * n + '0', q, blk, tail)
            if not k0:
                continue
            vals = {'0' * n + '0': v0}
            ok = True
            for e in ('1' * n + '0', '0' * n + '1', '1' * n + '1', ('01' * n)[:n] + '0', ('10' * n)[:n] + '1'):
                k1, v1 = kind(hdr, S + e, q, blk, tail)
                if k1 != k0:
                    ok = False
                    break
                vals[e] = v1
            if ok:
                found = (S, k0, n, vals)
            break
        if found:
            out.append(found)
            if log:
                print('  %-20s %s +%d bits, sign: %s' % (S, found[1], found[2], found[3]), flush=True)
            continue
        if len(S) < depth:
            frontier += [S + '0', S + '1']
        else:
            left.append(S)
    return out, left


def walk_ac(hdr, q, term, blk=0, depth=16, max_extra=8, log=False, read=True):
    """AC codes after hdr (block blk's DC and table bits): [(code, 'last'|'more', extra bits, {extras + sign:
    coefficients})], a code 'more' if block blk ends after it and term (a known last code); prefixes left over."""
    def kd(S):
        bits = hdr + S
        if ends_at(bits, len(bits), q, blk):
            return 'last', bits
        if ends_at(bits + term, len(bits + term), q, blk):
            return 'more', bits + term
        return None, None

    out, left = [], []
    frontier = ['0', '1']
    while frontier:
        S = frontier.pop(0)
        k, b = kd(S)
        if k:
            out.append((S, k, -1, {'': sparse(frame(b, q), q, blk) if read else None}))
            if log:
                print('  %-18s %s %s' % (S, k, out[-1][3]), flush=True)
            continue
        found = None
        for n in range(0, max_extra + 1):
            k0, b0 = kd(S + '0' * n + '0')
            if not k0:
                continue
            vals = {'0' * n + '0': b0}
            ok = True
            for e in ('1' * n + '0', '0' * n + '1', '1' * n + '1'):
                k1, b1 = kd(S + e)
                if k1 != k0:
                    ok = False
                    break
                vals[e] = b1
            if ok:
                found = (S, k0, n, {e: sparse(frame(b, q), q, blk) if read else None for e, b in vals.items()})
            break
        if found:
            out.append(found)
            if log:
                print('  %-18s %s +%d: %s' % (S, found[1], found[2], found[3]), flush=True)
            continue
        if len(S) < depth:
            frontier += [S + '0', S + '1']
        else:
            left.append(S)
    return out, left


SCAN0 = [(0, 0), (1, 0), (0, 1), (0, 2), (1, 1), (2, 0), (3, 0), (2, 1), (1, 2), (0, 3), (0, 4), (1, 3), (2, 2), (3, 1),
         (4, 0), (5, 0)]  # block 0's scan as far as measured (repeated run 0 codes)


def last_codes(hdr, q, blk=0, depth=9):
    """Codes that end block blk right after hdr: [(code, coefficients)] (a code's sign bit included)."""
    out, frontier = [], ['0', '1']
    while frontier:
        S = frontier.pop(0)
        b = hdr + S
        if ends_at(b, len(b), q, blk):
            out.append((S, sparse(frame(b, q), q, blk)))
            continue
        if len(S) < depth:
            frontier += [S + '0', S + '1']
    return out


def symbols(hdr, q, term, codes, blk=0, scan=None, known=None):
    """Every value of every class's extra bits (sign 0): [(code, extras, 'last'|'more', new coefficient {(v, u): value}
    or the coefficients if not one)], new coefficient = the one not in `known` (the coefficients hdr alone gives) and
    not term's."""
    base = sparse(frame(hdr + term, q), q, blk) if known is None else known
    out = []
    for c, k, n, _ in codes:
        for e in range(2 ** max(n, 0)) if n >= 0 else [None]:
            ex = '' if e is None else ub(e, n) + '0'
            b = hdr + c + ex + (term if k == 'more' else '')
            f = frame(b, q)
            if f is None:
                out.append((c, ex, k, 'broken'))
                continue
            end = ends_at(b, len(b), q, blk)
            co = sparse(f, q, blk)
            out.append((c, ex, k if end else k + '?', co))
    return out


CLIP = {}   # walk_ac2's fallback when sparse() fails: {'scan': scan, 'dc': DC coefficient, 'tails': {T: (run, value)}}


def clip_identify(f, q, blk, scan, dc, tail=None, maxlevel=64):
    """One coefficient at scan place r + 1 (and tail's at r + 2 + its run) read from a block that may clip: the
    (place, value) whose clip(prediction + transform) is the block exactly, or None."""
    p, y, x = ORDER[blk]
    blkpx = f[p][y:y + 8, x:x + 8].astype(int)
    pred = PRED.get(blk, 128)
    pred = np.full((8, 8), pred) if np.isscalar(pred) else pred
    ok = (blkpx > 0) & (blkpx < 255)
    for d in (dc, dc + 1, dc - 1, dc + 2, dc - 2):
        r = _clip_identify(blkpx, pred, ok, q, scan, d, tail, maxlevel)
        if r:
            return r
    return None


def _clip_identify(blkpx, pred, ok, q, scan, dc, tail, maxlevel):
    found = None
    for r in range(63):
        pos = scan[r + 1]
        c = np.zeros((8, 8), int)
        c[0, 0] = dc
        if tail:
            tr, tv = tail
            if r + 2 + tr > 63:
                continue
            c[scan[r + 2 + tr]] = tv
        base = F.mpeg2_ref(c)
        k = pos[0] * 8 + pos[1]
        bas = _BASIS[:, k].reshape(8, 8)
        resid = (blkpx - pred - base)[ok]
        bb = bas[ok]
        if (bb * bb).sum() < 1e-6:
            continue
        a = float((resid * bb).sum() / (bb * bb).sum())
        L = int(round((abs(a) - ((q - 1) | 1)) / (2 * q)))
        for LL in (L, L - 1, L + 1):
            if LL < 1 or LL > maxlevel:
                continue
            v = int(np.sign(a)) * ac_mag(q, LL)
            cc = c.copy()
            cc[pos] = v
            if np.array_equal(np.clip(pred + F.mpeg2_ref(cc), 0, 255), blkpx):
                if found and found != (pos, v):
                    return None   # two readings: undecided
                found = (pos, v)
    return found


def walk_ac2(hdr, q, T1, T2, blk=0, depth=17, log=False, start=('',), skip=()):
    """AC codes after hdr, each a code then a sign bit: [(code, 'last'|'more', (v, u), magnitude)] and the prefixes
    left at depth. A code is 'last' if block blk ends right after code + sign with one coefficient more than hdr
    gives, 'more' if it ends after code + sign + T1 and after code + sign + T2 (two different last codes) with the
    same coefficient for the code; its sign bit must negate that coefficient."""
    known = set(sparse(frame(hdr + T1, q), q, blk) or {}) - set(sparse(frame(hdr + T1, q), q, blk) or {})
    dc = {k: v for k, v in (sparse(frame(hdr + T1, q), q, blk) or {}).items() if k == (0, 0)}
    t1 = (set((sparse(frame(hdr + T1, q), q, blk) or {}).items()) - set(dc.items()))
    t2 = (set((sparse(frame(hdr + T2, q), q, blk) or {}).items()) - set(dc.items()))

    def own(b, extra, T=None):
        f = frame(b, q)
        if f is None:
            return None
        co = sparse(f, q, blk)
        if co is None and CLIP:
            tail = None
            if extra == 2:
                tail = CLIP['tails'][T]
            r = clip_identify(f, q, blk, CLIP['scan'], CLIP['dc'], tail)
            if r is None:
                return None
            co = {r[0]: r[1]}
            if tail:
                k = CLIP['scan'].index(r[0])
                co[CLIP['scan'][k + 1 + tail[0]]] = tail[1]
        if co is None:
            return None
        rest = {k: v for k, v in co.items() if k != (0, 0)}
        return rest if len(rest) == extra else None

    def classify(X):
        b = hdr + X
        if ends_at(b, len(b), q, blk):
            r = own(b, 1)
            return ('last', next(iter(r.items()))) if r else None
        b1 = b + T1
        if not ends_at(b1, len(b1), q, blk):
            return None
        r1 = own(b1, 2, T1)
        if not r1:
            return None
        b2 = b + T2
        if not ends_at(b2, len(b2), q, blk):
            return None
        r2 = own(b2, 2, T2)
        if not r2:
            return None
        common = set(r1.items()) & set(r2.items())
        if len(common) != 1:
            return None
        return 'more', next(iter(common))

    out, left = [], []
    frontier = list(start)
    while frontier:
        S = frontier.pop(0)
        if any(S.startswith(s) for s in skip):
            continue
        a = classify(S + '0')
        b = a and classify(S + '1')
        if a and b and a[0] == b[0] and a[1][0] == b[1][0] and a[1][1] == -b[1][1]:
            out.append((S, a[0], a[1][0], a[1][1]))
            if log:
                print('  %-18s %-4s %s %+d' % (S, a[0], a[1][0], a[1][1]), flush=True)
            continue
        if len(S) < depth:
            frontier += [S + '0', S + '1']
        else:
            left.append(S)
    return out, left


def ub(v, n):
    return format(v, '0%db' % n) if n > 0 else ''


def kraft(codes):
    return sum(2.0 ** -len(c) for c, *_ in codes)


if __name__ == '__main__' and sys.argv[1] == 'dc':
    import time
    q, t = int(sys.argv[2]), int(sys.argv[3])
    blk = int(sys.argv[4]) if len(sys.argv) > 4 else 0
    hdr = '1' + L.ub(t, 3) if blk == 0 else '1' + '111' + '1' + L.ub(t, 3)
    t0 = time.time()
    codes, left = walk_dc(hdr, q, blk, log=True)
    print('%d codes, kraft %.6f, left %s, %.0f s, %d frames' % (len(codes), kraft(codes), left[:8], time.time() - t0,
                                                                 len(_cache)))
