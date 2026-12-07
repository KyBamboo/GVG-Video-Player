# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: random frames (x8model's generator, as x8_fuzz.py) and, for each one that differs from Windows, the
first differing block's decisions (range, orientation symbol, prediction, flat, DC level, AC codes, estimate) and
the neighbours', with the difference.

  python x8_dbg2.py N SEED W H Q [loop] [k=v odds]
"""
import sys, random
import numpy as np
import x8lab as X
import x8model as M
import x8_fuzz as FZ
import w8lab as E

M.HYP['dc_tables'] = list(range(8))
n, seed, w, h, q = (int(a) for a in sys.argv[1:6])
opts = sys.argv[6:]
loop = 'loop' in opts
odds = {k: float(v) for k, v in (o.split('=') for o in opts if '=' in o)}
priv = E.settings(loop=int(loop))
INFO = {}
_rec = M.reconstruct
_cur = [None]


def reconstruct(pred, flat, pred_no, lv, final, coefs, m, q, scan, corner, qm=False):
    INFO[_cur[0]].update(flat=int(flat), pred=pred_no, lv=lv, final=int(final), coefs=list(coefs), qm=int(qm))
    return _rec(pred, flat, pred_no, lv, final, coefs, m, q, scan, corner, qm)


M.reconstruct = reconstruct
_luma, _chroma, _orient, _range = M.X8Model.luma, M.X8Model.chroma, M.X8Model.orient, M.X8Model.luma_range


def luma(self, by, bx):
    _cur[0] = ('Y', by, bx)
    INFO[_cur[0]] = dict(est=self.est(by, bx))
    _luma(self, by, bx)


def chroma(self, plane, cy, cx):
    _cur[0] = ('U' if plane is self.U else 'V', cy, cx)
    INFO[_cur[0]] = {}
    _chroma(self, plane, cy, cx)


def orient(self):
    r = _orient(self)
    INFO[_cur[0]]['raw'] = r
    return r


def luma_range(self, e, by, bx):
    r = _range(self, e, by, bx)
    INFO[_cur[0]]['range'] = r
    return r


M.X8Model.luma, M.X8Model.chroma, M.X8Model.orient, M.X8Model.luma_range = luma, chroma, orient, luma_range
rng = random.Random(seed)
np.set_printoptions(linewidth=200)
shown = 0
for i in range(n):
    INFO.clear()
    m = M.X8Model(w, h, q, rng=rng, odds=odds, loop=loop)
    m.run()
    f = X.frame(m.bits, q, w, h, priv=priv)
    if f is None:
        print('frame %d refused' % i)
        continue
    d = FZ.first_diff(m, f, w, h)
    if d is None:
        continue
    pl = 'YUV'.index(d[0])
    by, bx = map(int, d[2:-1].split(','))
    P = (m.Y, m.U, m.V)[pl]
    me = dict(INFO[(d[0], by, bx)])
    nb = {k: INFO.get((d[0],) + k, {}).get('pred') for k in ((by, bx - 1), (by - 1, bx), (by - 1, bx - 1))}
    good = []
    if d[0] == 'Y':
        saved = dict(INFO)
        for k in range(12):
            M.HYP['force'] = {(by, bx): k}
            md = M.X8Model(w, h, q, bits=m.bits, loop=loop)
            try:
                md.run()
            except Exception:
                continue
            if np.array_equal(md.Y[by * 8:by * 8 + 8, bx * 8:bx * 8 + 8], f[0][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8]):
                good.append(k)
        M.HYP['force'] = {}
        INFO.clear()
        INFO.update(saved)
    me.pop('coefs', None)
    print('frame %d %s: %s; left/top/top-left preds %s; predictions that make it right: %s' % (
        i, d, me, list(nb.values()), good), flush=True)
    if 'show' in opts:
        print((f[pl][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8].astype(int) - P[by * 8:by * 8 + 8, bx * 8:bx * 8 + 8]))
