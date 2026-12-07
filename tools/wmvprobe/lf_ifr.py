# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The loop filter in interlaced frame pictures: random I pictures (ifuzz.IGen) decoded by Windows with LOOPFILTER 1 and
0, and where they differ, by line within the macroblock and column within the block; then models of the filter tried
against Windows' output.

  python lf_ifr.py [--seeds N] [--field P]
"""
import sys
import numpy as np
import wmvlib as W, ifuzz as Z, ilab as I, lf_read as R

def pair(seed, w=64, h=64, **cfg):
    g = Z.IGen(w, h, seed, loop=1, **cfg)
    units, kinds = g.stream(1)
    a, _, _, _ = W.decode('WVC1', w, h, g.priv, units)
    p0 = I.priv(w, h, loop=0, vstx=g.c['vstx'])
    u, _, _, _ = W.decode('WVC1', w, h, p0, units)
    return g, a[0], u[0]

def where(seeds, **cfg):
    rows = np.zeros(16, int)
    cols = np.zeros(8, int)
    crow = np.zeros(8, int)
    for s in seeds:
        g, a, u = pair(s, **cfg)
        d = a[0].astype(int) != u[0].astype(int)
        inner = d.reshape(d.shape[0], -1, 8)[:, :, 2:6].reshape(d.shape[0], -1)  # (away from vertical edges)
        rows += inner.reshape(-1, 16, inner.shape[1]).any(axis=2).sum(axis=0)
        cols += d.reshape(d.shape[0], -1, 8).any(axis=0).sum(axis=0)
        dc = a[1].astype(int) != u[1].astype(int)
        crow += dc.reshape(-1, 8, dc.shape[1]).any(axis=2).sum(axis=0)
    print('luma lines changed, by line of the macroblock:', list(rows))
    print('luma columns changed, by column of the block: ', list(cols))
    print('chroma lines changed, by line of the block:   ', list(crow))

def hedge(img, y, step, pq, x0=0, x1=None):
    """A horizontal edge between frame lines y - step and y, filtered at lines of step: groups of 4 columns."""
    h, w = img.shape
    flat = img.reshape(-1)
    for x in range(x0, x1 if x1 is not None else w, 4):
        base = y * w + x
        if R.line(flat, base + 2, step * w, pq):
            for k in (0, 1, 3):
                R.line(flat, base + k, step * w, pq)

def vedge(img, x, pq, field):
    """A vertical edge at column x: groups of 4 frame lines, or (field) of 4 lines of each field."""
    h, w = img.shape
    flat = img.reshape(-1)
    if not field:
        for y0 in range(0, h, 4):
            base = y0 * w + x
            if R.line(flat, base + 2 * w, 1, pq):
                for k in (0, 1, 3):
                    R.line(flat, base + k * w, 1, pq)
    else:
        for y0 in range(0, h, 8):
            for par in (0, 1):
                base = (y0 + par) * w + x
                if R.line(flat, base + 4 * w, 1, pq):
                    for k in (0, 1, 3):
                        R.line(flat, base + 2 * k * w, 1, pq)

def field_model(u, pq, fieldtx, mbw, mbh, vfield=False, luma=True):
    img = u.astype(int).copy()
    h, w = img.shape
    n = 16 if luma else 8
    for mby in range(mbh):
        for mbx in range(mbw):
            x0, x1 = mbx * n, mbx * n + n
            if mby:
                for par in (0, 1):
                    hedge(img, mby * n + par, 2, pq, x0, x1)
            if luma and not fieldtx[mby * mbw + mbx]:
                for par in (0, 1):
                    hedge(img, mby * n + 8 + par, 2, pq, x0, x1)
    for x in range(8, w, 8):
        vedge(img, x, pq, vfield)
    return img

def filt_plane(img, pq, hrows, vcols, field_rows):
    """Filters a plane: horizontal edges at the frame lines hrows (each a list of (y, step)), then vertical ones at
    vcols. step 1: the edge's lines are frame lines; 2: the lines of the edge's field."""
    h, w = img.shape
    flat = img.reshape(-1)
    for y, step in hrows:
        for x in range(0, w, 4):
            base = y * w + x
            if R.line(flat, base + 2, step * w, pq):
                for k in (0, 1, 3):
                    R.line(flat, base + k, step * w, pq)
    for x in vcols:
        for y0 in range(0, h, 4):
            if field_rows:
                # (four lines of one field)
                for par in (0, 1):
                    pass
            base = y0 * w + x
            if R.line(flat, base + 2 * w, 1, pq):
                for k in (0, 1, 3):
                    R.line(flat, base + k * w, 1, pq)

def model(u, pq, kind):
    img = u.astype(int).copy()
    h, w = img.shape
    if kind == 'progressive':
        hr = [(y, 1) for y in range(8, h, 8)]
    elif kind == 'fields at 8':
        # each field's block edges: field lines 4, 8, ... of 8 x 8 field blocks? frame lines 8k and 8k + 1
        hr = [(y + par, 2) for y in range(8, h, 8) for par in (0, 1)]
    elif kind == 'fields at 16':
        hr = [(y + par, 2) for y in range(16, h, 16) for par in (0, 1)]
    filt_plane(img, pq, hr, range(8, w, 8), False)
    return img

if __name__ == '__main__':
    a_ = sys.argv[1:]
    n = int(a_[a_.index('--seeds') + 1]) if '--seeds' in a_ else 4
    field = int(a_[a_.index('--field') + 1]) if '--field' in a_ else 2
    if '--where' in a_:
        for f in (0, 1):
            print('all macroblocks %s:' % ('by fields' if f else 'by frame'))
            where(range(1, n + 1), field=f, vstx=0)
    for vfield in (False, True):
        good = [0, 0, 0]
        for s in range(1, n + 1):
            g, a, u = pair(s, field=field, vstx=0)
            for c in range(3):
                m = field_model(u[c], g.q, g.fieldtx, g.mbw, g.mbh, vfield, c == 0)
                good[c] += np.array_equal(m, a[c].astype(int))
        print('vertical edges by %s: luma %d of %d, Cb %d, Cr %d the same as Windows' % ('fields' if vfield else 'frame lines', good[0], n, good[1], good[2]))
