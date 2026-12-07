# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""A DV block's coefficients to pixels as SMPTE 314M describes it (5.2, 5.3), in doubles: scan place to (h, v) by
figure 27, the area by figure 28, the quantisation step by table 23 (doubled for class 3, undoing the initial
scaling), the weighting of 5.2.2 undone, then the inverse 8-8 or 2-4-8 transform, + 128."""
import math
import numpy as np

# figure 27: [v][h] -> place (1-based)
SCAN88 = [[1, 2, 6, 7, 15, 16, 28, 29], [3, 5, 8, 14, 17, 27, 30, 43], [4, 9, 13, 18, 26, 31, 42, 44],
          [10, 12, 19, 25, 32, 41, 45, 54], [11, 20, 24, 33, 40, 46, 53, 55], [21, 23, 34, 39, 47, 52, 56, 61],
          [22, 35, 38, 48, 51, 57, 60, 62], [36, 37, 49, 50, 58, 59, 63, 64]]
SCAN248 = [[1, 3, 7, 19, 21, 35, 37, 51], [5, 9, 17, 23, 33, 39, 49, 53], [11, 15, 25, 31, 41, 47, 55, 61],
           [13, 27, 29, 43, 45, 57, 59, 63], [2, 4, 8, 20, 22, 36, 38, 52], [6, 10, 18, 24, 34, 40, 50, 54],
           [12, 16, 26, 32, 42, 48, 56, 62], [14, 28, 30, 44, 46, 58, 60, 64]]
# figure 28: [v][h] -> area (DC place unused)
AREA88 = [[0, 0, 0, 1, 1, 1, 2, 2], [0, 0, 1, 1, 1, 2, 2, 2], [0, 1, 1, 1, 2, 2, 2, 3], [1, 1, 1, 2, 2, 2, 3, 3],
          [1, 1, 2, 2, 2, 3, 3, 3], [1, 2, 2, 2, 3, 3, 3, 3], [2, 2, 2, 3, 3, 3, 3, 3], [2, 2, 3, 3, 3, 3, 3, 3]]
AREA248 = [[0, 0, 1, 1, 1, 2, 2, 3], [0, 1, 1, 2, 2, 2, 3, 3], [1, 1, 2, 2, 2, 3, 3, 3], [1, 2, 2, 2, 3, 3, 3, 3],
           [0, 0, 1, 1, 2, 2, 2, 3], [0, 1, 1, 2, 2, 2, 3, 3], [1, 1, 2, 2, 2, 3, 3, 3], [1, 2, 2, 3, 3, 3, 3, 3]]
# table 23: row r (0-based) of steps for areas 0-3; a class c's QNO q sits on row ROW0[c] - q
STEPS = [(1, 1, 1, 1)] * 7 + [(1, 1, 1, 2), (1, 1, 2, 2), (1, 1, 2, 2), (1, 2, 2, 4), (1, 2, 2, 4), (2, 2, 4, 4),
                              (2, 2, 4, 4), (2, 4, 4, 8), (2, 4, 4, 8), (4, 4, 8, 8), (4, 4, 8, 8), (4, 8, 8, 16),
                              (4, 8, 8, 16), (8, 8, 16, 16), (8, 8, 16, 16)]
ROW0 = (15, 18, 21, 20)  # class 0: QNO 15 on row 0; class 1: 15 on row 3; class 2: 15 on row 6; class 3: 15 on row 5

PLACE88 = {SCAN88[v][h] - 1: (h, v) for v in range(8) for h in range(8)}
PLACE248 = {SCAN248[v][h] - 1: (h, v) for v in range(8) for h in range(8)}


def step(qno, cls, area):
    return STEPS[ROW0[cls] - qno][area]


def _cs(m):
    return math.cos(m * math.pi / 16)


W8 = [1.0, _cs(4) / (4 * _cs(7) * _cs(2)), _cs(4) / (2 * _cs(6)), 1 / (2 * _cs(5)), 7 / 8, _cs(4) / _cs(3),
      _cs(4) / _cs(2), _cs(4) / _cs(1)]


def weight(h, v, mode):
    if h == 0 and v == 0:
        return 0.25
    if mode == 0:
        return W8[h] * W8[v] / 2
    return W8[h] * W8[2 * (v % 4)] / 2


def dequant(levels, qno, cls, mode):
    """{scan place (0-63, 0 the DC): level} -> weighted coefficients [v][h] (the DC as given: its 9-bit value)."""
    F = np.zeros((8, 8))
    place = PLACE248 if mode else PLACE88
    area = AREA248 if mode else AREA88
    for p, L in levels.items():
        h, v = place[p]
        if p == 0:
            F[v, h] = L
        else:
            F[v, h] = L * step(qno, cls, area[v][h]) * (2 if cls == 3 else 1)
    return F


def C(k):
    return 1 / (2 * math.sqrt(2)) if k == 0 else 0.5


def idct(Fw, mode):
    """Weighted coefficients [v][h] -> pixel values (doubles, before + 128)."""
    Fc = np.array([[Fw[v, h] / weight(h, v, mode) for h in range(8)] for v in range(8)])
    P = np.zeros((8, 8))
    for y in range(8):
        for x in range(8):
            s = 0.0
            if mode == 0:
                for v in range(8):
                    for h in range(8):
                        s += C(v) * C(h) * Fc[v, h] * math.cos(v * (2 * y + 1) * math.pi / 16) * \
                            math.cos(h * (2 * x + 1) * math.pi / 16)
            else:
                z, odd = y // 2, y % 2
                for u in range(4):
                    for h in range(8):
                        kc = math.cos(u * (2 * z + 1) * math.pi / 8) * math.cos(h * (2 * x + 1) * math.pi / 16)
                        d = Fc[u + 4, h]
                        s += C(u) * C(h) * (Fc[u, h] + (-d if odd else d)) * kc
            P[y, x] = s
    return P


def _mat_h():
    m = np.zeros((8, 8))
    for x in range(8):
        for h in range(8):
            m[x, h] = 0.5 if h == 0 else math.cos(h * (2 * x + 1) * math.pi / 16) / (math.sqrt(2) * W8[h])
    return m


def _mat_v(mode):
    if mode == 0:
        return _mat_h()
    m = np.zeros((8, 8))
    for y in range(8):
        z, odd = divmod(y, 2)
        for u in range(4):
            c = 0.5 if u == 0 else math.cos(u * (2 * z + 1) * math.pi / 8) / (math.sqrt(2) * W8[2 * u])
            m[y, u] = c
            m[y, u + 4] = -c if odd else c
    return m


MAT_H, MAT_V = _mat_h(), (_mat_v(0), _mat_v(1))


def wrap10(F):
    """Weighted coefficients kept to 10 bits two's complement (the DC as it is), as Windows keeps them."""
    G = F.copy()
    dc = G[0, 0]
    G = ((G.astype(np.int64) + 512) & 1023) - 512
    G[0, 0] = dc
    return G


def pixels(levels, qno, cls, mode):
    """As src/dv.c makes them: the separable transform with the weighting undone (rows, then columns), the DC
    doubled, floor(s + 128.5) (a hair over for doubles a hair under), clipped; DC-only blocks 128 + DC / 2 halves up."""
    F = wrap10(dequant(levels, qno, cls, mode))
    if not F.flatten()[1:].any():
        return np.full((8, 8), min(255, max(0, 128 + ((int(F[0, 0]) + 1) >> 1))), int)
    Fp = F.astype(float)
    Fp[0, 0] *= 2
    t = np.array([[sum(MAT_H[x, h] * Fp[v, h] for h in range(8)) for x in range(8)] for v in range(8)])
    s = np.array([[sum(MAT_V[mode][y, v] * t[v, x] for v in range(8)) for x in range(8)] for y in range(8)])
    return np.clip(np.floor(s + 128.5 + 1e-9), 0, 255).astype(int)
