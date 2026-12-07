# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random hand-built interlaced field pairs (FCM 11), Windows' decoder against GVG's, as ifuzz.py does for interlaced
frames. The pair's header and the fields' layout as flab.py has them.

  python ffuzz.py [CONFIG ...] [--seed N] [--seeds N] [--frames N] [--size WxH]
"""
import sys
import numpy as np
import wmvlib as W, compare_frames as C, ifuzz as Z, flab as FL

ub = Z.ub
CBP_I = Z.CBP_I

class FGen(Z.IGen):
    def __init__(self, *a, **kw):
        super().__init__(*a, **kw)
        self.col = {}
        self.refdist = 0
        self.bfrac = 0

    def field_rows(self, parity):
        return ((self.h + 1 - parity) // 2 + 15) // 16

    def i_field(self, parity):
        """An I (or BI) field: its header from PQINDEX, its macroblocks."""
        self.esc_set = False
        self.dq = None
        c = self.c
        full = self.mbh
        self.mbh = self.field_rows(parity)
        n = self.mbw * self.mbh
        s = self.pquant()
        acpred = [self.r(2) if c.get('acp', -1) < 0 else c['acp'] for _ in range(n)]
        bits, araw = self.plane(acpred)
        s += bits
        self.over = None
        if c['overlap'] and self.q <= 8:
            k = self.r(3)
            s += ['0', '10', '11'][k]
            if k == 2:
                ov = [self.r(2) for _ in range(n)]
                bits2, raw2 = self.plane(ov)
                s += bits2
                self.over = (ov, raw2)
        ac, ac2 = self.r(3), self.r(3)
        self.dctab = self.r(2)
        s += ['0', '10', '11'][ac] + ['0', '10', '11'][ac2] + str(self.dctab)
        if c['dquant']:
            s += self.vopdquant()
        sy = self.set_names(ac2)[0]
        sc = self.set_names(ac)[1]
        coded = {}
        for mby in range(self.mbh):
            for mbx in range(self.mbw):
                k = mby * self.mbw + mbx
                pat = self.r(c.get('pat', 64))
                s += CBP_I[pat]
                if araw:
                    s += str(acpred[k])
                if self.over and self.over[1]:
                    s += str(self.over[0][k])
                bits, q = self.mquant(mbx, mby)
                s += bits
                for i in range(6):
                    bit = pat >> (5 - i) & 1
                    if i < 4:
                        bx, by = 2 * mbx + (i & 1), 2 * mby + (i >> 1)
                        a, cc, b = coded.get((bx - 1, by), 0), coded.get((bx, by - 1), 0), coded.get((bx - 1, by - 1), 0)
                        bit ^= a if b == cc else cc
                        coded[(bx, by)] = bit
                    s += self.dc(i >= 4, q)
                    if bit:
                        s += self.coefs(sc if i >= 4 else sy, 63)
        self.mbh = full
        return s

    def imv_v(self, tab):
        """A vector difference's bits and value (the escape's raw, taken modulo the range)."""
        codes = Z.IMV[tab]
        if self.c.get('esc') and self.r(12) == 0:
            m = self.imvr
            kx, ky = 9 + m + (m >> 1), 8 + m
            x, y = self.r(1 << kx), self.r(1 << ky)
            return codes['esc'] + ub(x, kx) + ub(y, ky), (x, y)
        mx = self.c.get('mvclass', 3)
        while True:
            cx, cy = self.r(mx + 1), self.r(min(mx, 7) + 1)
            if cx or cy:
                break
        s = codes[(cx, cy)]
        v = []
        for k, c in enumerate((cx, cy)):
            if not c:
                v.append(0)
                continue
            ext = (self.dmvr >> k) & 1
            e = self.r(1 << (c - 1 + ext))
            neg = self.r(2)
            s += ub(e, c - 1 + ext) + str(neg)
            m = ((1 << c) - 1 if ext else 1 << (c - 1)) + e
            v.append(-m if neg else m)
        return s, tuple(v)

    def imv2_v(self, tab):
        """With two references (data/fmv2_codes.json): bits, value, the reference flag (1 the one not predicted)."""
        codes = FMV2[tab]
        if self.c.get('esc') and self.r(12) == 0:
            m = self.imvr
            kx, ky = 9 + m + (m >> 1), 8 + m
            x, y = self.r(1 << kx), self.r(1 << ky)
            return codes['esc'] + ub(x, kx) + ub(y, ky), (x, (y + (y & 1)) >> 1), y & 1
        mx = self.c.get('mvclass', 3)
        while True:
            cx, cy, flag = self.r(mx + 1), self.r(min(mx, 6) + 1), self.r(2)
            if cx or cy or flag:
                break
        s = codes[(cx, 2 * cy + flag)]
        v = []
        for k, c in enumerate((cx, cy)):
            if not c:
                v.append(0)
                continue
            ext = (self.dmvr >> k) & 1
            e = self.r(1 << (c - 1 + ext))
            neg = self.r(2)
            s += ub(e, c - 1 + ext) + str(neg)
            m = ((1 << c) - 1 if ext else 1 << (c - 1)) + e
            v.append(-m if neg else m)
        return s, tuple(v), flag

    def fscale(self, v, axis, to_same):
        """fp_scale.py's (second fields) and fp_scale1.py's (first fields) scaling of a candidate to the other reference."""
        if getattr(self, 'half', False):  # (in the half-pel modes in half pels)
            self.half = False
            try:
                return 2 * self.fscale(v // 2 if v >= 0 else -((-v) // 2), axis, to_same)
            finally:
                self.half = True
        r, f = self.sidx, self.stab
        if f == 2:  # (a first B field backward: fb_scale.py)
            if to_same:
                return (v * (171, 205, 219, 228)[r]) >> 8
            zone = ((43, 51, 55, 57), (11, 13, 14, 14))[axis][r]
            off = ((26, 17, 12, 10), (7, 4, 3, 3))[axis][r]
            if abs(v) < zone:
                s = (v * (384, 320, 299, 288)[r]) >> 8
            else:
                s = ((v * (230, 239, 244, 246)[r]) >> 8) + (-off if v < 0 else off)
            return max(-64, min(63, s)) if axis else s
        if not to_same:
            return (v * ((128, 192, 213, 224), (128, 64, 43, 32))[f][r]) >> 8
        zone = (((32, 48, 53, 56), (8, 12, 13, 14)), ((32, 16, 11, 8), (8, 4, 3, 2)))[f][axis][r]
        off = (((37, 20, 14, 11), (10, 5, 4, 3)), ((37, 52, 56, 58), (10, 13, 14, 15)))[f][axis][r]
        if abs(v) < zone:
            s = (v * ((512, 341, 307, 293), (512, 1024, 1536, 2048))[f][r]) >> 8
        else:
            s = ((v * ((219, 236, 242, 245), (219, 204, 200, 198))[f][r]) >> 8) + (-off if v < 0 else off)
        return max(-64, min(63, s)) if axis else s

    def fpred(self, info, mbx, mby, n, flag=0, hyb_ok=True):
        """The prediction of a P field's vector (fp_pred.py, fp_hybrid.py, fp_pred2.py): (vector, (A, C) if a bit
        chooses, the reference: 0 the other parity's, 1 the same's)."""
        bw = 2 * self.mbw
        if n < 0:
            col = row = 0
            off = -2 if mbx == self.mbw - 1 else 2
        else:
            col, row = n & 1, n >> 1
            off = ((-1 if mbx > 0 else 1) if n == 0 else (-1 if mbx == self.mbw - 1 else 1) if n == 1 else (1 if n == 2 else -1))
        bx, by = 2 * mbx + col, 2 * mby + row
        cand = [None, None, None]
        if by > 0:
            cand[0] = info.get((bx, by - 1))
            if 0 <= bx + off < bw:
                cand[1] = info.get((bx + off, by - 1))
        if bx > 0:
            cand[2] = info.get((bx - 1, by))
        ok = [c not in (None, 'intra') for c in cand]
        vs = [c[:2] if o else (0, 0) for c, o in zip(cand, ok)]
        rs = [c[2] if o else 0 for c, o in zip(cand, ok)]
        chosen = self.reffield
        if self.numref:  # (B fields too: two references each way)
            same = sum(r for r, o in zip(rs, ok) if o)
            opp = sum(ok) - same
            dom = int(same > opp)
            chosen = 1 - dom if flag else dom
            vs = [(self.fscale(v[0], 0, chosen), self.fscale(v[1], 1, chosen)) if o and r != chosen else v for v, r, o in zip(vs, rs, ok)]
        cnt = sum(ok)
        med = lambda a, b, c: max(min(a, b), min(max(a, b), c))
        if cnt >= 2:
            p = tuple(med(vs[0][j], vs[1][j], vs[2][j]) for j in range(2))
        elif cnt == 1:
            p = vs[ok.index(True)]
        else:
            p = (0, 0)
        hyb = None
        bf = getattr(self, 'bfield', False)
        if ok[0] and ok[2] and hyb_ok and (not bf or B_HYBRID == 1 or (B_HYBRID == 2 and self.bdir == 0)):
            if abs(p[0] - vs[0][0]) + abs(p[1] - vs[0][1]) > 32 or abs(p[0] - vs[2][0]) + abs(p[1] - vs[2][1]) > 32:
                hyb = (vs[0], vs[2])
        return p, hyb, chosen

    def diff(self, vt):
        """A vector difference: (bits, value, reference flag)."""
        if self.numref:
            return self.imv2_v(vt)
        code, d = self.imv_v(vt)
        return code, d, 0

    def p_field(self, parity, refs):
        """A P field of one reference (NUMREF 0; REFFIELD from those in refs) or, if both are there and the
        configuration allows, two (NUMREF 1); random macroblocks."""
        self.esc_set = False
        self.dq = None
        c = self.c
        full = self.mbh
        self.mbh = self.field_rows(parity)
        s = self.pquant()
        self.bfield = False
        self.stab, self.sidx = self.field, min(self.refdist, 3)
        self.numref = int(len(refs) == 2 and c.get('numref', 0) and (c['numref'] == 1 or self.r(2)))
        self.reffield = 0
        if self.numref:
            s += '1'
        else:
            self.reffield = refs[self.r(len(refs))]
            s += '0' + str(self.reffield)
        self.imvr = 0
        if c['extmv']:
            self.imvr = self.r(4) if c.get('mvrange', 1) else 0
            s += ['0', '10', '110', '111'][self.imvr]
        self.dmvr = 0
        if c.get('extdmv'):
            self.dmvr = self.r(4)
            s += ['0', '10', '110', '111'][self.dmvr]
        kinds = c.get('fkinds', FKINDS)
        mixed = self.r(2) if c.get('four', 1) else 0
        if all(k.startswith('4mv') for k in kinds):
            mixed = 1
        mode = 'mixed' if mixed else ['1mv', '1mv-hpel', 'hpel-bilin'][self.r(3)] if c.get('hpel') else '1mv'
        self.half = mode in ('1mv-hpel', 'hpel-bilin')
        tab = MVMODE_LO if self.q <= 12 else MVMODE_HI
        ic = '-'
        if c.get('ic') and self.r(2):
            # intensity compensation (fp_ic.py): the escape, MVMODE2 (the last code 000), INTCOMPFIELD (1 both, 00
            # the top reference, 01 the bottom), a scale and a shift for each
            # (only fields there: with no anchor before, the other parity's alone, Windows refusing the rest)
            which = self.r(3) if 1 in refs else 2 - parity
            ic = ['1', '00', '01'][which]
            s += tab['ic'] + tab[mode][:3] + ic
            for _ in range(2 if which == 0 else 1):
                s += ub(self.r(64), 6) + ub(self.r(64), 6)
        else:
            s += tab[mode]
        mt, vt, ct, b4 = self.r(8), self.r(8 if self.numref else 4), self.r(8), self.r(4)
        s += ub(mt, 3) + ub(vt, 3 if self.numref else 2) + ub(ct, 3) + (ub(b4, 2) if mixed else '')
        if c['dquant']:
            s += self.vopdquant()
        if hasattr(self, 'log'):
            self.log.append(('P field', parity, 'pqindex', self.pqindex, 'q', self.q, 'half', s[5] if self.pqindex <= 8 else '-', 'dq', self.dq,
                             'numref', self.numref, 'reffield', self.reffield, 'refdist', self.refdist, 'field', self.field, 'mode', mode, 'ic', ic))
        s += self.ttfrm()
        ac = self.r(3)
        self.dctab = self.r(2)
        s += ['0', '10', '11'][ac] + str(self.dctab)
        modes = FMODES['%s%d' % ('mixed' if mixed else '1mv', mt)]
        allowed = [k for k in kinds if k in modes] or ['1mv0']
        cbpc = Z.CBPI[ct]
        kx, ky = 9 + self.imvr + (self.imvr >> 1), 8 + self.imvr
        rx, ry = 1 << (kx - 1), 1 << (ky - 1)
        # (vertically: with two references half the range; a bottom field reading the top one (reference 0) wraps
        # from one less than the lowest to the highest)
        hy = ry >> 1 if self.numref else ry
        def wrap(v, ref):
            up = int(parity == 1 and ref == 0)
            return (((v[0] + rx) & (2 * rx - 1)) - rx, ((v[1] + hy - up) & (2 * hy - 1)) - (hy - up))
        info = {}
        for mby in range(self.mbh):
            for mbx in range(self.mbw):
                kind = allowed[self.r(len(allowed))]
                s += modes[kind]
                blocks = [(2 * mbx + (n & 1), 2 * mby + (n >> 1)) for n in range(4)]
                if hasattr(self, 'log'):
                    self.log.append((parity, mbx, mby, kind))
                if kind.startswith('intra'):
                    # the quantiser, the AC prediction bit, the pattern
                    acp = self.r(2) if c.get('acp', -1) < 0 else c['acp']
                    pat = 1 + self.r(63) if kind == 'intra+cbp' else 0
                    if hasattr(self, 'log'):
                        self.log[-1] += ('acpred %d pattern %d' % (acp, pat),)
                    bits, q = self.mquant(mbx, mby)
                    if hasattr(self, 'log'):
                        self.log[-1] += ('mquant %r q %d' % (bits, q),)
                    s += bits + str(acp) + (cbpc[pat] if pat else '')
                    s += self.intra_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
                    for bk in blocks:
                        info[bk] = 'intra'
                    continue
                if kind.startswith('4mv'):
                    bp = self.r(16)
                    s += Z.BP['4mv%d' % b4][bp]
                    for n in range(4):
                        d, flag = (0, 0), 0
                        if bp >> (3 - n) & 1:
                            code, d, flag = self.diff(vt)
                            s += code
                        p, hyb, ref = self.fpred(info, mbx, mby, n, flag)
                        if hyb:
                            bit = self.r(2)
                            s += str(bit)
                            p = hyb[0] if bit else hyb[1]
                        info[blocks[n]] = wrap((p[0] + d[0], p[1] + d[1]), ref) + (ref,)
                        if hasattr(self, 'log'):
                            self.log[-1] += ('%d: diff %s pred %s hybrid %s -> %s' % (n, d, p, hyb, info[blocks[n]]),)
                else:
                    d, flag = (0, 0), 0
                    if kind in ('1mv', '1mv+cbp'):
                        code, d, flag = self.diff(vt)
                        s += code
                        if self.half:
                            d = (2 * d[0], 2 * d[1])
                    p, hyb, ref = self.fpred(info, mbx, mby, -1, flag)
                    if hyb:
                        bit = self.r(2)
                        s += str(bit)
                        p = hyb[0] if bit else hyb[1]
                    v = wrap((p[0] + d[0], p[1] + d[1]), ref) + (ref,)
                    for bk in blocks:
                        info[bk] = v
                    if hasattr(self, 'log'):
                        self.log[-1] += ('diff %s flag %d pred %s hybrid %s -> %s' % (d, flag, p, hyb, v),)
                if '+cbp' in kind:
                    pat = 1 + self.r(63)
                    s += cbpc[pat]
                    bits, q = self.mquant(mbx, mby)
                    s += bits
                    code, blks = self.inter_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
                    s += code + blks
        self.col[parity] = dict(info)  # (for the direct macroblocks of B fields after this anchor)
        self.mbh = full
        return s

    def scale_mv(self, v, back):
        n = BFRAC_V[self.bfrac] - (256 if back else 0)
        half = (DSCALE == 2 and self.mode in ('1mv-hpel', 'hpel-bilin')) or (DSCALE == 0 and self.mode == 'hpel-bilin')
        return 2 * ((v * n + 255) >> 9) if half else (v * n + 128) >> 8

    def b_field(self, parity):
        """A B field (fb*.py): forward bits, BMVTYPE, the second vector's bit, the differences; each way predicted as a
        P field of two references, the way not taken keeping its prediction; direct from the later anchor."""
        self.esc_set = False
        self.dq = None
        c = self.c
        full = self.mbh
        self.mbh = self.field_rows(parity)
        s = self.pquant()
        self.bfield, self.numref, self.reffield = True, 1, 0
        self.imvr = 0
        if c['extmv']:
            self.imvr = self.r(4) if c.get('mvrange', 1) else 0
            s += ['0', '10', '110', '111'][self.imvr]
        self.dmvr = 0
        if c.get('extdmv'):
            self.dmvr = self.r(4)
            s += ['0', '10', '110', '111'][self.dmvr]
        kinds = c.get('bkinds', FKINDS)
        mixed = 1 if c.get('four', 1) == 2 else self.r(2) if c.get('four', 1) else 0
        mode = 'mixed' if mixed else ['1mv', '1mv-hpel', 'hpel-bilin'][self.r(3)] if c.get('hpel') else '1mv'
        self.half = mode in ('1mv-hpel', 'hpel-bilin')
        self.mode = mode
        s += (MVMODE_LO if self.q <= 12 else MVMODE_HI)[mode][:3]  # (B fields: no intensity compensation, the last code 000)
        n = self.mbw * self.mbh
        ways = c.get('ways', (1, 2, 3, 4))
        fwds = [int(self.r(len(ways)) == 0) if 1 in ways else 0 for _ in range(n)]
        bits, fraw = self.plane(fwds)
        s += bits
        mt, vt, ct, b4 = self.r(8), self.r(8), self.r(8), self.r(4)
        s += ub(mt, 3) + ub(vt, 3) + ub(ct, 3) + (ub(b4, 2) if mixed else '')
        if c['dquant']:
            s += self.vopdquant()
        s += self.ttfrm()
        ac = self.r(3)
        self.dctab = self.r(2)
        s += ['0', '10', '11'][ac] + str(self.dctab)
        modes = FMODES['%s%d' % ('mixed' if mixed else '1mv', mt)]
        allowed = [k for k in kinds if k in modes] or ['1mv0']
        cbpc = Z.CBPI[ct]
        if hasattr(self, 'log'):
            self.log.append(('B field', parity, 'field', self.field, 'mode', mode, 'tables', mt, vt, ct, b4, 'plane raw', fraw, 'pq', self.pqindex, 'dq', self.dq))
        kx, ky = 9 + self.imvr + (self.imvr >> 1), 8 + self.imvr
        rx, hy = 1 << (kx - 1), 1 << (ky - 2)
        def wrap(v, ref):
            up = int(parity == 1 and ref == 0)
            return (((v[0] + rx) & (2 * rx - 1)) - rx, ((v[1] + hy - up) & (2 * hy - 1)) - (hy - up))
        frfd = (BFRAC_V[self.bfrac] * self.refdist) >> 8
        brfd = max(self.refdist - frfd - 1, 0)
        def scales(d):
            self.bdir = d
            self.sidx = min(brfd if d else frfd, 3)
            self.stab = (0 if self.field else 2) if d else (1 if self.field else 0)
        info = [{}, {}]
        col = self.col.get(parity, {})
        self.mb_bits = []
        for k in range(n):
            mbx, mby = k % self.mbw, k // self.mbw
            kind = allowed[self.r(len(allowed))]
            at = len(s)
            s += modes[kind]
            blocks = [(2 * mbx + (i & 1), 2 * mby + (i >> 1)) for i in range(4)]
            if kind.startswith('intra'):
                acp = self.r(2)
                pat = 1 + self.r(63) if kind == 'intra+cbp' else 0
                bits, q = self.mquant(mbx, mby)
                s += bits + str(acp) + (cbpc[pat] if pat else '')
                s += self.intra_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
                for bk in blocks:
                    info[0][bk] = info[1][bk] = 'intra'
                continue
            four = kind.startswith('4mv')
            if fraw:
                s += str(fwds[k])
            if fwds[k]:
                way = 1
            elif four:
                way = 2
            else:
                way = [w for w in ways if w != 1][self.r(len([w for w in ways if w != 1]))] if any(w != 1 for w in ways) else 2
                s += {2: '0', 3: '11', 4: '10'}[way]
            if way == 4:
                cv = col.get(blocks[0])
                v0, r0 = ((cv[0], cv[1]), cv[2]) if cv not in (None, 'intra') else ((0, 0), 1)
                for d in (0, 1):
                    v = (self.scale_mv(v0[0], d == 1), self.scale_mv(v0[1], d == 1)) + (r0,)
                    for bk in blocks:
                        info[d][bk] = v
            elif not four:
                has = kind in ('1mv', '1mv+cbp')
                second = self.r(2) if way == 3 else 0
                if way == 3:
                    s += str(second)
                dd = [((0, 0), 0), ((0, 0), 0)]
                for d in (0, 1):
                    if (d == 0 and way in (1, 3) and has) or (d == 1 and ((way == 2 and has) or second)):
                        code, dv, flag = self.diff(vt)
                        s += code
                        if self.half:
                            dv = (2 * dv[0], 2 * dv[1])
                        dd[d] = (dv, flag)
                for d in (0, 1):
                    used = way == 3 or way == d + 1
                    scales(d)
                    p, hyb, ref = self.fpred(info[d], mbx, mby, -1, dd[d][1] if used else 0, hyb_ok=used)
                    if hyb:
                        bit = self.r(2)
                        s += str(bit)
                        p = hyb[0] if bit else hyb[1]
                    dv = dd[d][0] if used else (0, 0)
                    v = wrap((p[0] + dv[0], p[1] + dv[1]), ref) + (ref,)
                    for bk in blocks:
                        info[d][bk] = v
            else:
                d = way - 1
                bp = self.r(16)
                s += Z.BP['4mv%d' % b4][bp]
                for i in range(4):
                    dv, flag = (0, 0), 0
                    if bp >> (3 - i) & 1:
                        code, dv, flag = self.diff(vt)
                        s += code
                    scales(d)
                    p, hyb, ref = self.fpred(info[d], mbx, mby, i, flag)
                    if hyb:
                        bit = self.r(2)
                        s += str(bit)
                        p = hyb[0] if bit else hyb[1]
                    v = wrap((p[0] + dv[0], p[1] + dv[1]), ref) + (ref,)
                    scales(1 - d)
                    po, _, ro = self.fpred(info[1 - d], mbx, mby, i, 0, hyb_ok=False)
                    info[d][blocks[i]] = v
                    info[1 - d][blocks[i]] = wrap(po, ro) + (ro,)
                    if hasattr(self, 'log'):
                        self.log.append(('  block', i, 'diff', dv, 'flag', flag, 'pred', p, 'hybrid', hyb, '->', v))
            if hasattr(self, 'log'):
                self.log.append((parity, mbx, mby, kind, 'way', way, 'fwd', info[0].get(blocks[0]), 'bwd', info[1].get(blocks[0]), 'bits', s[at:]))
            if '+cbp' in kind:
                pat = 1 + self.r(63)
                s += cbpc[pat]
                bits, q = self.mquant(mbx, mby)
                s += bits
                code, blks = self.inter_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
                s += code + blks
        self.bfield = False
        self.mbh = full
        return s

    def pair(self, kind, have_prev):
        c = self.c
        tff = self.r(2) if c.get('tff') is None else c['tff']
        bfrac = None
        if kind in ('B/B', 'BI/BI'):  # (no REFDIST: the later anchor's holds)
            self.bfrac = self.r(7) if c.get('bfrac') is None else c['bfrac']
            bfrac = ['000', '001', '010', '011', '100', '101', '110'][self.bfrac]
        else:
            self.refdist = self.r(5) if c.get('refdist') else 0
        head = FL.pair_head(kind, tff=tff, rnd=self.r(2), uvsamp=self.r(2) if c.get('uvsamp') else 0, refdist=self.refdist, bfrac=bfrac)
        if hasattr(self, 'log'):
            self.log.append(('pair', kind, 'tff', tff, 'refdist', self.refdist, 'bfrac', self.bfrac if bfrac else None))
        fields = []
        for k, t in enumerate(kind.split('/')):
            parity = k ^ (1 - tff)
            self.field = k
            if t in ('I', 'BI'):
                fields.append(self.i_field(parity))
                if t == 'I':
                    self.col[parity] = {}
            elif t == 'B':
                fields.append(self.b_field(parity))
            else:
                refs = [0, 1] if have_prev else [0]
                if k == 0 and not have_prev:
                    raise ValueError('a P first field needs an anchor before')
                fields.append(self.p_field(parity, refs))
        return FL.unit(head + fields[0], fields[1])

    def stream(self, frames):
        """Anchors (I/I, or I/P then P/P), and with 'bi' or 'b' a non-anchor pair after each anchor but the first,
        shown before it: (units, kinds in the order shown)."""
        units, kinds = [], []
        for i in range(frames):
            if self.c.get('p'):
                kind = 'I/P' if i == 0 else 'P/P'
            else:
                kind = 'I/I'
            units.append(self.pair(kind, i > 0))
            kinds.append(kind.replace('/', ''))
            if i and (self.c.get('bi') or self.c.get('b')):
                nk = 'BI/BI' if self.c.get('bi') and (not self.c.get('b') or self.r(3) == 0) else 'B/B'
                units.append(self.pair(nk, True))
                kinds.insert(len(kinds) - 1, nk.replace('/', ''))
        return units, kinds

import json as _json, os as _os
FMODES = {k: {v.split(' (')[0]: c for c, v in t.items()} for k, t in Z._D('fmbmode_codes.json').items()}
FKINDS = ['1mv0', '1mv0+cbp', '1mv', '1mv+cbp', 'intra', 'intra+cbp', '4mv', '4mv+cbp']
BFRAC_V = [128, 85, 170, 64, 192, 51, 102]
DSCALE = 2  # (direct vectors in both half-pel modes scaled in half pels: bhpel4)
B_HYBRID = 0  #(B fields read no hybrid bit: bbig, bbig4 with it 0 of 12 the same, without 7 of 12)
FMV2 = {int(t):{('esc' if v[0] == 'esc' else tuple(v)): c for c, v in tab.items()} for t, tab in Z._D('fmv2_codes.json').items()}
MVMODE_LO ={'1mv': '1', 'mixed': '01', '1mv-hpel': '001', 'hpel-bilin': '0000', 'ic': '0001'}
MVMODE_HI = {'hpel-bilin': '1', '1mv': '01', '1mv-hpel': '001', 'mixed': '0000', 'ic': '0001'}

CONFIGS = {
    'ii': dict(),
    'iidc': dict(pat=1),
    'iitff': dict(tff=1),
    'iibff': dict(tff=0),
    'iiloop': dict(loop=1),
    'iiover': dict(overlap=1),
    'iiloopover': dict(overlap=1, loop=1),
    'iidq': dict(dquant=1),
    'iidq2': dict(dquant=2, loop=1),
    'iiquant1': dict(quant=1),
    'iiall': dict(loop=1, overlap=1, dquant=1, quant=1),
    'p0skip': dict(p=1, vstx=0, four=0, fkinds=['1mv0']),
    'p0mv': dict(p=1, vstx=0, four=0, fkinds=['1mv0', '1mv']),
    'p01mv': dict(p=1, vstx=0, four=0, fkinds=['1mv0', '1mv0+cbp', '1mv', '1mv+cbp']),
    'p0intra': dict(p=1, vstx=0, four=0, fkinds=['1mv0', 'intra', 'intra+cbp']),
    'p0idc': dict(p=1, vstx=0, four=0, fkinds=['1mv0', 'intra']),
    'p0iac0': dict(p=1, vstx=0, four=0, fkinds=['1mv0', 'intra', 'intra+cbp'], acp=0),
    'p0iac1': dict(p=1, vstx=0, four=0, fkinds=['1mv0', 'intra', 'intra+cbp'], acp=1),
    'p0nf': dict(p=1, vstx=0, four=0),
    'p04mv': dict(p=1, vstx=0, fkinds=['4mv']),
    'p04mvc': dict(p=1, vstx=0, fkinds=['4mv', '4mv+cbp']),
    'p0all': dict(p=1, vstx=0),
    'p0allt': dict(p=1),
    'p0loop': dict(p=1, loop=1),
    'p0dq': dict(p=1, dquant=1),
    'p0big': dict(p=1, mvclass=8, esc=1),
    'p0ext': dict(p=1, extmv=1, mvclass=8, esc=1),
    'p0dmv': dict(p=1, extmv=1, extdmv=1, mvclass=8),
    'p0over': dict(p=1, overlap=1, loop=1),
    'p0hpel': dict(p=1, vstx=0, four=0, hpel=1, fkinds=['1mv0', '1mv']),
    'p0hpelc': dict(p=1, four=0, hpel=1, loop=1),
    'bskip': dict(p=1, b=1, vstx=0, four=0, bkinds=['1mv0'], ways=(1, 2)),
    'bfb': dict(p=1, b=1, vstx=0, four=0, bkinds=['1mv0', '1mv'], ways=(1, 2)),
    'binterp': dict(p=1, b=1, vstx=0, four=0, bkinds=['1mv0', '1mv'], ways=(1, 2, 3)),
    'bdirect': dict(p=1, b=1, vstx=0, four=0, bkinds=['1mv0', '1mv'], ways=(1, 2, 4)),
    'b1mv': dict(p=1, b=1, vstx=0, four=0),
    'b4mv': dict(p=1, b=1, vstx=0, bkinds=['4mv', '1mv'], ways=(1, 2)),
    'b4f': dict(p=1, b=1, vstx=0, four=2, bkinds=['4mv'], ways=(1,)),
    'b4b': dict(p=1, b=1, vstx=0, four=2, bkinds=['4mv'], ways=(2,)),
    'b4fb': dict(p=1, b=1, vstx=0, four=2, bkinds=['4mv'], ways=(1, 2)),
    'bhpel': dict(p=1, b=1, vstx=0, four=0, hpel=1, bkinds=['1mv0', '1mv'], ways=(1, 2)),
    'bhpeli': dict(p=1, b=1, vstx=0, four=0, hpel=1, bkinds=['1mv0', '1mv']),
    'bhpel3': dict(p=1, b=1, vstx=0, four=0, hpel=1, bkinds=['1mv0', '1mv'], ways=(1, 2, 3)),
    'bhpel4': dict(p=1, b=1, vstx=0, four=0, hpel=1, bkinds=['1mv0', '1mv'], ways=(1, 2, 4)),
    'bdq': dict(p=1, b=1, vstx=0, four=0, dquant=1),
    'brd': dict(p=1, b=1, vstx=0, four=0, refdist=1),
    'brd4': dict(p=1, b=1, vstx=0, refdist=1),
    'bext': dict(p=1, b=1, vstx=0, four=0, extmv=1, bkinds=['1mv0', '1mv'], ways=(1, 2)),
    'bext0': dict(p=1, b=1, vstx=0, four=0, extmv=1, mvrange=0, bkinds=['1mv0', '1mv'], ways=(1, 2)),
    'btt': dict(p=1, b=1, four=0, bkinds=['1mv0', '1mv', '1mv+cbp', '1mv0+cbp'], ways=(1, 2)),
    'blooptt': dict(p=1, b=1, four=0, loop=1, bkinds=['1mv0+cbp', '1mv+cbp'], ways=(1, 2)),
    'bloop': dict(p=1, b=1, vstx=0, four=0, loop=1, bkinds=['1mv0', '1mv'], ways=(1, 2)),
    'bloopc': dict(p=1, b=1, vstx=0, four=0, loop=1),
    'bbig': dict(p=1, b=1, vstx=0, four=0, bkinds=['1mv0', '1mv'], mvclass=6),
    'bbig4': dict(p=1, b=1, vstx=0, four=2, bkinds=['4mv', '1mv'], mvclass=6),
    'ball': dict(p=1, b=1, numref=2, refdist=1),
    'ballx': dict(p=1, b=1, numref=2, refdist=1, loop=1, dquant=1, extmv=1, hpel=1),
    'bibi': dict(p=1, bi=1),
    'bibiall': dict(p=1, bi=1, loop=1, overlap=1, dquant=1),
    'p2mv': dict(p=1, vstx=0, four=0, numref=1, fkinds=['1mv0', '1mv']),
    'p2rd': dict(p=1, vstx=0, four=0, numref=1, refdist=1, fkinds=['1mv0', '1mv']),
    'p2big': dict(p=1, vstx=0, four=0, numref=1, refdist=1, mvclass=8, esc=1, fkinds=['1mv0', '1mv', 'intra']),
    'p24mv': dict(p=1, vstx=0, numref=1, refdist=1, fkinds=['4mv', '1mv']),
    'p2all': dict(p=1, numref=2, refdist=1, loop=1),
    'p2mix': dict(p=1, numref=2, refdist=1, loop=1, dquant=1, extmv=1, overlap=1, hpel=1),
    'pic': dict(p=1, vstx=0, four=0, ic=1, fkinds=['1mv0', '1mv']),
    'pic2': dict(p=1, numref=2, refdist=1, ic=1),
    'pichpel': dict(p=1, four=0, hpel=1, ic=1, loop=1),
    'bic': dict(p=1, b=1, vstx=0, four=0, ic=1),
    'bic2': dict(p=1, b=1, numref=2, refdist=1, ic=1),
    'icall': dict(p=1, b=1, numref=2, refdist=1, loop=1, dquant=1, extmv=1, hpel=1, ic=1),
}

def check(name, cfg, seed, frames, w, h, quiet=False):
    g = FGen(w, h, seed, **cfg)
    units, kinds = g.stream(frames)
    a, _, fails, size = W.decode('WVC1', w, h, g.priv, units)
    b, damaged = C.ours('WVC1', w, h, g.priv, units)
    n = min(len(a), len(b))
    zeros = [bool(a[i][0].max() == 0 and a[i][1].max() == 0) for i in range(len(a))]
    same = [all(np.array_equal(a[i][c], b[i][c]) for c in range(3)) for i in range(n)]
    msg = ''
    if False in same:
        f = same.index(False)
        ys = sorted(set(np.nonzero(a[f][0] != b[f][0])[0].tolist()))
        cs = sorted(set(np.nonzero(a[f][1] != b[f][1])[0].tolist()) | set(np.nonzero(a[f][2] != b[f][2])[0].tolist()))
        msg = 'first bad %d%s (%s): luma lines %s, chroma lines %s' % (
            f, ' [Windows: zeros]' if zeros[f] else '', kinds[f] if f < len(kinds) else '?', ys[:10], cs[:10])
    ok = sum(same) == n == len(units) and not any(zeros)
    if not quiet or not ok:
        print('%-10s seed %3d: %s Windows %d (%d zero), GVG %d (damaged %d), identical %d %s' % (
            name, seed, ''.join(kinds), len(a), sum(zeros), len(b), damaged, sum(same), msg), flush=True)
    return ok

if __name__ == '__main__':
    args = sys.argv[1:]
    def opt(name, default):
        if name in args:
            i = args.index(name)
            v = args[i + 1]
            del args[i:i + 2]
            return v
        return default
    seed = int(opt('--seed', '1'))
    seeds = int(opt('--seeds', '1'))
    frames = int(opt('--frames', '3'))
    w, h = [int(x) for x in opt('--size', '64x64').split('x')]
    names = args or list(CONFIGS)
    ok = total = 0
    for name in names:
        for sd in range(seed, seed + seeds):
            ok += check(name, CONFIGS[name], sd, frames, w, h, quiet=seeds > 1)
            total += 1
    print(ok, 'of', total, 'identical')
