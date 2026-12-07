# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random hand-built streams, Windows' decoder against GVG's: every macroblock kind, bit plane mode, transform type and
quantiser setting the sequence header allows, for the features Windows' encoder leaves unused. Vectors stay small so that
no choice of neighbour comes up (the generator doesn't predict); where one does, both decoders just read on.

  python fuzz.py [CONFIG ...] [--seed N] [--frames N] [--size WxH] [--tag WMV3|WVC1]
"""
import json, os, sys
import numpy as np
import wmvlib as W, wmvlab as L, compare_frames as C, vc1tables as T

HERE = os.path.dirname(os.path.abspath(__file__))
D = lambda n: json.load(open(os.path.join(HERE, 'data', n)))
DC = D('dc_codes.json')
AC = D('ac_codes.json')
CBPI = D('cbp_intra.json')
CBPP = D('cbp_inter.json')
MV = D('mv_codes.json')
TT = D('tt_codes.json')
N6 = {v: k for k, v in D('norm6_codes.json').items()}
SC = D('scans.json')
NORMAL = T.scan_from(SC['normal'], tuple(SC['normal_first']))
INDEX = {p: i for i, p in enumerate(NORMAL)}
CBP_I = {T.coded_pattern(v): c for c, v in CBPI.items()}
CBP_P = {t: {v: c for c, v in CBPP[str(t)].items()} for t in range(4)}
MV_OFFSET = [0, 1, 3, 7]
MV_C = {t: {tuple(v): c for c, v in MV[str(t)].items()} for t in range(4)}
DC_C = {k: {v: c for c, v in DC[k]['codes'].items()} for k in ('luma0', 'chroma0', 'luma1', 'chroma1')}
IMPLICIT = [0, 1, 2, 3, 4, 5, 6, 7, 8, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 27, 29, 31]
ub = L.ub

def by_run(name):
    """{(last, run): [(code, level)]} of an AC set."""
    out = {}
    for c, e in AC[name]['codes'].items():
        out.setdefault((e[0], INDEX[tuple(e[1])] - 1), []).append((c, e[2]))
    return out

SETS = {n: by_run(n) for n in AC if 'codes' in AC[n]}

def escape_bytes(b):
    out = bytearray()
    zeros = 0
    for x in b:
        if zeros >= 2 and x <= 3:
            out.append(3)
            zeros = 0
        out.append(x)
        zeros = zeros + 1 if x == 0 else 0
    return bytes(out)

class Gen:
    def __init__(self, tag, w, h, seed, **cfg):
        self.tag, self.w, self.h = tag, w, h
        self.rng = np.random.default_rng(seed)
        self.mbw, self.mbh = (w + 15) // 16, (h + 15) // 16
        self.adv = tag == 'WVC1'
        c = dict(profile=4, loop=0, fastuv=0, extmv=0, dquant=0, vstx=1, overlap=0, quant=0, rtm=1, finterp=0, rangered=0, maxb=0, multires=0, slices=0, mapy=-1, mapuv=-1, bigmv=0, bi=0, ic=0)
        c.update(cfg)
        self.c = c
        self.priv = self.make_priv()
        self.count = 0
        self.flat_ref = False

    def make_priv(self):
        c = self.c
        if not self.adv:
            return L.seq(profile=c['profile'], loop=c['loop'], fastuv=c['fastuv'], extmv=c['extmv'], dquant=c['dquant'], vstx=c['vstx'], overlap=c['overlap'],
                         quant=c['quant'], finterp=c['finterp'], rangered=c['rangered'], maxb=c['maxb'], multires=c['multires'], rtm=c['rtm'])
        fr = W.ramp(self.w, self.h, 2)
        _u, _k, _t, p = W.encode('WVC1', fr, self.w, self.h, kbps=1000, props=[W.prop('8d390aac-dc5c-4200-b57f-814d04babab2', -1, 1)])
        at = p.index(bytes([0, 0, 1, 14]))
        s = '0' + '1' + '0' + '0' + ub(c['loop'], 1) + ub(c['fastuv'], 1) + ub(c['extmv'], 1) + ub(c['dquant'], 2) + ub(c['vstx'], 1)
        s += ub(c['overlap'], 1) + ub(c['quant'], 2) + '11111111' + '0' + (ub(0, 1) if c['extmv'] else '')
        s += ('1' + ub(c['mapy'], 3) if c['mapy'] >= 0 else '0') + ('1' + ub(c['mapuv'], 3) if c['mapuv'] >= 0 else '0') + '1'
        return p[:at + 4] + escape_bytes(L.to_bytes(s))

    # ---- pieces
    def r(self, n):
        return int(self.rng.integers(n))

    def plane(self, flags):
        """A bit plane in a random mode: (bits, whether the flags go with the macroblocks)."""
        w, h = self.mbw, self.mbh
        F = np.array(flags, dtype=int).reshape(h, w)
        mode = self.r(7)
        inv = self.r(2)
        if mode == 0:
            return '%d0000' % inv, True
        if mode in (1, 2):  # rows, columns
            V = F ^ inv
            s = '%d' % inv + ('010' if mode == 1 else '011')
            lines = V if mode == 1 else V.T
            for ln in lines:
                if not ln.any() and self.r(4):
                    s += '0'
                else:
                    s += '1' + ''.join(map(str, ln))
            return s, False
        diff = mode >= 5
        if diff:
            R = np.zeros_like(F)
            for y in range(h):
                for x in range(w):
                    if y == 0 and x == 0:
                        R[y, x] = F[y, x] ^ inv
                    elif y == 0:
                        R[y, x] = F[y, x] ^ F[y, x - 1]
                    elif x == 0:
                        R[y, x] = F[y, x] ^ F[y - 1, x]
                    else:
                        R[y, x] = F[y, x] ^ (inv if F[y, x - 1] != F[y - 1, x] else F[y, x - 1])
            V = R
        else:
            V = F ^ inv
        if mode in (3, 5):  # pairs
            s = '%d' % inv + ('10' if mode == 3 else '001')
            flat = list(V.reshape(-1))
            k = 0
            if len(flat) & 1:
                s += str(flat[0])
                k = 1
            for i in range(k, len(flat), 2):
                a, b = flat[i], flat[i + 1]
                s += {(0, 0): '0', (1, 1): '11', (1, 0): '100', (0, 1): '101'}[(a, b)]
            return s, False
        # tiles
        s = '%d' % inv + ('11' if mode == 4 else '0001')
        if h % 3 == 0 and w % 3 != 0:
            left = w & 1
            for y in range(0, h, 3):
                for x in range(left, w, 2):
                    v = sum(int(V[y + k // 2, x + (k & 1)]) << k for k in range(6))
                    s += N6[v]
            top = 0
        else:
            left, top = w % 3, h & 1
            for y in range(top, h, 2):
                for x in range(left, w, 3):
                    v = sum(int(V[y + k // 3, x + k % 3]) << k for k in range(6))
                    s += N6[v]
        for x in range(left):
            c = V[:, x]
            s += '0' if not c.any() else '1' + ''.join(map(str, c))
        if top:
            c = V[0, left:]
            s += '0' if not c.any() else '1' + ''.join(map(str, c))
        return s, False

    def set_names(self, ac):
        hr = self.pqindex <= 8
        return {0: ('hr_intra', 'hr_inter') if hr else ('lm_intra', 'lm_inter'), 1: ('hm_intra', 'hm_inter'), 2: ('mr_intra', 'mr_inter')}[ac]

    def coefs(self, set_name, limit):
        """A block's codes: a few from the table; now and then the escape's fixed lengths."""
        tab = SETS[set_name]
        s, pos = '', 0
        n = 1 + self.r(4)
        for i in range(n):
            last = int(i == n - 1)
            run = min(self.r(4), limit - 1 - pos)
            if run < 0:
                break
            if pos + run + 1 >= limit:
                last = 1
            options = tab.get((last, run)) or tab.get((1, 0)) if not tab.get((last, run)) else tab[(last, run)]
            if not tab.get((last, run)):
                run, last = 0, 1
                options = tab[(1, 0)]
            if self.r(12) == 0 and self.esc_ok:
                s += AC[set_name]['escape'] + '00' + str(last)
                if not self.esc_set:
                    if self.esc_short():
                        s += '111' + '11'
                    else:
                        s += '0' * 5 + '1' + '11'  # 7 bits of level by the other form
                    self.esc_set = True
                s += ub(run, 6) + str(self.r(2)) + ub(1 + self.r(max(1, min(40, 300 // (2 * max(self.q, 1))))), 7)
            else:
                # values a real stream would have: no piling up beyond what the transform's range holds
                small = [o for o in options if o[1] * 2 * max(self.q, 1) <= 300] or options[:1]
                code, _lv = small[self.r(len(small))]
                s += code + str(self.r(2))
            pos += run + 1
            if last:
                break
        return s

    def esc_short(self):
        return self.q < 8 or bool(self.dq)

    def dc(self, chroma, q):
        tab = DC_C[('chroma' if chroma else 'luma') + str(self.dctab)]
        m = self.r(5)
        s = tab[m]
        if m:
            if q == 1:
                s += ub(self.r(4), 2)
            elif q == 2:
                s += ub(self.r(2), 1)
            s += str(self.r(2))
        return s

    def intra_blocks(self, cbp_bits, q, ac, first_chroma_set=None):
        sy, sc = self.set_names(ac)
        s = ''
        for i in range(6):
            s += self.dc(i >= 4, q)
            if cbp_bits[i]:
                s += self.coefs(sc if i >= 4 else sy, 63)
        return s

    def mquant(self, mbx, mby):
        """(bits, quantiser) for a macroblock in a frame with quantisers per macroblock."""
        if not self.dq:
            return '', self.q
        p = self.dq
        if p['profile'] == 3:
            if p['bilevel']:
                b = self.r(2)
                return str(b), p['alt'] if b else self.q
            d = self.r(8)
            if d == 7:
                v = 1 + self.r(31)
                return '111' + ub(v, 5), v
            d = min(d, 31 - self.q)
            return ub(d, 3), self.q + d
        edges = {0: 15, 1: (3 << p['edge']) | (1 if p['edge'] == 3 else 0), 2: 1 << p['edge']}[p['profile']]
        on = ((edges & 1) and mbx == 0) or ((edges & 2) and mby == 0) or ((edges & 4) and mbx == self.mbw - 1) or ((edges & 8) and mby == self.mbh - 1)
        return '', p['alt'] if on else self.q

    def vopdquant(self):
        """The frame's choice; sets self.dq."""
        self.dq = None
        c = self.c['dquant']
        if not c:
            return ''
        s = ''
        p = {'profile': 0, 'edge': 0, 'bilevel': 0, 'alt': 0}
        if c != 2:
            if self.r(4) == 0:
                return '0'
            s += '1'
            p['profile'] = self.r(4)
            s += ub(p['profile'], 2)
            if p['profile'] in (1, 2):
                p['edge'] = self.r(4)
                s += ub(p['edge'], 2)
            elif p['profile'] == 3:
                p['bilevel'] = self.r(2)
                s += str(p['bilevel'])
                if not p['bilevel']:
                    self.dq = p
                    return s
        d = self.r(8)
        if d == 7 or self.q + d + 1 > 31:
            v = 1 + self.r(31)
            s += '111' + ub(v, 5)
            p['alt'] = v
        else:
            s += ub(d, 3)
            p['alt'] = self.q + d + 1
        self.dq = p
        return s

    def pquant(self):
        """Quantiser fields; sets pqindex, q."""
        c = self.c['quant']
        self.pqindex = self.choose_pq()
        self.q = IMPLICIT[self.pqindex] if c == 0 else self.pqindex
        s = ub(self.pqindex, 5)
        if self.pqindex <= 8:
            s += str(self.r(2))
        if c == 1:
            s += str(self.r(2))
        return s

    def choose_pq(self):
        return self.pq_fixed if getattr(self, 'pq_fixed', 0) else 1 + self.r(31)

    def ttfrm(self):
        if not self.c['vstx']:
            self.tt = ('frame', 0)
            return ''
        k = self.r(3)
        if k == 0:
            self.tt = ('mb', 0)
            return '0'
        t = self.r(4)
        self.tt = ('frame', t)
        return '1' + ub(t, 2)

    def tt_key(self):
        q = self.q
        return '1' if q < 5 else '5' if q < 13 else '16'

    def inter_blocks(self, cbp, q, ac, ttmb_needed=True):
        """(the macroblock's transform code, blocks' bits) for the coded blocks in cbp."""
        name = self.set_names(ac)[1]
        t = TT[self.tt_key()]
        sub = {v: k for k, v in t['subblk'].items()}
        mb_code = ''
        out = ''
        kind, ftype = self.tt
        wide = shape = None
        if kind == 'mb' and ttmb_needed:
            codes = list(t['mb'].items())
            code, (shape, how) = codes[self.r(len(codes))]
            wide = bool(how)
            mb_code = code
        first = True
        def part(limit):
            return self.coefs(name, limit)
        def sized(sh):
            if sh == '8x8':
                return part(64)
            if sh in ('8x4_top', '8x4_bottom', '4x8_left', '4x8_right'):
                return part(32)
            if sh in ('8x4', '4x8'):
                return part(32) + part(32)
            p = 1 + self.r(15)
            return sub[p] + ''.join(part(16) for _ in range(bin(p).count('1')))
        def halves(base):
            k = self.r(3)
            return '0' + part(32) + part(32) if k == 0 else ('10' if k == 1 else '11') + part(32)
        for i in range(6):
            if not cbp[i]:
                continue
            if kind == 'frame':
                sh = ['8x8', '8x4', '4x8', '4x4'][ftype]
                out += halves(sh) if sh in ('8x4', '4x4x') or sh == '4x8' else sized(sh)
            elif first:
                out += sized(shape)
            elif wide:
                base = shape[:3]
                out += sized('8x8') if shape == '8x8' else sized('4x4') if shape == '4x4' else halves(base)
            else:
                codes = list(t['blk'].items())
                code, sh = codes[self.r(len(codes))]
                out += code
                if not self.c['rtm'] and sh not in ('8x8', '4x4'):
                    # (the block's own halves come from the code; here a choice follows as well)
                    out += halves(sh[:3])
                else:
                    out += sized(sh)
            first = False
        return mb_code, out

    def mv_code(self, tab, coef, big=False):
        if self.c['bigmv'] and self.r(3) == 0:
            mvr = self.mvr
            nx, ny = 9 + mvr + (mvr >> 1) - self.half, 8 + mvr - self.half
            ex, ey = self.r(1 << nx), self.r(1 << ny)
            self.last_d = (ex << self.half, ey << self.half)
            return MV_C[tab][('long', 0, int(coef))] + ub(ex, nx) + ub(ey, ny)
        cx, cy = self.r(2), self.r(2)
        if not coef and not (cx or cy):
            cx = 1
        if big and self.r(3) == 0:
            cx = 2 + self.r(2)
        s = MV_C[tab][(cx, cy, int(coef))]
        d = []
        for c in (cx, cy):
            n = [0, 2, 3, 4][c]
            v = 0
            if n:
                e = self.r(1 << n)
                s += ub(e, n)
                v = MV_OFFSET[c] + (e >> 1)
                if e & 1:
                    v = -v
            d.append(v * (1 << self.half))
        self.last_d = tuple(d)
        return s

    def predict(self, mbx, mby, n, whole, dx, dy):
        """Long vectors bring in bits that depend on the vectors around: the bits and the vector, worked out as a decoder does."""
        if not self.c['bigmv']:
            return ''
        g = self.vgrid
        bw = 2 * self.mbw
        bx, by = 2 * mbx + (n & 1), 2 * mby + (n >> 1)
        has_a, has_c = by > 0, bx > 0
        if whole:
            off = -1 if mbx == self.mbw - 1 else 2
        elif n == 0:
            off = -1 if mbx > 0 else 1
        elif n == 1:
            off = -1 if mbx == self.mbw - 1 else 1
        else:
            off = 1 if n == 2 else -1
        a = b = c = (0, 0)
        if has_a:
            a = g.get((bx, by - 1), (0, 0))
            if 0 <= bx + off < bw:
                b = g.get((bx + off, by - 1), (0, 0))
        if has_c:
            c = g.get((bx - 1, by), (0, 0))
        if not has_a:
            p = list(c)
        elif self.mbw == 1:
            p = list(a)
        else:
            p = [sorted((a[i], b[i], c[i]))[1] for i in range(2)]
        lim = -60 if whole else -28
        q = [(mbx << 6) + (n & 1) * 32, (mby << 6) + (n >> 1) * 32]
        top = [(self.mbw << 6) - 4, (self.mbh << 6) - 4]
        for i in range(2):
            p[i] = max(lim - q[i], min(top[i] - q[i], p[i]))
        bits = ''
        if has_a and has_c and (abs(p[0] - a[0]) + abs(p[1] - a[1]) > 32 or abs(p[0] - c[0]) + abs(p[1] - c[1]) > 32):
            bit = self.r(2)
            bits = str(bit)
            p = list(a if bit else c)
        mvr = self.mvr
        rx, ry = 1 << (8 + mvr + (mvr >> 1)), 1 << (7 + mvr)
        v = (((p[0] + dx + rx) & (2 * rx - 1)) - rx, ((p[1] + dy + ry) & (2 * ry - 1)) - ry)
        if whole:
            for k in range(4):
                g[(2 * mbx + (k & 1), 2 * mby + (k >> 1))] = v
        else:
            g[(bx, by)] = v
        return bits

    def intra_vec(self, mbx, mby, blocks=range(4)):
        if self.c['bigmv']:
            for k in blocks:
                self.vgrid[(2 * mbx + (k & 1), 2 * mby + (k >> 1))] = (0, 0)

    # ---- frames
    def main_prefix(self, kind):
        c = self.c
        s = ''
        if c['finterp']:
            s += str(self.r(2))
        s += ub(self.count & 3, 2)
        self.count += 1
        if c['rangered']:
            self.rangered = self.r(2) if self.allow_ranged else 0
            s += str(self.rangered)
        return s

    allow_ranged = True
    reset_coded = True
    esc_ok = True

    def i_frame(self, bi=False):
        self.esc_set = False
        self.dq = None
        c = self.c
        s = ''
        plane_acpred = None
        if self.adv:
            s += ('1110' if bi else '110') + '00' + str(self.r(2)) + self.pquant()
            flags = [self.r(2) for _ in range(self.mbw * self.mbh)]
            bits, raw = self.plane(flags)
            s += bits
            self.acraw = raw
            plane_acpred = flags
            self.condover_bits = ''
            self.over = None
            if c['overlap'] and self.q <= 8:
                k = self.r(3)
                s += ['0', '10', '11'][k]
                if k == 2:
                    ov = [self.r(2) for _ in range(self.mbw * self.mbh)]
                    bits2, raw2 = self.plane(ov)
                    s += bits2
                    self.over = (ov, raw2)
        else:
            s += self.main_prefix('I')
            s += ('00' + '1111111' if bi else '01' if c['maxb'] else '0') + ub(self.r(128), 7) + self.pquant()
            if c['extmv']:
                s += ['0', '10', '110', '111'][self.r(4)]
            if c['multires']:
                s += '00'
        ac, ac2 = self.r(3), self.r(3)
        self.dctab = self.r(2)
        s += ['0', '10', '11'][ac] + ['0', '10', '11'][ac2] + str(self.dctab)
        if self.adv and c['dquant']:
            s += self.vopdquant()
        sy = self.set_names(ac2)[0]
        sc = self.set_names(ac)[1]
        coded = {}
        self.cuts = []
        header = s
        for mby in range(self.mbh):
            n = len(self.cuts)
            s = self.cut_row(s, mby, header)
            if len(self.cuts) != n and self.reset_coded:
                coded = {}
            for mbx in range(self.mbw):
                pat = self.r(64)
                s += CBP_I[pat]
                k = mby * self.mbw + mbx
                if not self.adv or self.acraw:
                    s += str(self.r(2))
                if self.adv and self.over and self.over[1]:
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
        return s

    def mvmode_bits(self, mode):
        """mode: 0 1MV, 1 mixed, 2 half, 3 half bilinear, with this frame's table."""
        low = self.q <= 12
        order = [0, 1, 2, 3] if low else [3, 0, 2, 1]
        return ['1', '01', '001', '0000'][order.index(mode)]

    def p_frame(self):
        self.esc_set = False
        c = self.c
        s = ''
        if self.adv:
            s += '0' + '00' + str(self.r(2)) + self.pquant()
        else:
            s += self.main_prefix('P') + '1' + self.pquant()
        self.mvr = 0
        if c['extmv']:
            self.mvr = self.r(4)
            s += ['0', '10', '110', '111'][self.mvr]
        if c['multires'] and not self.adv:
            s += '00'
        mode = self.r(4)
        if c['ic'] and self.r(3) == 0:
            # intensity compensation: its escape, the motion mode again in the same order, then a scale and a shift
            low = self.q <= 12
            order = [0, 1, 2, 3] if low else [3, 0, 2, 1]
            s += '0001' + ['1', '01', '001', '000'][order.index(mode)] + ub(self.r(64), 6) + ub(self.r(64), 6)
        else:
            s += self.mvmode_bits(mode)
        self.half = int(mode >= 2)
        n = self.mbw * self.mbh
        four = [self.r(4) == 0 for _ in range(n)] if mode == 1 else [False] * n
        tr = False
        if mode == 1:
            bits, tr = self.plane([int(x) for x in four])
            s += bits
        skips = [self.r(5) == 0 for _ in range(n)]
        bits, sr = self.plane([int(x) for x in skips])
        s += bits
        mvt, cbt = self.r(4), self.r(4)
        s += ub(mvt, 2) + ub(cbt, 2)
        s += self.vopdquant()
        s += self.ttfrm()
        ac = self.r(3)
        self.dctab = self.r(2)
        s += ['0', '10', '11'][ac] + str(self.dctab)
        intra_blocks = {}
        self.cuts = []
        self.vgrid = {}
        header = s
        for mby in range(self.mbh):
            n_cuts = len(self.cuts)
            s = self.cut_row(s, mby, header)
            if len(self.cuts) != n_cuts:
                intra_blocks = {}
            for mbx in range(self.mbw):
                k = mby * self.mbw + mbx
                if tr:
                    s += str(int(four[k]))
                if sr:
                    s += str(int(skips[k]))
                if four[k]:
                    s += self.mb_4mv(mbx, mby, skips[k], mvt, cbt, ac, intra_blocks)
                elif skips[k]:
                    for b in range(4):
                        intra_blocks[(2 * mbx + (b & 1), 2 * mby + (b >> 1))] = False
                    intra_blocks[('c', mbx, mby)] = False
                    s += self.predict(mbx, mby, 0, True, 0, 0)
                else:
                    s += self.mb_1mv(mbx, mby, mvt, cbt, ac, intra_blocks)
        return s

    def mb_1mv(self, mbx, mby, mvt, cbt, ac, intra_blocks):
        kind = self.r(5)
        s = ''
        if kind == 0:  # intra
            coef = self.r(2)
            s += MV_C[mvt][('intra', 0, coef)]
            self.intra_vec(mbx, mby)
            for b in range(4):
                intra_blocks[(2 * mbx + (b & 1), 2 * mby + (b >> 1))] = True
            intra_blocks[('c', mbx, mby)] = True
            if coef:
                pat = self.r(64)
                s += str(self.r(2)) + CBP_P[cbt][pat]
                bits, q = self.mquant(mbx, mby)
                s += bits
            else:
                pat = 0
                bits, q = self.mquant(mbx, mby)
                s += bits + str(self.r(2))
            return s + self.intra_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
        for b in range(4):
            intra_blocks[(2 * mbx + (b & 1), 2 * mby + (b >> 1))] = False
        intra_blocks[('c', mbx, mby)] = False
        coef = self.r(3) > 0
        s += self.mv_code(mvt, coef)
        s += self.predict(mbx, mby, 0, True, *self.last_d)
        if not coef:
            return s
        pat = self.r(64)
        s += CBP_P[cbt][pat]
        bits, q = self.mquant(mbx, mby)
        s += bits
        code, blocks = self.inter_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
        return s + code + blocks

    def mb_4mv(self, mbx, mby, skip, mvt, cbt, ac, intra_blocks):
        if skip:
            s = ''
            for b in range(4):
                intra_blocks[(2 * mbx + (b & 1), 2 * mby + (b >> 1))] = False
                s += self.predict(mbx, mby, b, False, 0, 0)
            intra_blocks[('c', mbx, mby)] = False
            return s
        pat = self.r(64)
        s = CBP_P[cbt][pat]
        isintra, iscoded = [False] * 6, [False] * 6
        for n in range(4):
            if pat >> (5 - n) & 1:
                if self.r(5) == 0:
                    coef = self.r(2)
                    s += MV_C[mvt][('intra', 0, coef)]
                    isintra[n], iscoded[n] = True, bool(coef)
                    self.intra_vec(mbx, mby, [n])
                else:
                    coef = self.r(2)
                    s += self.mv_code(mvt, coef)
                    iscoded[n] = bool(coef)
                    s += self.predict(mbx, mby, n, False, *self.last_d)
            else:
                s += self.predict(mbx, mby, n, False, 0, 0)
            intra_blocks[(2 * mbx + (n & 1), 2 * mby + (n >> 1))] = isintra[n]
        intras = sum(isintra[:4])
        isintra[4] = isintra[5] = intras >= 3
        iscoded[4], iscoded[5] = bool(pat >> 1 & 1), bool(pat & 1)
        intra_blocks[('c', mbx, mby)] = isintra[4]
        coded_inter = any(not isintra[i] and iscoded[i] for i in range(6))
        if not intras and not coded_inter:
            return s
        bits, q = self.mquant(mbx, mby)
        s += bits
        if intras:
            can = False
            for i in range(6):
                if not isintra[i]:
                    continue
                if i < 4:
                    bx, by = 2 * mbx + (i & 1), 2 * mby + (i >> 1)
                    can = can or intra_blocks.get((bx - 1, by), False) or intra_blocks.get((bx, by - 1), False)
                else:
                    can = can or intra_blocks.get(('c', mbx - 1, mby), False) or intra_blocks.get(('c', mbx, mby - 1), False)
            if can:
                s += str(self.r(2))
        code, blocks = '', ''
        # transform code and blocks in order, intra blocks among them
        name_y, name_c = self.set_names(ac)
        coded_flags = [iscoded[i] and not isintra[i] for i in range(6)]
        mb_code, emit = self.inter_blocks_split(q, ac) if coded_inter else ('', None)
        s += mb_code
        for i in range(6):  # in order: the first escape in the frame says the lengths
            if isintra[i]:
                s += self.dc(i >= 4, q)
                if iscoded[i]:
                    s += self.coefs(name_c if i >= 4 else name_y, 63)
            elif coded_flags[i]:
                s += emit()
        return s

    def inter_blocks_split(self, q, ac):
        """As inter_blocks: the macroblock's code, and a function giving each coded block's bits in turn."""
        code = ''
        name = self.set_names(ac)[1]
        t = TT[self.tt_key()]
        sub = {v: k for k, v in t['subblk'].items()}
        kind, ftype = self.tt
        wide = shape = None
        if kind == 'mb':
            codes = list(t['mb'].items())
            code, (shape, how) = codes[self.r(len(codes))]
            wide = bool(how)
        def part(limit):
            return self.coefs(name, limit)
        def sized(sh):
            if sh == '8x8':
                return part(64)
            if sh in ('8x4_top', '8x4_bottom', '4x8_left', '4x8_right'):
                return part(32)
            if sh in ('8x4', '4x8'):
                return part(32) + part(32)
            p = 1 + self.r(15)
            return sub[p] + ''.join(part(16) for _ in range(bin(p).count('1')))
        def halves():
            k = self.r(3)
            return '0' + part(32) + part(32) if k == 0 else ('10' if k == 1 else '11') + part(32)
        state = {'first': True}
        def emit():
            if kind == 'frame':
                sh = ['8x8', '8x4', '4x8', '4x4'][ftype]
                out = halves() if sh in ('8x4', '4x8') else sized(sh)
            elif state['first']:
                out = sized(shape)
            elif wide:
                out = sized('8x8') if shape == '8x8' else sized('4x4') if shape == '4x4' else halves()
            else:
                codes = list(t['blk'].items())
                c, sh = codes[self.r(len(codes))]
                if not self.c['rtm'] and sh not in ('8x8', '4x4'):
                    out = c + halves()
                else:
                    out = c + sized(sh)
            state['first'] = False
            return out
        return code, emit

    def b_frame(self):
        self.esc_set = False
        c = self.c
        s = ''
        frac = ['000', '001', '010', '011', '100', '101', '110'][self.r(7)]
        if self.adv:
            s += '10' + '00' + str(self.r(2)) + frac + self.pquant()
        else:
            s += self.main_prefix('B') + '00' + frac + self.pquant()
        self.mvr = 0
        if c['extmv']:
            self.mvr = self.r(4)
            s += ['0', '10', '110', '111'][self.mvr]
        half = self.r(2)
        self.half = half
        s += str(1 - half)
        n = self.mbw * self.mbh
        direct = [self.r(4) == 0 for _ in range(n)]
        bits, dr = self.plane([int(x) for x in direct])
        s += bits
        skips = [self.r(4) == 0 for _ in range(n)]
        bits, sr = self.plane([int(x) for x in skips])
        s += bits
        mvt, cbt = self.r(4), self.r(4)
        s += ub(mvt, 2) + ub(cbt, 2)
        s += self.vopdquant()
        s += self.ttfrm()
        ac = self.r(3)
        self.dctab = self.r(2)
        s += ['0', '10', '11'][ac] + str(self.dctab)
        self.cuts = []
        header = s
        for mby in range(self.mbh):
            s = self.cut_row(s, mby, header)
            for mbx in range(self.mbw):
                k = mby * self.mbw + mbx
                if dr:
                    s += str(int(direct[k]))
                if sr:
                    s += str(int(skips[k]))
                if direct[k]:
                    if skips[k]:
                        continue
                    pat = self.r(64)
                    s += CBP_P[cbt][pat]
                    bits, q = self.mquant(mbx, mby)
                    s += bits
                    code, blocks = self.inter_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
                    s += code + blocks
                    continue
                if skips[k]:
                    s += ['0', '10', '11'][self.r(3)]
                    continue
                if self.r(6) == 0:  # intra
                    coef = self.r(2)
                    s += MV_C[mvt][('intra', 0, coef)]
                    if coef:
                        pat = self.r(64)
                        s += str(self.r(2)) + CBP_P[cbt][pat]
                        bits, q = self.mquant(mbx, mby)
                        s += bits
                    else:
                        pat = 0
                        bits, q = self.mquant(mbx, mby)
                        s += bits + str(self.r(2))
                    s += self.intra_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
                    continue
                coef = self.r(3) > 0
                s += self.mv_code(mvt, coef)
                way = self.r(3)
                s += ['0', '10', '11'][way]
                if not coef:
                    continue
                if way == 2:
                    coef2 = self.r(3) > 0
                    s += self.mv_code(mvt, coef2)
                    if not coef2:
                        continue
                pat = self.r(64)
                s += CBP_P[cbt][pat]
                bits, q = self.mquant(mbx, mby)
                s += bits
                code, blocks = self.inter_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
                s += code + blocks
        return s

    def cut_row(self, s, mby, header):
        """At a macroblock row: whether a slice starts here, and if so its bits so far are marked."""
        n = self.c['slices']
        if not n or not mby or mby % n:
            return s
        self.cuts.append((len(s), mby, header if self.r(3) == 0 else None))
        self.esc_set = False  # the escape's lengths are said again
        return s

    def unit(self, bits):
        if not self.adv:
            return L.to_bytes(bits)
        cuts = getattr(self, 'cuts', [])
        out = bytes([0, 0, 1, 13]) if cuts else b''  # only behind a start code does anything else count as a unit
        at = 0
        for pos, row, header in cuts:
            out += escape_bytes(L.to_bytes(bits[at:pos] + '1')) if at == 0 else escape_bytes(L.to_bytes(self.slice_head + bits[at:pos] + '1'))
            out += bytes([0, 0, 1, 11])
            self.slice_head = ub(row, 9) + ('1' + header if header is not None else '0')
            at = pos
        out += escape_bytes(L.to_bytes((self.slice_head if cuts else '') + bits[at:] + '1'))
        self.cuts = []
        return out

    def stream(self, frames):
        kinds = []
        units = [self.unit(self.i_frame())]
        kinds.append('I')
        for i in range(frames - 1):
            if self.c['maxb'] and i % 2 == 1 and i > 1:
                if self.c['bi'] and self.r(2) == 0:
                    units.append(self.unit(self.i_frame(True)))
                else:
                    units.append(self.unit(self.b_frame()))
                kinds.append('B')
            elif self.r(8) == 0:
                units.append(self.unit(self.i_frame()))
                kinds.append('I')
            else:
                units.append(self.unit(self.p_frame()))
                kinds.append('P')
        return units, kinds

CONFIGS = {
    'plain': dict(),
    'vstx0': dict(vstx=0),
    'loop': dict(loop=1),
    'overlap': dict(overlap=1, loop=1),
    'extmv': dict(extmv=1),
    'fastuv': dict(fastuv=1, loop=1),
    'dq1': dict(dquant=1, loop=1),
    'dq2': dict(dquant=2),
    'dq1ov': dict(dquant=1, overlap=1),
    'quant1': dict(quant=1),
    'quant2': dict(quant=2),
    'quant3': dict(quant=3),
    'rtm0': dict(rtm=0),
    'finterp': dict(finterp=1),
    'b': dict(maxb=1, loop=1),
    'bdq': dict(maxb=1, dquant=1),
    'rangered': dict(rangered=1),
    'simple': dict(profile=0, fastuv=1),
    'simplevs': dict(profile=0, fastuv=1, vstx=0),
    'complex': dict(profile=8, loop=1, maxb=1, overlap=1, dquant=1, extmv=1),
    'multires': dict(multires=1),
    'slices': dict(slices=2),
    'slices1': dict(slices=1, loop=1),
    'slicesov': dict(slices=2, loop=1, overlap=1, dquant=1),
    'slicesb': dict(slices=3, loop=1, maxb=1),
    'map': dict(mapy=3, mapuv=5, loop=1),
    'mapy': dict(mapy=7),
    'ic': dict(ic=1),
    'icl': dict(ic=1, loop=1),
    'icb': dict(ic=1, maxb=1),
    'icbl': dict(ic=1, maxb=1, loop=1),
    'bi': dict(maxb=1, bi=1),
    'bil': dict(maxb=1, bi=1, loop=1),
    'bio': dict(maxb=1, bi=1, loop=1, overlap=1),
    'bid': dict(maxb=1, bi=1, loop=1, dquant=1),
    'big': dict(bigmv=1),
    'bigb': dict(bigmv=1, maxb=1),
    'bigbl': dict(bigmv=1, maxb=1, loop=1),
    'bigx': dict(bigmv=1, maxb=1, extmv=1),
}

def check(tag, name, cfg, seed, frames, w, h):
    g = Gen(tag, w, h, seed, **cfg)
    units, kinds = g.stream(frames)
    a, _, fails, size = W.decode(tag, w, h, g.priv, units)
    b, damaged = C.ours(tag, w, h, g.priv, units)
    n = min(len(a), len(b))
    zeros = [bool(a[i][0].max() == 0 and a[i][1].max() == 0) for i in range(len(a))]
    same = [all(np.array_equal(a[i][c], b[i][c]) for c in range(3)) for i in range(n)]
    good = sum(same)
    msg = ''
    if False in same:
        f = same.index(False)
        ms = C.diff_mbs(a[f], b[f], w, h)
        msg = 'first bad %d%s (%s): %d MBs, %d luma, %d chroma, max %d, e.g. %s' % (
            f, ' [Windows: zeros]' if zeros[f] else '', kinds[f] if f < len(kinds) else '?', len(ms), sum(m[2] for m in ms), sum(m[3] for m in ms),
            max(m[4] for m in ms) if ms else 0, [tuple(int(v) for v in m[:2]) for m in ms[:3]])
    print('%s %-9s seed %d: %s Windows %d, GVG %d (damaged %d), identical %d %s' % (tag, name, seed, ''.join(kinds), len(a), len(b), damaged, good, msg), flush=True)
    return good == n and n == len(units)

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
    frames = int(opt('--frames', '8'))
    tag = opt('--tag', 'WMV3')
    size = opt('--size', '96x96')
    w, h = [int(x) for x in size.split('x')]
    names = args or list(CONFIGS)
    ok = 0
    for name in names:
        ok += check(tag, name, CONFIGS[name], seed, frames, w, h)
    print(ok, 'of', len(names), 'configurations identical')
