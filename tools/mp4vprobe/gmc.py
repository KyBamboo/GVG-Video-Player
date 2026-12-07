# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Global motion compensation as hypothesised (checked by gmc_check.py against Windows).

- The warping points' codes, per point du then dv: dmv_length (DMV_LENGTH), the value in that many bits (a DC
  difference's form: top bit 0 for negatives, v - 2^L + 1), a marker bit.
- One point: the picture translated by (du, dv) / s, s = 2 << accuracy, sampled bilinearly at 1/s:
  ((s - fx)(s - fy) A + fx (s - fy) B + (s - fx) fy C + fx fy D + s^2 / 2 - rounding) / s^2, edges repeated (the
  decoded macroblocks). Chroma by the same displacement at half the scale: (du, dv) / 2s of a chroma sample."""
import numpy as np

DMV_LENGTH = ['00', '010', '011', '100', '101', '110', '1110', '11110', '111110', '1111110', '11111110', '111111110',
              '1111111110', '11111111110', '111111111110']


def code(v):
    """One component: its dmv_length code, bits, marker."""
    size = abs(v).bit_length()
    out = DMV_LENGTH[size]
    if size:
        out += format(v if v > 0 else v + (1 << size) - 1, '0%db' % size)
    return out + '1'


def trajectory(points):
    """[(du, dv)] per warping point: their codes."""
    return ''.join(code(du) + code(dv) for du, dv in points)


def sample(plane, ys, xs):
    h, w = plane.shape
    return plane[np.clip(ys, 0, h - 1)][:, np.clip(xs, 0, w - 1)].astype(np.int64)


def translate(plane, ox, oy, s, rounding):
    """The plane moved by (ox, oy) / s, bilinear at 1/s."""
    h, w = plane.shape
    ix, fx = ox // s, ox % s
    iy, fy = oy // s, oy % s
    xs, ys = np.arange(w) + ix, np.arange(h) + iy
    A, B = sample(plane, ys, xs), sample(plane, ys, xs + 1)
    C, D = sample(plane, ys + 1, xs), sample(plane, ys + 1, xs + 1)
    v = (s - fx) * (s - fy) * A + fx * (s - fy) * B + (s - fx) * fy * C + fx * fy * D
    return (v + s * s // 2 - rounding) // (s * s)


CHROMA1 = {  # one point: the chroma displacement (1/s of a chroma sample) from the luma one (1/s of a luma sample)
    'exact': None, 'floor': lambda x: x >> 1, 'or': lambda x: (x >> 1) | (x & 1), 'trunc': lambda x: int(x / 2),
    'round': lambda x: (x + 1) >> 1}
UNITS = 'half'  # du, dv in half samples ('half') or in 1/s ('s')


def predict(ref, vol, points, rounding=0, chroma='or'):
    s = 2 << vol.warp_accuracy
    if len(points) == 1:
        du, dv = points[0]
        ox, oy = (du * s // 2, dv * s // 2) if UNITS == 'half' else (du, dv)  # in 1/s of a luma sample
        if CHROMA1[chroma] is None:
            cu = [translate(ref[i], ox, oy, 2 * s, rounding) for i in (1, 2)]
        else:
            cx, cy = CHROMA1[chroma](ox), CHROMA1[chroma](oy)
            cu = [translate(ref[i], cx, cy, s, rounding) for i in (1, 2)]
        return [translate(ref[0], ox, oy, s, rounding)] + cu
    sc = 2 << vol.warp_accuracy
    Fc, Gc = chroma_positions(vol, points, *ref[1].shape)
    return [warp_luma(ref[0], vol, points, rounding)] + [bilinear(ref[i], Fc, Gc, sc, rounding) for i in (1, 2)]


# Two and three points: hypotheses, chosen by these
POINTS = 'relative'   # points 1, 2 coded relative to point 0 ('relative') or as they are ('absolute')
DIV2 = 'away'         # '//': rounded division for the virtual points (no halves arise: W' is the power of 2 above W)
DIV3 = 'up'           # '///': the per-sample division (by a power of 2)


def rdiv(a, b, mode):
    """a / b rounded: 'away' (halves away from zero), 'up' (halves up), 'floor', 'trunc'."""
    if mode == 'away':
        q = (2 * abs(a) + abs(b)) // (2 * abs(b))
        return q if (a >= 0) == (b > 0) else -q
    if mode == 'up':
        return (2 * a + b) // (2 * b)
    if mode == 'floor':
        return a // b
    if mode == 'trunc':
        q = abs(a) // abs(b)
        return q if (a >= 0) == (b > 0) else -q
    raise ValueError(mode)


def pow2_at_least(n):
    p = 1
    while p < n:
        p *= 2
    return p


def sprite_points(vol, points):
    """The warping points' positions in the reference, 1/s of a luma sample: (i', j') per point."""
    s = 2 << vol.warp_accuracy
    W, H = vol.w, vol.h
    base = [(0, 0), (W, 0), (0, H)]
    out = []
    for k, (du, dv) in enumerate(points):
        if POINTS == 'relative' and k:
            du, dv = du + points[0][0], dv + points[0][1]
        i, j = base[k]
        out.append((s * i + du * s // 2, s * j + dv * s // 2))
    return out


def positions(vol, points):
    """(F, G): every luma sample's position in the reference, 1/s of a sample."""
    s = 2 << vol.warp_accuracy
    r = 16 // s
    W, H = vol.w, vol.h
    Wp, Hp = pow2_at_least(W), pow2_at_least(H)
    P = sprite_points(vol, points)
    (i0p, j0p) = P[0]
    jj, ii = np.mgrid[0:H, 0:W]
    i1pp = 16 * Wp + rdiv((W - Wp) * (r * i0p) + Wp * (r * P[1][0] - 16 * W), W, DIV2)
    j1pp = rdiv((W - Wp) * (r * j0p) + Wp * (r * P[1][1]), W, DIV2)
    if len(points) == 2:
        F = i0p + rdiv_arr((-r * i0p + i1pp) * ii + (r * j0p - j1pp) * jj, Wp * r)
        G = j0p + rdiv_arr((-r * j0p + j1pp) * ii + (-r * i0p + i1pp) * jj, Wp * r)
        return F, G
    i2pp = rdiv((H - Hp) * (r * i0p) + Hp * (r * P[2][0]), H, DIV2)
    j2pp = 16 * Hp + rdiv((H - Hp) * (r * j0p) + Hp * (r * P[2][1] - 16 * H), H, DIV2)
    F = i0p + rdiv_arr((-r * i0p + i1pp) * Hp * ii + (-r * i0p + i2pp) * Wp * jj, Wp * Hp * r)
    G = j0p + rdiv_arr((-r * j0p + j1pp) * Hp * ii + (-r * j0p + j2pp) * Wp * jj, Wp * Hp * r)
    return F, G


def rdiv_arr(a, b):
    if DIV3 == 'up':
        return (2 * a + b) // (2 * b)
    if DIV3 == 'floor':
        return a // b
    if DIV3 == 'away':
        q = (2 * np.abs(a) + b) // (2 * b)
        return np.where(a >= 0, q, -q)
    if DIV3 == 'trunc':
        q = np.abs(a) // b
        return np.where(a >= 0, q, -q)
    raise ValueError(DIV3)


def chroma_positions(vol, points, h, w):
    """(Fc, Gc): every chroma sample's position in the reference chroma, 1/s of a chroma sample (a hypothesis)."""
    s = 2 << vol.warp_accuracy
    r = 16 // s
    W, H = vol.w, vol.h
    Wp, Hp = pow2_at_least(W), pow2_at_least(H)
    P = sprite_points(vol, points)
    (i0p, j0p) = P[0]
    jc, ic = np.mgrid[0:h, 0:w]
    i1pp = 16 * Wp + rdiv((W - Wp) * (r * i0p) + Wp * (r * P[1][0] - 16 * W), W, DIV2)
    j1pp = rdiv((W - Wp) * (r * j0p) + Wp * (r * P[1][1]), W, DIV2)
    if len(points) == 2:
        Fc = rdiv_arr((-r * i0p + i1pp) * (4 * ic + 1) + (r * j0p - j1pp) * (4 * jc + 1) + 2 * Wp * r * i0p - 16 * Wp, 4 * Wp * r)
        Gc = rdiv_arr((-r * j0p + j1pp) * (4 * ic + 1) + (-r * i0p + i1pp) * (4 * jc + 1) + 2 * Wp * r * j0p - 16 * Wp, 4 * Wp * r)
        return Fc, Gc
    i2pp = rdiv((H - Hp) * (r * i0p) + Hp * (r * P[2][0]), H, DIV2)
    j2pp = 16 * Hp + rdiv((H - Hp) * (r * j0p) + Hp * (r * P[2][1] - 16 * H), H, DIV2)
    Fc = rdiv_arr((-r * i0p + i1pp) * Hp * (4 * ic + 1) + (-r * i0p + i2pp) * Wp * (4 * jc + 1) + 2 * Wp * Hp * r * i0p
                  - 16 * Wp * Hp, 4 * Wp * Hp * r)
    Gc = rdiv_arr((-r * j0p + j1pp) * Hp * (4 * ic + 1) + (-r * j0p + j2pp) * Wp * (4 * jc + 1) + 2 * Wp * Hp * r * j0p
                  - 16 * Wp * Hp, 4 * Wp * Hp * r)
    return Fc, Gc


def bilinear(plane, F, G, s, rounding):
    """Samples at (F, G) / s, bilinear, edges repeated."""
    h, w = plane.shape
    ix, fx = F // s, F % s
    iy, fy = G // s, G % s
    at = lambda y, x: plane[np.clip(y, 0, h - 1), np.clip(x, 0, w - 1)].astype(np.int64)
    v = (s - fx) * (s - fy) * at(iy, ix) + fx * (s - fy) * at(iy, ix + 1) + (s - fx) * fy * at(iy + 1, ix) + fx * fy * at(iy + 1, ix + 1)
    return (v + s * s // 2 - rounding) // (s * s)


MV_RULE = 'away'  # a GMC macroblock's vector: the average displacement of its luma samples, rounded so


def mb_vector(vol, points, mx, my, units, rule=None, fcode=1):
    """A GMC (or skipped) macroblock's vector for the neighbours, in 1/units of a sample (2 half, 4 quarter): the mean
    of F - s i over its 16x16 luma samples, rounded halves away from zero, clamped to the VOP's f_code range
    (gmc_check.py mb)."""
    rule = rule or MV_RULE
    if rule != 'zero' and not rule.startswith('half2_'):
        x, y = _mb_vector(vol, points, mx, my, units, rule)
        lo, hi = -32 << (fcode - 1), (32 << (fcode - 1)) - 1
        return (min(max(x, lo), hi), min(max(y, lo), hi))
    return _mb_vector(vol, points, mx, my, units, rule)


def _mb_vector(vol, points, mx, my, units, rule):
    if rule == 'zero':
        return (0, 0)
    if rule.startswith('half2_'):  # in half samples, then doubled
        hx, hy = _mb_vector(vol, points, mx, my, 2, rule[6:])
        return (2 * hx, 2 * hy)
    s = 2 << vol.warp_accuracy
    if len(points) == 1:
        F, G = None, None
        du, dv = points[0]
        sx, sy = 256 * (du * s // 2), 256 * (dv * s // 2)
    else:
        F, G = positions(vol, points)
        ii = np.arange(16 * mx, 16 * mx + 16)
        jj = np.arange(16 * my, 16 * my + 16)
        sx = int(F[16 * my:16 * my + 16, 16 * mx:16 * mx + 16].sum()) - s * 16 * int(ii.sum())
        sy = int(G[16 * my:16 * my + 16, 16 * mx:16 * mx + 16].sum()) - s * 16 * int(jj.sum())
    d = 256 * s
    out = []
    for a in (sx * units, sy * units):
        if rule == 'round':  # halves up
            out.append((2 * a + d) // (2 * d))
        elif rule == 'away':
            q = (2 * abs(a) + d) // (2 * d)
            out.append(q if a >= 0 else -q)
        elif rule == 'floor':
            out.append(a // d)
        elif rule == 'trunc':
            q = abs(a) // d
            out.append(q if a >= 0 else -q)
        else:
            raise ValueError(rule)
    return tuple(out)


def warp_luma(plane, vol, points, rounding):
    s = 2 << vol.warp_accuracy
    F, G = positions(vol, points)
    return bilinear(plane, F, G, s, rounding)
