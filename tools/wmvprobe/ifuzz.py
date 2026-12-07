# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random hand-built interlaced streams (INTERLACE = 1), Windows' decoder against GVG's, as fuzz.py does for progressive
ones. Interlaced frame pictures (FCM 10) so far: I and BI pictures, each macroblock's luma by frame or by fields.

  python ifuzz.py [CONFIG ...] [--seed N] [--seeds N] [--frames N] [--size WxH]
"""
import sys
import numpy as np
import wmvlib as W, compare_frames as C, fuzz as F, ilab as I

ub = F.ub
CBP_I = F.CBP_I

class IGen(F.Gen):
    def __init__(self, w, h, seed, **cfg):
        super().__init__('WVC1', w, h, seed, **cfg)

    def make_priv(self):
        c = self.c
        return I.priv(self.w, self.h, loop=c['loop'], fastuv=c['fastuv'], extmv=c['extmv'], dquant=c['dquant'], vstx=c['vstx'],
                      overlap=c['overlap'], quant=c['quant'], extdmv=c.get('extdmv', 0))

    def i_frame(self, bi=False):
        """An interlaced frame I (or BI) picture."""
        self.esc_set = False
        self.dq = None
        c = self.c
        n = self.mbw * self.mbh
        s = '10' + ('1110' if bi else '110') + '00' + str(self.r(2)) + str(self.r(2) if c.get('uvsamp') else 0) + self.pquant()
        p_field = c.get('field', 2)
        fieldtx = [int(self.r(p_field) == 0) if p_field else 0 for _ in range(n)]
        self.fieldtx = fieldtx
        bits, fraw = self.plane(fieldtx)
        s += bits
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
        self.cuts = []
        for mby in range(self.mbh):
            for mbx in range(self.mbw):
                k = mby * self.mbw + mbx
                if fraw:
                    s += str(fieldtx[k])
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
        return s

    def imv(self, tab):
        """A vector difference's bits (data/imv_codes.json): small classes, now and then the escape."""
        codes = IMV[tab]
        if self.c.get('esc') and self.r(12) == 0:
            m = getattr(self, 'imvr', 0)
            kx, ky = 9 + m + (m >> 1), 8 + m
            return codes['esc'] + ub(self.r(1 << kx), kx) + ub(self.r(1 << ky), ky)
        mx = self.c.get('mvclass', 3)
        while True:
            cx, cy = self.r(mx + 1), self.r(min(mx, 7) + 1)
            if cx or cy:
                break
        s = codes[(cx, cy)]
        for k, c in enumerate((cx, cy)):
            if c:
                ext = (getattr(self, 'dmvr', 0) >> k) & 1
                s += ub(self.r(1 << (c - 1 + ext)), c - 1 + ext) + str(self.r(2))
        return s

    def p_frame_i(self):
        """An interlaced frame P picture of random macroblocks, of the kinds the configuration allows."""
        self.esc_set = False
        self.dq = None
        c = self.c
        n = self.mbw * self.mbh
        s = '10' + '0' + '00' + str(self.r(2)) + '0' + self.pquant()
        self.imvr = 0
        if c['extmv']:
            self.imvr = self.r(4) if c.get('mvrange', 1) else 0
            s += ['0', '10', '110', '111'][self.imvr]
        self.dmvr = 0
        if c.get('extdmv'):
            self.dmvr = self.r(4)
            s += ['0', '10', '110', '111'][self.dmvr]
        four = self.r(2) if c.get('four', 1) else 0
        if c.get('kinds') and all(k.startswith('4mv') for k in c['kinds']):
            four = 1
        s += str(four)
        if c.get('ic') and self.r(2):
            s += '1' + ub(self.r(64), 6) + ub(self.r(64), 6)
        else:
            s += '0'
        skips = [int(self.r(8) != 0) if c.get('skipmost') else int(self.r(c.get('skip', 5)) == 0) for _ in range(n)]
        bits, sr = self.plane(skips)
        s += bits
        mt, vt, ct, b2, b4 = self.r(4), self.r(4), self.r(8), self.r(4), self.r(4)
        s += ub(mt, 2) + ub(vt, 2) + ub(ct, 3) + ub(b2, 2) + (ub(b4, 2) if four else '')
        s += self.vopdquant()
        if c.get('tt4'):
            self.tt = ('frame', 3)
            s += '1' + '11'
        else:
            s += self.ttfrm()
        ac = self.r(3)
        self.dctab = self.r(2)
        s += ['0', '10', '11'][ac] + str(self.dctab)
        modes = MODES['%d%d' % (four, mt)]
        allowed = [k for k in c.get('kinds', IMB_ALL) if k in modes]
        cbpc = CBPI[ct]
        for mby in range(self.mbh):
            for mbx in range(self.mbw):
                k = mby * self.mbw + mbx
                if sr:
                    s += str(skips[k])
                if skips[k]:
                    continue
                kind = allowed[self.r(len(allowed))]
                s += modes[kind]
                if kind == 'intra':
                    s += str(self.r(2))
                    pat = self.r(64) if self.r(3) else 0
                    s += ('1' + cbpc[pat]) if pat else '0'
                    s += str(self.r(2))
                    bits, q = self.mquant(mbx, mby)
                    s += bits + self.intra_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
                    continue
                pat = 1 + self.r(63) if '+cbp' in kind else 0
                if pat:
                    s += cbpc[pat]
                if kind.startswith('2mv'):
                    bp, nb = self.r(4), 2
                    s += BP['2mv%d' % b2][bp]
                elif kind.startswith('4mv'):
                    bp, nb = self.r(16), 4
                    s += BP['4mv%d' % b4][bp]
                else:
                    bp, nb = (0 if kind.startswith('1mv0') else 1), 1
                for m in range(nb):
                    if bp >> (nb - 1 - m) & 1:
                        s += self.imv(vt)
                if pat:
                    bits, q = self.mquant(mbx, mby)
                    s += bits
                    code, blocks = self.inter_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
                    s += code + blocks
        return s

    def b_frame_i(self):
        """An interlaced frame B picture of random macroblocks (ifb.py's layout)."""
        self.esc_set = False
        self.dq = None
        c = self.c
        n = self.mbw * self.mbh
        s = '10' + '10' + '00' + str(self.r(2)) + '0' + self.pquant()
        s += ['000', '001', '010', '011', '100', '101', '110'][self.r(7) if c.get('bfrac') is None else c['bfrac']]
        self.imvr = 0
        if c['extmv']:
            self.imvr = self.r(4)
            s += ['0', '10', '110', '111'][self.imvr]
        self.dmvr = 0
        if c.get('extdmv'):
            self.dmvr = self.r(4)
            s += ['0', '10', '110', '111'][self.dmvr]
        s += '0'
        skips = [int(self.r(c.get('bskip', 5)) == 0) for _ in range(n)]
        directs = [int(self.r(c.get('bdirect', 4)) == 0 or bool(skips[k] and not c.get('bskipnd'))) for k in range(n)]
        bits, dr = self.plane(directs)
        s += bits
        bits, sr = self.plane(skips)
        s += bits
        mt, vt, ct, b2, b4 = self.r(4), self.r(4), self.r(8), self.r(4), self.r(4)
        s += ub(mt, 2) + ub(vt, 2) + ub(ct, 3) + ub(b2, 2) + ub(b4, 2)
        s += self.vopdquant()
        s += self.ttfrm()
        ac = self.r(3)
        self.dctab = self.r(2)
        s += ['0', '10', '11'][ac] + str(self.dctab)
        modes = MODES['0%d' % mt]
        allowed = [k for k in c.get('bkinds', IMB_ALL[:9]) if k in modes]
        cbpc = CBPI[ct]
        ways = c.get('ways', (0, 1, 2))
        for k in range(n):
            mbx, mby = k % self.mbw, k // self.mbw
            if sr:
                s += str(skips[k])
            if skips[k]:
                if dr:
                    s += str(directs[k])
                if not directs[k]:
                    s += ['0', '10', '11'][ways[self.r(len(ways))]]
                continue
            kind = allowed[self.r(len(allowed))]
            s += modes[kind]
            if kind == 'intra':
                s += str(self.r(2))
                pat = self.r(64) if self.r(3) else 0
                s += ('1' + cbpc[pat]) if pat else '0'
                s += str(self.r(2))
                bits, q = self.mquant(mbx, mby)
                s += bits + self.intra_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
                continue
            if dr:
                s += str(directs[k])
            pat = 1 + self.r(63) if '+cbp' in kind else 0
            if not directs[k]:
                t = ways[self.r(len(ways))]
                if kind.startswith('1mv0') and t == 2:
                    t = 0
                s += ['0', '10', '11'][t]
                field = kind.startswith('2mv')
                if field and t != 2:
                    s += str(self.r(2)) if c.get('sw', 2) == 2 else str(c['sw'])
                if pat:
                    s += cbpc[pat]
                if t == 2:
                    nb = 4 if field else 2
                    bp = self.r(1 << nb)
                    s += BP[('4mv%d' if field else '2mv%d') % (b4 if field else b2)][bp]
                elif field:
                    nb, bp = 2, self.r(4)
                    s += BP['2mv%d' % b2][bp]
                else:
                    nb, bp = 1, 0 if kind.startswith('1mv0') else 1
                for m in range(nb):
                    if bp >> (nb - 1 - m) & 1:
                        s += self.imv(vt)
            elif pat:
                s += cbpc[pat]
            if pat:
                bits, q = self.mquant(mbx, mby)
                s += bits
                code, blocks = self.inter_blocks([pat >> (5 - i) & 1 for i in range(6)], q, ac)
                s += code + blocks
        return s

    def stream(self, frames):
        units, kinds = [], []
        for i in range(frames):
            if i >= 2 and self.c.get('b') and i % 2 == 0:
                units.append(self.unit(self.b_frame_i()))
                kinds.append('B')
                continue
            if i and self.c.get('p'):
                units.append(self.unit(self.p_frame_i()))
                kinds.append('P')
                continue
            bi = bool(self.c.get('bi')) and i > 0 and self.r(2) == 0
            units.append(self.unit(self.i_frame(bi)))
            kinds.append('b' if bi else 'I')
        return units, kinds

import json as _json, os as _os
_D = lambda n: _json.load(open(_os.path.join(_os.path.dirname(_os.path.abspath(__file__)), 'data', n)))
IMV = {int(t): {('esc' if v[0] == 'esc' else tuple(v)): c for c, v in tab.items()} for t, tab in _D('imv_codes.json').items()}
CBPI = {int(t): {v: c for c, v in tab.items()} for t, tab in _D('icbp_codes.json').items()}
BP = {k: {v: c for c, v in tab.items()} for k, tab in _D('ibp_codes.json').items()}
MODES = {k: {v: c for c, v in tab.items()} for k, tab in _D('imbmode_codes.json').items()}
IMB_ALL = ['1mv', '1mv+cbp frame', '1mv+cbp field', '1mv0+cbp frame', '1mv0+cbp field', '2mv', '2mv+cbp frame', '2mv+cbp field',
           'intra', '4mv', '4mv+cbp frame', '4mv+cbp field', '4mvf', '4mvf+cbp frame', '4mvf+cbp field']

CONFIGS = {
    'i': dict(),
    'iframe': dict(field=0),
    'ifield': dict(field=1),
    'idc': dict(pat=1),
    'iloop': dict(loop=1),
    'iover': dict(overlap=1),
    'iloopover': dict(overlap=1, loop=1),
    'idq': dict(dquant=1),
    'idq2': dict(dquant=2, loop=1),
    'iquant1': dict(quant=1),
    'iuv': dict(uvsamp=1),
    'ibi': dict(bi=1, loop=1, overlap=1),
    'p1mv': dict(p=1, vstx=0, four=0, kinds=['1mv']),
    'p1mvc': dict(p=1, vstx=0, four=0, kinds=['1mv', '1mv+cbp frame', '1mv+cbp field', '1mv0+cbp frame', '1mv0+cbp field']),
    'pintra': dict(p=1, vstx=0, four=0, kinds=['intra']),
    'p2mv': dict(p=1, vstx=0, four=0, kinds=['2mv']),
    'p4mv': dict(p=1, vstx=0, kinds=['4mv']),
    'p4mvf': dict(p=1, vstx=0, kinds=['4mvf']),
    'pall': dict(p=1, vstx=0),
    'pallt': dict(p=1),
    'ploop': dict(p=1, loop=1),
    'pdq': dict(p=1, dquant=1),
    'pdq2': dict(p=1, dquant=2, loop=1),
    'pbig': dict(p=1, mvclass=8, esc=1),
    'pext': dict(p=1, extmv=1, mvclass=8, esc=1),
    'pic': dict(p=1, ic=1),
    'pover': dict(p=1, overlap=1, loop=1),
    'pquant': dict(p=1, quant=1),
    'pdmv': dict(p=1, extmv=1, extdmv=1, mvclass=8),
    'bdirect': dict(p=1, b=1, vstx=0, bdirect=1),
    'bfwd': dict(p=1, b=1, vstx=0, bdirect=100, ways=(0, 1), bkinds=['1mv']),
    'b1mv': dict(p=1, b=1, vstx=0, bdirect=100, bkinds=['1mv', '1mv+cbp frame', '1mv+cbp field', '1mv0+cbp frame', '1mv0+cbp field']),
    'b2mv': dict(p=1, b=1, vstx=0, bdirect=100, bkinds=['2mv', '2mv+cbp frame', '2mv+cbp field']),
    'bintra': dict(p=1, b=1, vstx=0, bdirect=100, bkinds=['intra']),
    'bskip': dict(p=1, b=1, vstx=0, bskip=1, bskipnd=1),
    'bskipd': dict(p=1, b=1, vstx=0, bskip=1, bdirect=1),
    'ball': dict(p=1, b=1),
    'pmix': dict(p=1, loop=1, dquant=1, extmv=1, ic=1, overlap=1),
    'iall': dict(loop=1, overlap=1, dquant=1, quant=1),
}

def check(name, cfg, seed, frames, w, h, quiet=False):
    g = IGen(w, h, seed, **cfg)
    units, kinds = g.stream(frames)
    a, _, fails, size = W.decode('WVC1', w, h, g.priv, units)
    b, damaged = C.ours('WVC1', w, h, g.priv, units)
    n = min(len(a), len(b))
    zeros = [bool(a[i][0].max() == 0 and a[i][1].max() == 0) for i in range(len(a))]
    same = [all(np.array_equal(a[i][c], b[i][c]) for c in range(3)) for i in range(n)]
    msg = ''
    if False in same:
        f = same.index(False)
        ms = C.diff_mbs(a[f], b[f], w, h)
        msg = 'first bad %d%s (%s): %d MBs, %d luma, %d chroma, max %d, e.g. %s' % (
            f, ' [Windows: zeros]' if zeros[f] else '', kinds[f] if f < len(kinds) else '?', len(ms), sum(m[2] for m in ms),
            sum(m[3] for m in ms), max(m[4] for m in ms) if ms else 0, [tuple(int(v) for v in m[:2]) for m in ms[:4]])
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
    frames = int(opt('--frames', '4'))
    w, h = [int(x) for x in opt('--size', '64x64').split('x')]
    names = args or list(CONFIGS)
    ok = total = 0
    for name in names:
        for sd in range(seed, seed + seeds):
            ok += check(name, CONFIGS[name], sd, frames, w, h, quiet=seeds > 1)
            total += 1
    print(ok, 'of', total, 'identical')
