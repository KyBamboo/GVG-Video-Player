# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 key frames, a model from the measurements in README "X8" (no other decoder's code or tables): it decodes
a frame's X8 bits into pictures, and the same code, given a random source instead of bits, chooses symbols and
writes the bits for them (a random-frame generator whose expected pictures are the model's).

Covered so far: q 6-12, frame bit 0 = 0 (no quantisation matrix), the stream's loop filter off. Cases not yet
measured raise Unknown so a generator can steer round them.

  m = X8Model(w, h, q, rng=random.Random(1)); m.run(); m.bits -> the X8 bits after the flag; m.planes -> Y, U, V
  X8Model(w, h, q, bits=...).run() decodes
"""
import os, json
import numpy as np
import w8lib as L
import idct_fit as F
import x8_pred5_exact as PX

D = lambda n: json.load(open(os.path.join(L.DATA, n)))
TAB = D('x8_tables.json')
SCANS = {k: [tuple(p) for p in v] for k, v in TAB['scans'].items()}
SCAN_OF = {p: s for s, ps in (('A', (0, 5, 6, 7)), ('B', (1, 4, 8, 11)), ('C', (2, 3, 9, 10))) for p in ps}
ROWS = {0: list(range(12)), 1: [1, 0, 2, 3, 4, 11, 8, 6, 5, 7, 9, 10], 2: [2, 0, 1, 4, 3, 10, 9, 6, 5, 7, 8, 11]}


def _chroma_inside(m, e, cy, cx):
    """x8_chroma_inside.py: the class of the macroblock's top-left luma block, if the edge range reaches the chroma step."""
    rg = int(np.ptp(np.concatenate([e['L'], e['T'][:8]])))
    return m.pclass[(2 * cy, 2 * cx)] if rg >= m.q + ((m.q + 3) >> 3) else 0


HYP = dict(bit0_odds=0.0, qm_luma=lambda raw: raw >= 3, qm_chroma=True, range_top=8, interior_nocode=lambda row: (0, 3, 4)[row], chroma_inside=_chroma_inside,
           flat_inside=lambda e: (int(e['L'].sum()) + int(e['T'][:8].sum()) + 8) >> 4,
           lf_order='hv', lf_chroma_q=lambda q, m: q,
           row12={0: 0, 1: 2, 2: 1}, row12_hq={0: 1, 1: 1, 2: 1}, idct=None,
           code_first=False, flat_code='use', flat_code_pred=lambda r: r, flat_code_class=True,
           dc_refine=lambda lv, x: 0 if lv == 0 else (-1 if lv < 0 else 1) * (2 * abs(lv) - x),
           lf_skip_v=lambda zero, p: zero and p in (0, 1), lf_skip_h=lambda zero, p: zero and p in (0, 2))


# the DC's AC terms (x8_accomp_fit.py, x8_accomp_both.py, x8_accomp_both2.py): t = (c D + 2^15) >> 16 added
ROWT = [((0, 1), -6269), ((0, 3), -708), ((0, 5), -172), ((0, 7), -73)]
BOTH = [(((0, 1), (1, 0)), -3811), (((1, 1),), 1084), (((0, 3), (3, 0)), -506), (((0, 2), (2, 0)), -487),
        (((0, 5), (5, 0)), -173), (((0, 4), (4, 0)), -135), (((1, 2), (2, 1), (1, 3), (3, 1)), 135),
        (((0, 6), (6, 0)), -61), (((1, 5), (5, 1)), 61), (((0, 7), (7, 0)), -42), (((1, 4), (4, 1), (4, 4)), 42)]
COMP = {'row': ROWT, 'col': [((u, v), c) for (v, u), c in ROWT], 'both': [(p, c) for ps, c in BOTH for p in ps]}
COMP_OF = {6: None, 8: None, 1: 'row', 3: 'row', 7: 'row', 2: 'col', 4: 'col', 9: 'col', 0: 'both', 5: 'both', 10: 'both', 11: 'both'}


def _w16(v):
    return ((v + 32768) & 0xFFFF) - 32768


def idct16(c):
    """MPEG-2's reference transform with the row pass's results kept in 16 bits (wrapping), as Windows' X8 path does
    (x8_fuzz at q 22: a large chroma DC flips whole columns to the other extreme)."""
    if not np.any(c.reshape(64)[1:]):     # DC only: no transform, no wrapping (x8_fuzz at q 31)
        return np.full((8, 8), (int(c[0, 0]) + 4) >> 3)
    rows = [[_w16(v) for v in F.mpeg2_ref_1d_row([int(v) for v in r])] for r in c]
    cols = [F.mpeg2_ref_1d_col([rows[y][x] for y in range(8)]) for x in range(8)]
    return np.array([[cols[x][y] for x in range(8)] for y in range(8)])


def compensate(c, pred_no):
    kind = COMP_OF[pred_no]
    if kind:
        D = int(c[0, 0])
        for p, k in COMP[kind]:
            c[p] += (k * D + 32768) >> 16


QM = [256] + [t[0] if t else 256 for t in D('x8_qmatrix_T.json')[1:]]   # x8_qmatrix2.py: by scan place


def reconstruct(pred, flat, pred_no, lv, final, coefs, m, q, scan, corner, qm=False):
    """pred: the 8x8 prediction (flat: solid P); the block's pixels."""
    if final and flat and abs(lv) <= 1:
        P = int(pred[0, 0])
        v = ((lv + ((P * (65536 // m) + 4096) >> 13)) * m + 4) >> 3
        return np.full((8, 8), min(255, max(0, v)))
    c = np.zeros((8, 8), int)
    c[0, 0] = m * lv
    if abs(lv) >= 2 and not corner:
        compensate(c, pred_no)
    for pos, l in coefs:
        v = (2 * q * abs(l) + ((q - 1) | 1)) * (1 if l > 0 else -1)
        if qm:
            v = (v * QM[pos]) >> 8          # the signed value shifted (x8_fuzz)
        c[scan[pos]] += v
    return np.clip(pred + HYP['idct'](c), 0, 255)

class Unknown(Exception):
    pass


def ub(v, n):
    return format(v, '0%db' % n) if n else ''


class Coder:
    """Reads bits, or (rng given) writes the bits of symbols chosen at random."""

    def __init__(self, bits=None, rng=None):
        self.bits, self.pos, self.rng, self.out = bits, 0, rng, []

    def read(self, n, choose=None):
        if self.rng is not None:
            v = choose(self.rng) if choose else self.rng.randrange(1 << n)
            self.out.append(ub(v, n))
            return v
        s = self.bits[self.pos:self.pos + n]
        if len(s) < n:
            raise EOFError
        self.pos += n
        return int(s, 2) if n else 0

    def vlc(self, codes, choose=None):
        """codes: {bits: symbol}; returns the symbol."""
        if self.rng is not None:
            items = list(codes.items())
            b, s = choose(self.rng, items) if choose else self.rng.choice(items)
            self.out.append(b)
            return s
        cur = ''
        while True:
            if self.pos >= len(self.bits):
                raise EOFError
            cur += self.bits[self.pos]
            self.pos += 1
            if cur in codes:
                return codes[cur]
            if len(cur) > 32:
                raise ValueError('no code')

    def written(self):
        return ''.join(self.out)


def _ac_vlc(t):
    """{bits: ('sym', last, run, level) | ('esc', nbits) | ('dead',)}"""
    v = {c: ('sym', last, run, lv) for c, last, run, lv in t['codes']}
    v[t['esc4']] = ('esc', 4)
    v[t['esc7']] = ('esc', 7)
    for d in t['dead']:
        v[d] = ('dead',)
    return v


AC = {s: {int(k): _ac_vlc(t) for k, t in tabs.items()} for s, tabs in TAB['ac'].items()}
ORIENT = {s: {k: {c: sym for sym, c in enumerate(v)} for k, v in tabs.items()} for s, tabs in TAB['orient'].items()}


def _dc_vlc(rows):
    return {b: (k == 'final', lv) for b, k, lv in rows}


DC_LQ = {int(t): _dc_vlc(r) for t, r in D('x8_dc_lq_full.json').items()} if os.path.exists(os.path.join(L.DATA, 'x8_dc_lq_full.json')) else {}
DC_HQ = {int(t): _dc_vlc(r) for t, r in D('x8_dc_hq_full.json').items()} if os.path.exists(os.path.join(L.DATA, 'x8_dc_hq_full.json')) else {}


def deblock(P, by, bx, q, zero, pred_no):
    """x8_loop*.py, x8lf.py: right after a block is decoded, the edge above it, then the one to its left (each
    unless the block has no residual and a prediction that continues across that edge: 0 or 2 above, 0 or 1 left)."""
    import x8lf
    y0, x0 = by * 8, bx * 8
    for kind in HYP['lf_order']:
        if kind == 'v' and bx and not HYP['lf_skip_v'](zero, pred_no):
            P[y0:y0 + 8, x0 - 5:x0 + 5] = x8lf.edge(P[y0:y0 + 8, x0 - 5:x0 + 5].T, q).T
        if kind == 'h' and by and not HYP['lf_skip_h'](zero, pred_no):
            P[y0 - 5:y0 + 5, x0:x0 + 8] = x8lf.edge(P[y0 - 5:y0 + 5, x0:x0 + 8], q)


class X8Model:
    def __init__(self, w, h, q, bits=None, rng=None, odds=None, loop=False):
        if not 1 <= q <= 31:
            raise Unknown('q %d' % q)
        self.w, self.h, self.q = w, h, q
        self.hq = q >= 13      # from q 13 the DC, AC and orientation tables are other sets
        self.lowq = q < 6      # below 6 every level has a bit more (x8_lowq_*.py)
        self.DC = DC_HQ if self.hq else DC_LQ
        self.loop = loop
        self.c = Coder(bits, rng)
        self.rng = rng
        self.odds = odds or {}
        self.bw, self.bh = ((w + 15) // 16) * 2, ((h + 15) // 16) * 2
        self.Y = np.zeros((self.bh * 8, self.bw * 8), int)
        self.U = np.zeros((self.bh * 4, self.bw * 4), int)
        self.V = np.zeros((self.bh * 4, self.bw * 4), int)
        self.count = {}      # (by, bx) -> AC codes read
        self.pclass = {}     # (by, bx) -> 1 horizontal, 2 vertical, 0 other
        self.dc_table = {}   # mode -> table
        self.ac_table = {}   # mode -> table
        self.orient_table = None

    # -- syntax helpers
    def table3(self, store, mode):
        if mode not in store:
            ok = HYP.get('dc_tables') if store is self.dc_table else None
            store[mode] = self.c.read(3, (lambda r: r.choice(ok)) if ok else None)
        return store[mode]

    def dc(self, mode):
        t = self.table3(self.dc_table, mode)
        if t not in self.DC:
            raise Unknown('DC table %d' % t)
        DC_LQ = self.DC
        if self.rng is not None:
            want_final = self.rng.random() < self.odds.get('final', 0.4)
            span = self.odds.get('dc_span', 40)
            zero = self.rng.random() < self.odds.get('zero', 0)      # a final level 0 (no residual at all)
            def choose(r, items):
                if zero:
                    return [it for it in items if it[1] == (True, 0)][0]
                pool = [it for it in items if it[1][0] == want_final and it[1][1] is not None and abs(it[1][1]) <= span]
                return r.choice(pool)
            final, lv = self.c.vlc(DC_LQ[t], choose)
            if self.lowq:
                lv = self._dc_refine(lv, 0 if zero else None)
            return final, lv
        final, lv = self.c.vlc(DC_LQ[t])
        return (final, self._dc_refine(lv)) if self.lowq else (final, lv)

    def _dc_refine(self, lv, force=None):
        """below q 6 (x8_lowq_dc2.py): a bit X after the DC code; the level is sign (2 |L| - X), L = 0 counted positive"""
        x = self.c.read(1, (lambda r: force) if force is not None else None)
        return HYP['dc_refine'](lv, x)

    def ac_codes(self, mode, est):
        """The AC symbols of a block: [(run, level)] in order (levels signed)."""
        out, n, pos = [], 0, 0
        if self.rng is not None:
            kmax = self.rng.randrange(1, self.odds.get('max_codes', 6) + 1)
        while True:
            n += 1
            if mode == 2 and n >= est:
                mode = 3
            t = self.table3(self.ac_table, mode)
            setname = ('hq_' if self.hq else 'lq_') + ('m0' if mode in (0, 1) else 'b0')
            vlc = AC[setname][t]
            if self.rng is not None:
                last_wanted = n >= kmax
                room = 63 - pos
                def choose(r, items):
                    pool = [it for it in items if it[1][0] == 'sym' and it[1][1] == last_wanted and it[1][2] + 1 <= room
                            and (last_wanted or it[1][2] + 2 <= room) and it[1][3] <= self.odds.get('max_level', 4)
                            and it[1][2] <= self.odds.get('max_run', 6)]
                    if not pool:
                        pool = [it for it in items if it[1][0] == 'sym' and it[1][1] and it[1][2] + 1 <= room]
                    return r.choice(pool)
                sym = self.c.vlc(vlc, choose)
            else:
                sym = self.c.vlc(vlc)
            if sym[0] == 'dead':
                raise ValueError('unusable code')
            if sym[0] == 'esc':
                lv = self.c.read(sym[1]) + 1
                run = self.c.read(6)
                last = self.c.read(1)
            else:
                _, last, run, lv = sym
            if self.lowq:          # below q 6 (x8_lowq_esc.py): a bit R before the sign, the level 2 L - 1 + R
                lv = 2 * lv - 1 + self.c.read(1)
            sign = self.c.read(1)
            pos += run + 1
            if pos > 63:
                raise ValueError('past 63')
            out.append((pos, -lv if sign else lv))
            if last:
                return out, n

    # -- prediction context
    def edges(self, plane, by, bx, nbw):
        """L, L6, T (16), T6, C around block (by, bx) of a plane, missing parts filled as measured."""
        y0, x0 = by * 8, bx * 8
        have_l, have_t = bx > 0, by > 0
        L = plane[y0:y0 + 8, x0 - 1] if have_l else None
        L6 = plane[y0:y0 + 8, x0 - 2] if have_l else None
        if have_t:
            T = plane[y0 - 1, x0:x0 + 16].copy()
            T6 = plane[y0 - 2, x0:x0 + 16].copy()
            if bx + 1 >= nbw:             # right edge: the last pixel above repeated
                T = np.concatenate([plane[y0 - 1, x0:x0 + 8], np.full(8, plane[y0 - 1, x0 + 7])])
                T6 = np.concatenate([plane[y0 - 2, x0:x0 + 8], np.full(8, plane[y0 - 2, x0 + 7])])
        if not have_t and not have_l:
            return None
        if not have_t:
            m = (int(L.sum()) + 4) >> 3
            T, T6, C = np.full(16, m), np.full(16, m), m
        elif not have_l:
            m = (int(T[:8].sum()) + 4) >> 3
            L, L6, C = np.full(8, m), np.full(8, m), m
        else:
            C = plane[y0 - 1, x0 - 1]
        return dict(L=np.asarray(L).astype(int), L6=np.asarray(L6).astype(int), T=np.asarray(T).astype(int),
                    T6=np.asarray(T6).astype(int), C=int(C))

    def luma_range(self, e, by, bx):
        if by == 0:
            return int(e['L'].max() - e['L'].min())
        if bx == 0:
            return int(e['T'][:8].max() - e['T'][:8].min())
        px = np.concatenate([e['L'], e['T'][:8]])     # x8_fuzz: the corner is not in it
        return int(px.max() - px.min())

    def est(self, by, bx):
        if by == 0 and bx == 0:
            return 16
        if by == 0:
            return self.count[(by, bx - 1)]
        if bx == 0:
            return self.count[(by - 1, bx)]
        e = min(self.count[(by, bx - 1)], self.count[(by - 1, bx)])
        if bx & by:
            e = min(e, self.count[(by - 1, bx - 1)])
        return e

    def row(self, by, bx):
        if by == 0:
            return 1
        if bx == 0:
            return 2
        a, b, c = self.pclass[(by - 1, bx)], self.pclass[(by, bx - 1)], self.pclass[(by - 1, bx - 1)]
        if b == 1:
            return 1
        if a == 2:
            return 2
        if (a, b) == (1, 2):
            return HYP['row12_hq' if self.hq else 'row12'][c]
        return 0

    def orient(self):
        n = 1 if self.hq else 2
        if self.orient_table is None:
            self.orient_table = ub(self.c.read(n), n)
        return self.c.vlc(ORIENT['hq' if self.hq else 'lq'][self.orient_table])

    # -- blocks
    def luma(self, by, bx):
        est = self.est(by, bx)
        e = self.edges(self.Y, by, bx, self.bw)
        raw, pred_no = 0, 0
        if e is None:
            flat, pred = True, np.full((8, 8), 128)
        else:
            rg = self.luma_range(e, by, bx)
            flat = rg < 3 and not (HYP['code_first'] and rg >= 2 * self.q)     # (only at q 1 can both hold)
            if flat:
                pred = np.full((8, 8), self.flat_value(e, by, bx))
                if HYP['flat_code'] and rg >= 2 * self.q:      # (only at q 1: x8_q1_range2.py)
                    r = self.orient()
                    if HYP['flat_code'] == 'use':
                        raw = r
                        pred_no = HYP['flat_code_pred'](r)    # the DC terms' and the scan's type: the symbol itself
                if (by, bx) in HYP.get('force', {}):             # (probes: textured with a prediction forced)
                    flat = False
                    pred_no = HYP['force'][(by, bx)]
                    pred = np.array([[PX.F[pred_no](e, y, x) for x in range(8)] for y in range(8)])
            else:
                if rg >= 2 * self.q:
                    raw = self.orient()
                    pred_no = ROWS[self.row(by, bx)][raw]
                else:
                    pred_no = 0 if not (by and bx) or rg < self.q else HYP['interior_nocode'](self.row(by, bx))
                pred_no = HYP.get('force', {}).get((by, bx), pred_no)      # (probes: a prediction forced)
                pred = np.array([[PX.F[pred_no](e, y, x) for x in range(8)] for y in range(8)])
        final, lv = self.dc(0 if est == 0 else 1)
        coefs, n = [], 0
        if not final:
            mode = 0 if raw > 4 else (2 if est > 1 else 3)
            coefs, n = self.ac_codes(mode, est)
        out = reconstruct(pred, flat, pred_no, lv, final, coefs, self.q, self.q, SCANS[SCAN_OF[pred_no]], e is None,
                          qm=self.qmatrix and HYP['qm_luma'](raw))
        self.Y[by * 8:by * 8 + 8, bx * 8:bx * 8 + 8] = out
        self.count[(by, bx)] = n
        self.pclass[(by, bx)] = 0 if flat and not HYP['flat_code_class'] else 1 if pred_no == 1 else 2 if pred_no == 2 else 0
        if self.loop:
            deblock(self.Y, by, bx, self.q, not flat and final and lv == 0, pred_no)

    def flat_value(self, e, by, bx):
        """x8_flat5.py: 19 pixels, the left column, the corner and the first 10 above (missing ones filled)."""
        s = int(e['L'].sum()) + int(e['C']) + int(e['T'][:10].sum())
        return ((s + 9) * 6899) >> 17

    def chroma(self, plane, cy, cx):
        e = self.edges(plane, cy, cx, self.bw // 2)
        m = self.q + ((self.q + 3) >> 3)
        pred_no = 0
        if e is None:
            flat, pred = True, np.full((8, 8), 128)
        else:
            if cy == 0:
                rg = int(e['L'].max() - e['L'].min())
                flat = rg < 3
                pred_no = 1 if rg >= m else 0
            elif cx == 0:
                rg = int(e['T'][:8].max() - e['T'][:8].min())
                flat = rg < 3
                pred_no = 2 if rg >= m else 0
            else:
                px = np.concatenate([e['L'], e['T'][:8]])
                flat = int(px.max() - px.min()) < 3
                pred_no = HYP['chroma_inside'](self, e, cy, cx)
            if flat:
                pred_no = 0
                pred = np.full((8, 8), self.flat_value(e, cy, cx))
            else:
                pred = np.array([[PX.F[pred_no](e, y, x) for x in range(8)] for y in range(8)])
        final, lv = self.dc(2)
        coefs = []
        if not final:
            coefs, n = self.ac_codes(1, 64)
        out = reconstruct(pred, flat, pred_no, lv, final, coefs, m, self.q, SCANS[SCAN_OF[pred_no]], e is None,
                          qm=self.qmatrix and HYP['qm_chroma'])
        plane[cy * 8:cy * 8 + 8, cx * 8:cx * 8 + 8] = out
        if self.loop:
            deblock(plane, cy, cx, HYP['lf_chroma_q'](self.q, m), not flat and final and lv == 0, pred_no)

    def run(self):
        self.qmatrix = self.c.read(1, lambda r: int(r.random() < HYP['bit0_odds']))
        for by in range(self.bh):
            for bx in range(self.bw):
                self.luma(by, bx)
                if bx & 1 and by & 1:
                    self.chroma(self.U, by >> 1, bx >> 1)
                    self.chroma(self.V, by >> 1, bx >> 1)
        self.bits = self.c.written() if self.rng is not None else None
        return self















HYP['idct'] = idct16
