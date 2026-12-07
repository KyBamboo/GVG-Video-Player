# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the macroblock mode codes of interlaced frame P pictures (MBMODETAB 0-3, 4MVSWITCH 0 and 1) through Windows'
decoder, each code's meaning read from the output. The macroblock under test is the picture's last (5, 5), its
neighbours skipped, so its vectors are the differences coded.

A string is tried as each kind, its continuation built from what's known so far:
  1mv       one vector (data/imv_codes.json), no coefficients: the prediction of that vector, two vectors tried
  2mv, 4mv, 4mvf   field vectors (two), four frame vectors, four field vectors: random continuations, every one showing
            such a prediction
  ...+cbp   one vector of 2 pels left, then a coded block pattern code Q (strings tried in turn), then a DC coefficient
            for every block: the prediction with flat offsets on the blocks the pattern names, as blocks by frame or by
            field; which of those it is, is the transform
  intra     a FIELDTX bit, Q, an AC prediction bit and DC codes: flat blocks
The patterns found with each Q are the start of data/icbp_codes.json (ifp_cbp.py walks those tables).

  python ifp_mode.py [--four 0|1] [--tab T]      writes data/imbmode_codes.json
"""
import json, os, sys, time, itertools
import numpy as np
import ifp as F, ifp_mv as M, iscan as S

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, 'data', 'imbmode_codes.json')
MV = json.load(open(M.OUT))
LX, LY = F.MBW - 1, F.MBH - 1

def mv_bits(dx, dy, tab=0):
    codes = {tuple(v): c for c, v in MV[str(tab)].items() if v[0] != 'esc'}
    s = ''
    cls = []
    for v in (dx, dy):
        c = abs(v).bit_length()
        cls.append(c)
    s = codes[tuple(cls)]
    for v, c in zip((dx, dy), cls):
        if c:
            s += F.ub(abs(v) - M.OFFSET[c], c - 1) + ('1' if v < 0 else '0')
    return s

def last(bits, pad='0', **hdr):
    return F.p_frame(bits, pad=pad, mx=LX, my=LY, **hdr)

def pred_mb(mv):
    return F.predict(mv, LX * 16, LY * 16)

def is_1mv(P, hdr):
    for mv in ((-8, 0), (5, -3)):
        f = last(P + mv_bits(*mv), **hdr)
        if F.broken(f) or not np.array_equal(F.mb_of(f, LX, LY), pred_mb(mv)):
            return False
    return True

TAILS = [''.join(np.random.default_rng(11 + k).choice(['0', '1'], 60)) for k in range(6)]

def tail_kind(P, hdr):
    """What every random continuation shows at (2, 2), if it's the same kind each time: 2mv, 4mv or 4mvf."""
    kinds = set()
    for t in TAILS:
        f = F.p_frame(P + t, **hdr)
        if F.broken(f):
            return None
        if F.find_mv(f):
            kinds.add('1mv')
            continue
        fm = F.find_field_mvs(f)
        if fm[0] and fm[1]:
            kinds.add('2mv')
            continue
        if all(F.find_mv(f, block=b) for b in range(4)):
            kinds.add('4mv')
            continue
        if all(field_half(f, b) for b in range(4)):
            kinds.add('4mvf')
            continue
        return None
    kinds.discard('1mv')  # (field or block vectors that happen to agree)
    return kinds.pop() if len(kinds) == 1 else None

def field_half(f, n):
    """Whether the 8 x 8 field half n (0 top left, 1 top right, 2 bottom left, 3 bottom right) of the macroblock at (2, 2)
    is a prediction from the reference's same field."""
    bottom, right = n >> 1, n & 1
    lines = f[0][F.MY * 16 + bottom:F.MY * 16 + 16:2, F.MX * 16 + right * 8:F.MX * 16 + right * 8 + 8].astype(np.int64)
    key = ('field', bottom, 0)
    if F._field_cache.get(key) is None:
        F._field_cache[key] = F._phases_of(F.setup()[2][0][bottom::2], 0)
    from numpy.lib.stride_tricks import sliding_window_view as win
    for ph in F._field_cache[key].values():
        a = ph[F.MY * 8 + 4:F.MY * 8 + 76 + 8, F.MX * 16 + right * 8 + 4:F.MX * 16 + right * 8 + 76 + 8]
        if (win(a, (8, 8)) == lines).all(axis=(2, 3)).any():
            return True
    return False

# a DC coefficient of an inter block: run 0, level 3, the last, in the high rate inter table (TRANSACFRM 0, PQINDEX 5)
_pos0 = S.chroma_codes.__code__ and None
def dc_code():
    import json as _j
    sc = _j.load(open(os.path.join(HERE, 'data', 'scans.json')))
    import vc1tables as T
    pos0 = tuple(T.scan_from(sc['normal'], tuple(sc['normal_first']))[1])
    ac = _j.load(open(os.path.join(HERE, 'data', 'ac_codes.json')))
    return next(c for c, e in ac['hr_inter']['codes'].items() if e[0] == 1 and tuple(e[1]) == pos0 and e[2] == 3) + '0'

DC3 = dc_code()

def offsets(f, mv):
    """The output's macroblock against the prediction: (pattern, layout) if each block is flat-offset or unchanged, frame
    or field blocks for luma; None otherwise."""
    if F.broken(f):
        return None
    y = F.mb_of(f, LX, LY) - pred_mb(mv)
    ref = F.setup()[2]
    cx, cy = LX * 8 + (mv[0] >> 3), LY * 8 + (mv[1] >> 3)
    chroma = [f[c][LY * 8:LY * 8 + 8, LX * 8:LX * 8 + 8].astype(np.int64) - ref[c][cy:cy + 8, cx:cx + 8].astype(np.int64) for c in (1, 2)]
    for layout in ('frame', 'field'):
        blocks = []
        for b in range(4):
            if layout == 'frame':
                blocks.append(y[(b >> 1) * 8:(b >> 1) * 8 + 8, (b & 1) * 8:(b & 1) * 8 + 8])
            else:
                blocks.append(y[(b >> 1)::2, (b & 1) * 8:(b & 1) * 8 + 8])
        blocks += chroma
        pat = 0
        ok = True
        for i, b in enumerate(blocks):
            if b.min() != b.max():
                ok = False
                break
            if b[0, 0] != 0:
                pat |= 1 << (5 - i)
        if ok:
            return pat, layout
    return None

QS = [''.join(b) for n in range(1, 6) for b in itertools.product('01', repeat=n)]

def cbp_kind(P, hdr):
    """With one vector, then each Q: the patterns shown (Q: (pattern, layout)), if any Q shows one with a pattern."""
    mv = (-8, 0)
    found = {}
    for Q in QS:
        if any(Q.startswith(k) for k in found):
            continue
        r = [offsets(last(P + mv_bits(*mv) + Q + DC3 * 6, pad=pad, **hdr), mv) for pad in '01']
        if r[0] and r[0] == r[1] and r[0][0]:
            found[Q] = r[0]
    return found

def walk(four, tab, maxlen=9):
    hdr = dict(four=four, mbmodetab=tab)
    codes, t0 = {}, time.time()
    cbp_seen = {}
    frontier = ['0', '1']
    while frontier:
        P = frontier.pop(0)
        kind = None
        if is_1mv(P, hdr):
            kind = '1mv'
        else:
            kind = tail_kind(P, hdr)
            if kind is None:
                found = cbp_kind(P, hdr)
                if found:
                    layouts = {v[1] for v in found.values()}
                    kind = '1mv+cbp ' + '/'.join(sorted(layouts))
                    cbp_seen[P] = {q: list(v) for q, v in found.items()}
        if kind:
            codes[P] = kind
            print('  4mvswitch %d table %d: %-10s %s %s' % (four, tab, P, kind, cbp_seen.get(P, '')), flush=True)
            continue
        if len(P) < maxlen:
            frontier += [P + '0', P + '1']
        else:
            codes[P] = '?'
            print('  4mvswitch %d table %d: %-10s unknown' % (four, tab, P), flush=True)
    print('4mvswitch %d table %d: %d codes, kraft %.4f, %.0f s' % (four, tab, len(codes), sum(2.0 ** -len(c) for c in codes), time.time() - t0), flush=True)
    return codes, cbp_seen

if __name__ == '__main__':
    a = sys.argv[1:]
    fours = [int(a[a.index('--four') + 1])] if '--four' in a else [0, 1]
    tabs = [int(a[a.index('--tab') + 1])] if '--tab' in a else [0, 1, 2, 3]
    data = json.load(open(OUT)) if os.path.exists(OUT) else {}
    for four in fours:
        for tab in tabs:
            codes, cbp = walk(four, tab)
            data['%d%d' % (four, tab)] = {'codes': codes, 'cbp': cbp}
            json.dump(data, open(OUT, 'w'), indent=0)
