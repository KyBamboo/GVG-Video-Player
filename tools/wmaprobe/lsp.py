# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA's LSP-coded exponents, measured from Windows' decoder (tools/wmaprobe).

A stream whose codec data flags have bit 0 clear codes each channel's
exponents as ten indices. The probes use 8 kHz mono at 8 kbit/s (no noise
coding): a frame-long block with the bits under test, then a level-1
coefficient at every bin up to the limit, which reads back the exponent
curve E (relative to its largest) bin by bin.
  bits    how many bits the exponents take: the frame parses cleanly after 37
  model   E^-4 is a polynomial of degree 10 in w = cos(pi i / n) (other powers
          and grids are not)
  split   it is a part from the even indices plus a part from the odd ones:
          for an even and an odd field, the curves of the four code
          combinations are linearly dependent; for two even (or two odd)
          fields they are not
  book    the values: with G = (1+w) prod_even (w - x)^2 + (1-w) prod_odd (w - x)^2,
          two curves that differ in one even field differ (scaled right, which
          a third and fourth curve fix) by a polynomial whose double roots are
          the other even fields' values and whose simple root is the mean of
          the old and new value; likewise odd. That gives every field's value
          at the middle code, then every other code's; a joint fit over all
          the curves refines them, and random code combinations check them
          -> results/lsp.json
  norm    E is relative to its largest over the whole block (bins above the
          limit too), and a short block takes the curve on its own grid
Usage: lsp.py [bits|model|split|book|norm|all] [--out DIR]
"""
import json, math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmalib as w

FMT = w.Format(8000, 1, 8000, 0x26)  # LSP exponents, block sizes 512 and 256, table A, no noise coding
WIDTHS = [3, 4, 4, 4, 4, 4, 4, 4, 3, 3]  # what `bits` finds, field by field (see `book`)
MID = [1 << (b - 1) for b in WIDTHS]
_cache = {}

def bits_of(codes):
    return ''.join(format(c, '0%db' % b) for c, b in zip(codes, WIDTHS))

def curve(codes, k=0):
    """The exponent curve E the decoder gives for these indices, below the coefficient limit."""
    key = (tuple(codes), k)
    if key not in _cache:
        nc = FMT.ncoef(k)
        c = FMT.codes()
        blocks = w.frames_of(FMT, {'size': k, 'coded': (1,), 'gain': 60, 'expbits': bits_of(codes),
                                   'coef': c.coef(0, 1) * nc})
        _cache[key] = w.block_coefs(FMT, w.run(FMT, blocks), blocks, 0, scale=FMT.unit(k))[:nc]
    return _cache[key]

def grid(n, N=None):
    return np.cos(np.arange(n) * np.pi / (N or n))

def model(x, wc):
    a = np.prod([(wc - v) ** 2 for v in x[0::2]], axis=0)
    b = np.prod([(wc - v) ** 2 for v in x[1::2]], axis=0)
    return (1 + wc) * a + (1 - wc) * b

def cosfit(G, wc, deg=10):
    """Least squares in Chebyshev polynomials of w; the relative residual and the fit."""
    c = np.polynomial.chebyshev.chebfit(wc, G, deg)
    r = np.polynomial.chebyshev.chebval(wc, c) - G
    return math.sqrt(np.mean(r ** 2) / np.mean(G ** 2)), c

# ---------------------------------------------------------------------------

def bits(out):
    c = FMT.codes()
    good = []
    for L in range(0, 60):
        for fill in '01':
            blocks = w.frames_of(FMT, {'size': 0, 'coded': (1,), 'gain': 60, 'expbits': fill * L,
                                       'coef': c.coef(0, 1) + c.coef(4, 1) + c.eob})
            cc = w.block_coefs(FMT, w.run(FMT, blocks), blocks, 0)
            m = np.abs(cc).max()
            if m > 0 and list(np.nonzero(np.abs(cc) > 1e-3 * m)[0]) == [0, 5]:
                good.append((L, fill))
    print('exponent bits after which the frame parses cleanly: %s' % good)

def model_check(out):
    rng = np.random.default_rng(1)
    for t in range(3):
        codes = [int(rng.integers(0, 1 << b)) for b in WIDTHS]
        E = curve(codes)
        line = []
        for gname, wc in (('i pi/n', grid(FMT.frame_len)[:len(E)]),
                          ('(i+1/2) pi/n', np.cos((np.arange(len(E)) + 0.5) * np.pi / FMT.frame_len))):
            res = ['E^%g %.0e' % (p, cosfit(E ** p, wc)[0]) for p in (-1, -2, -4, -8)]
            line.append('%s: %s' % (gname, ', '.join(res)))
        print('codes %s: relative residual of degree-10 fits, on %s' % (codes, '; on '.join(line)))

def split(out):
    def G(codes):
        return curve(codes) ** -4.0
    worst = {True: 0.0, False: 1.0}
    for i in range(10):
        for j in range(i + 1, 10):
            cs = []
            for a in (0, MID[i]):
                for b in (0, MID[j]):
                    c = list(MID)
                    c[i] ^= a
                    c[j] ^= b
                    cs.append(G(c))
            M = np.array([v / np.linalg.norm(v) for v in cs]).T
            s = np.linalg.svd(M, compute_uv=False)
            cross = (i + j) % 2 == 1
            worst[cross] = max(worst[cross], s[-1] / s[0]) if cross else min(worst[cross], s[-1] / s[0])
    print('the four curves of two fields\' codes, smallest singular value / largest:')
    print('  an even and an odd field: at most %.1e (dependent: the noise floor)' % worst[True])
    print('  two even or two odd fields: at least %.1e (independent)' % worst[False])

# ---------------------------------------------------------------------------

def difference(i, ci, j, cj, base):
    """U(field i at base) - U(field i at ci), up to a factor: field j (other parity) also moves, to fix the scales."""
    curves = []
    for a in (base[i], ci):
        for b in (base[j], cj):
            c = list(base)
            c[i], c[j] = a, b
            curves.append(curve(c) ** -4.0)
    M = np.array(curves).T
    nrm = np.linalg.norm(M, axis=0)
    t = np.linalg.svd(M / nrm, full_matrices=False)[2][-1] / nrm
    D = t[0] * curves[0] + t[2] * curves[2]
    wc = grid(FMT.frame_len)[:len(D)]
    p = np.polynomial.chebyshev.cheb2poly(np.polynomial.chebyshev.chebfit(wc, D, 10))
    return list(np.roots(p[::-1]))

def pairs(roots):
    """The closest pairs of roots (double roots split by noise), and what is left."""
    r = list(roots)
    out = []
    while len(r) > 1:
        best = min(((abs(r[a] - r[b]), a, b) for a in range(len(r)) for b in range(a + 1, len(r))))
        _, a, b = best
        out.append(((r[a] + r[b]) / 2).real)
        r = [z for k, z in enumerate(r) if k not in (a, b)]
    return out, r

def partner(i):
    return i + 1 if i < 9 else i - 1

def book(out):
    # the middle codes' values: field i's difference shows the other four of its half as double roots
    mid = {}
    for par in (0, 1):
        doubles = {}
        for i in range(par, 10, 2):
            j = partner(i)
            # (field i's top bit flipped: code 0; field j's likewise)
            r = [z for z in difference(i, 0, j, 0, MID) if abs(z - (1 if par else -1)) > 1e-3]
            d, single = pairs(r)
            doubles[i] = sorted(d)[-4:] if len(d) > 4 else sorted(d)
        allv = sorted(v for d in doubles.values() for v in d)
        clusters = []
        for v in allv:
            if clusters and abs(v - clusters[-1][-1]) < 0.01:
                clusters[-1].append(v)
            else:
                clusters.append([v])
        values = [float(np.mean(c)) for c in clusters]
        for i in range(par, 10, 2):
            missing = [v for v in values if all(abs(v - d) > 0.01 for d in doubles[i])]
            if len(missing) != 1:
                sys.exit('field %d: the middle value is not clear (%s)' % (i, missing))
            mid[i] = missing[0]
    print('middle codes\' values: %s' % ' '.join('%.4f' % mid[i] for i in range(10)))
    # every code: the simple root left once the factor and the other fields' double roots are taken out
    vals = {}
    for i, b in enumerate(WIDTHS):
        j = partner(i)
        others = [mid[k] for k in range(i % 2, 10, 2) if k != i]
        for c in range(1 << b):
            if c == MID[i]:
                vals[(i, c)] = mid[i]
                continue
            r = [z for z in difference(i, c, j, 0, MID) if abs(z - (1 if i % 2 else -1)) > 1e-3]
            for v in others:
                for _ in range(2):
                    r.pop(int(np.argmin([abs(z - v) for z in r])))
            vals[(i, c)] = float(2 * r[0].real - mid[i])
    # refine: every value at once, over every single-field curve
    curves = []
    for i, b in enumerate(WIDTHS):
        for c in range(1 << b):
            cc = list(MID)
            cc[i] = c
            curves.append((cc, np.log(curve(cc))))
    vals, rr = refine(curves, vals)
    print('joint fit over %d curves: rms log residual %.1e' % (len(curves), rr))
    for i, b in enumerate(WIDTHS):
        print('  field %d: %s' % (i, ' '.join('%.6f' % vals[(i, c)] for c in range(1 << b))))
    # check on random combinations
    rng = np.random.default_rng(2)
    worst = 0
    for t in range(30):
        codes = [int(rng.integers(0, 1 << b)) for b in WIDTHS]
        y = np.log(curve(codes))
        m = -0.25 * np.log(model([vals[(i, c)] for i, c in enumerate(codes)], grid(FMT.frame_len)[:len(y)]))
        d = m - y
        worst = max(worst, math.sqrt(np.mean((d - d.mean()) ** 2)))
    print('30 random code combinations: worst rms log residual %.1e' % worst)
    json.dump({'bits': WIDTHS, 'book': [[vals[(i, c)] for c in range(1 << b)] for i, b in enumerate(WIDTHS)]},
              open(os.path.join(out, 'lsp.json'), 'w'))

def refine(curves, vals, iters=30):
    keys = sorted(vals)
    idx = {k: n for n, k in enumerate(keys)}
    v = np.array([vals[k] for k in keys])
    wc = grid(FMT.frame_len)[:len(curves[0][1])]

    def resid(codes, y, v):
        m = -0.25 * np.log(np.maximum(model([v[idx[(i, c)]] for i, c in enumerate(codes)], wc), 1e-300))
        d = m - y
        return d - d.mean()

    lam = 1e-3
    def total(v):
        return sum(float(np.sum(resid(c, y, v) ** 2)) for c, y in curves)
    err = total(v)
    for it in range(iters):
        H = np.zeros((len(v), len(v)))
        g = np.zeros(len(v))
        for codes, y in curves:
            r = resid(codes, y, v)
            ps = [idx[(i, c)] for i, c in enumerate(codes)]
            J = np.zeros((len(r), len(ps)))
            for n, p in enumerate(ps):
                dv = v.copy()
                dv[p] += 1e-7
                J[:, n] = (resid(codes, y, dv) - r) / 1e-7
            H[np.ix_(ps, ps)] += J.T @ J
            g[ps] += J.T @ r
        step = np.linalg.lstsq(H + lam * np.diag(np.diag(H) + 1e-12), -g, rcond=None)[0]
        e2 = total(v + step)
        if e2 < err:
            v, err, lam = v + step, e2, max(lam / 3, 1e-12)
        else:
            lam *= 4
        if lam > 1e10:
            break
    n = sum(len(y) for _, y in curves)
    return {k: float(v[idx[k]]) for k in keys}, math.sqrt(err / n)

# ---------------------------------------------------------------------------

def norm(out):
    bits_, bk = w.lsp_book()
    rng = np.random.default_rng(3)
    F = FMT.frame_len
    for t in range(20000):  # a curve that peaks above the limit
        codes = [int(rng.integers(0, 1 << b)) for b in WIDTHS]
        m = model([bk[i][c] for i, c in enumerate(codes)], grid(F)) ** -0.25
        if np.argmax(m) >= FMT.ncoef(0) and m.max() > 1.2 * m[:FMT.ncoef(0)].max():
            break
    E = curve(codes)
    nc = len(E)
    for label, top in (('the whole block', m.max()), ('the bins below the limit', m[:nc].max())):
        r = E / (m[:nc] / top)
        print('a curve peaking above the limit, relative to its largest over %s: measured/model %.6f..%.6f' % (
            label, r.min(), r.max()))
    codes = list(MID)
    codes[3] = 3
    E = curve(codes, 1)
    nc = len(E)
    for label, wc in (('its own grid i pi/256', grid(256)), ('the frame\'s grid i pi/512', grid(256, 512))):
        m = model([bk[i][c] for i, c in enumerate(codes)], wc) ** -0.25
        r = E / (m[:nc] / m.max())
        print('a 256 block on %s: measured/model %.6f..%.6f' % (label, r.min(), r.max()))

if __name__ == '__main__':
    args = sys.argv[1:]
    what = args[0] if args and not args[0].startswith('--') else 'all'
    out = w.results_dir(args)
    steps = {'bits': bits, 'model': model_check, 'split': split, 'book': book, 'norm': norm}
    for name in (steps if what == 'all' else [what]):
        print('--- %s' % name)
        steps[name](out)
