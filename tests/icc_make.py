# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Colour-management test material for GVG: ICC profiles written from the specification, a reference transform in
Python, patches, pictures embedding the profiles (PNG, JPEG, WebP) with their expected look on an sRGB display, and a
cross-check against Windows' own colour management.

Written only from published specifications: ICC.1:2022 (version 4 profiles) and ICC.1:2001-04 (version 2 profiles,
and its annex B.4 for JPEG's APP2 "ICC_PROFILE" segments), IEC 61966-2-1 (sRGB, its published formulas), ITU-T H.273
(colour primaries, transfer characteristics), SMPTE ST 2084 and ITU-R BT.2100 (PQ, HLG), ITU-R BT.2408 (reference
white 203 cd/m2), the W3C PNG third edition (iCCP, sRGB, gAMA, cHRM, cICP) and RFC 9649 (WebP's ICCP chunk). No other
colour-management code was read. Python 3.11 standard library only, plus the project's own encoders
tests\\jpeg_enc.py and tests\\webp_enc.py. MIT, like the rest of the project.

Commands
  py -3.11 tests\\icc_make.py suite build\\icccheck [--no-windows]   write everything below (and the Windows check)
  py -3.11 tests\\icc_make.py verify build\\icccheck                 read it all back with a separate parser
  py -3.11 tests\\icc_make.py windows build\\icccheck                only redo the Windows cross-check

Output (OUTDIR)
  profiles\\NAME.icc      the profiles (plus win_srgb.icm and win_rswop.icm, copied from Windows)
  profiles.json          one entry per profile: file, version, class, colour space, PCS, kind, features, the
                         structure of its transform ("details": curves, grids, precision, elements, offsets), and
                         windows_max_diff (8-bit levels, largest difference of Windows' CMM from the reference)
  patches.json           per profile 50-200 input colours (multiples of 1/255, so exact in 8 and 16 bits) with the
                         PCS value and the sRGB result of the reference transform; for CLUT profiles the same again
                         with simplex interpolation; for matrix/TRC and grey profiles also "inverse": PCS values and
                         the device values the inverse model (ICC.1:2022 F.1-F.3) gives
  pictures\\NAME.png|jpg|webp, NAME.srgb (expected result: u32 width, u32 height (little-endian), then RGBA 8-bit,
                         straight alpha, rows from the top), NAME.simplex.srgb when simplex interpolation of the
                         CLUT gives a different result, and for JPEG NAME.tol (u32 width, height, then one byte per
                         pixel: the tolerance there, at least 3; near black and at the gamut edge a decoder's +-2
                         rounding difference can move the result much more than 3 levels)
  cases.json             per picture: file, format, profile (or the chunk it is about), features, tolerance (8-bit
                         levels per channel; alpha is exact), why, sidecar(s), tolerance_map for JPEG

Reference transform
  Device values in [0, 1] (8 bits: v/255, 16 bits: v/65535).
  Matrix/TRC: PCSXYZ = [rXYZ gXYZ bXYZ] . (rTRC(r), gTRC(g), bTRC(b)); grey: PCSXYZ = kTRC(k) * PCS white.
    The colorants are used as stored (s15Fixed16); wtpt and chad play no part (media-relative and perceptual intents:
    v2 and v4 colorants are already relative to the D50 PCS; chad only records how they were adapted).
  LUT profiles: A2B0 (perceptual). lut8/lut16: input tables -> CLUT -> output tables (the matrix is identity for
    device input, ICC.1:2022 10.10/10.11). lutAtoBType: A curves -> CLUT -> M curves -> matrix (3x3 + offsets, output
    clipped to [0, 1]) -> B curves (10.12), each element present only when its offset is non-zero.
  Curves: curv count 0 = identity, count 1 = power of the u8Fixed8 gamma, else table entries/65535 linearly
    interpolated; para types 0-4 as in ICC.1:2022 table 68, output clipped to [0, 1]. Inputs clipped to [0, 1].
  CLUT interpolation: the specification only says tables are interpolated, it does not fix the method. The primary
    reference is multilinear (2^n corners); "simplex" (Kuhn simplices: sort the fractions, n+1 vertices; tetrahedral
    for 3 inputs) is recorded beside it wherever it differs.
  PCS decoding: lut8 Lab: L = 100 v, a = 255 v - 128. lut16 Lab (v2 and v4 alike): the legacy encoding, L = 100 V/65280,
    a = V/256 - 128 (V = 65535 v, 0xFF00 = 100 or 127). lutAtoBType Lab: the v4 encoding, L = 100 v, a = 255 v - 128.
    XYZ (lut16, lutAtoBType): X = v * 65535/32768 (u1Fixed15). Lab to XYZ: CIE formulas with the PCS white
    X 0.9642, Y 1.0, Z 0.8249 (ICC.1:2022 table 14).
  To sRGB: D50 to D65 by linear Bradford (ICC.1:2022 annex E: M_BFD, cone ratios of D65 (x 0.3127, y 0.3290) and the
    PCS white), the inverse of the matrix of the sRGB primaries and D65 (IEC 61966-2-1 chromaticities; its rounded
    published matrix differs by less than 2e-4), clip to [0, 1], then the sRGB encoding (12.92 L below 0.0031308,
    else 1.055 L^(1/2.4) - 0.055). 8-bit results round half up.
  Inverse model (for a display profile; "inverse" in patches.json): linear = colorants^-1 . XYZ (grey: Y), clipped
    to [0, 1] (F.8-F.16), then each curve inverted as F.1 says: a flat stretch gives its highest x, unless it ends at
    x = 1, then its lowest; a y outside the curve's range uses the nearest y the curve reaches.

Pictures without an ICC profile (PNG chunks), in the PNG third edition's order: cICP over iCCP over sRGB over
  gAMA/cHRM. sRGB: unchanged. gAMA alone: sRGB primaries with a pure power curve, light = sample^(1/gamma).
  gAMA + cHRM: the same curve, then XYZ by the cHRM primaries and white, Bradford from that white to D65, sRGB.
  cICP (H.273, matrix 0, full range): primaries 1 (BT.709), 9 (BT.2020), 11 (P3, DCI white), 12 (P3, D65); transfer
  13 (sRGB), 16 (PQ), 18 (HLG). Linear light in the source primaries -> XYZ -> Bradford from the source white to D65
  -> sRGB primaries, then for PQ and HLG the tone curve below per channel, then clip to [0, 1] and the sRGB curve.
  PQ: ST 2084 EOTF in cd/m2, divided by 203 (BT.2408 reference white = 1.0). HLG: BT.2100 inverse OETF, then the OOTF
  for a nominal peak of 1000 cd/m2 (gamma 1.2, Ys from the BT.2020 luminance weights), divided by 203.
  Tone curve (OUR CHOICE, not from any standard): k = 0.75, L = 10000/203 (PQ) or 1000/203 (HLG); x <= k: y = x;
  x > k: t = (x - k)/(1 - k), T = (L - k)/(1 - k), y = k + (1 - k) t (1 + t/T^2)/(1 + t) (continuous with slope 1 at
  k, x = L gives 1). Values outside [0, 1] after it are clipped.
JPEG pictures: the reference decodes the encoder's own coefficients with a floating-point inverse DCT and T.871's
  YCbCr to RGB (4:4:4, quality 100) before the colour transform; decoders round differently, hence tolerance 3.
"""
import argparse
import base64
import hashlib
import itertools
import json
import math
import os
import random
import shutil
import struct
import subprocess
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import jpeg_enc  # noqa: E402  the project's JPEG test encoder
import webp_enc  # noqa: E402  the project's WebP test encoder (its VP8L lossless part)

WINCOLOR = r'C:\Windows\System32\spool\drivers\color'
WIN_PROFILES = (('win_srgb', 'sRGB Color Space Profile.icm'), ('win_rswop', 'RSWOP.icm'))
COPYRIGHT = 'No copyright, GVG test data (MIT)'


# ================================================================================================ colour science

def clamp01(v):
    return 0.0 if v < 0.0 else 1.0 if v > 1.0 else v


def mmul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def mvec(m, v):
    return [m[i][0] * v[0] + m[i][1] * v[1] + m[i][2] * v[2] for i in range(3)]


def minv(m):
    a, b, c = m[0]
    d, e, f = m[1]
    g, h, i = m[2]
    A, B, C = e * i - f * h, -(d * i - f * g), d * h - e * g
    det = a * A + b * B + c * C
    return [[A / det, -(b * i - c * h) / det, (b * f - c * e) / det],
            [B / det, (a * i - c * g) / det, -(a * f - c * d) / det],
            [C / det, -(a * h - b * g) / det, (a * e - b * d) / det]]


def xy_to_XYZ(x, y):
    return [x / y, 1.0, (1.0 - x - y) / y]


def rgb_to_xyz_matrix(prims, white):
    P = [[0.0] * 3 for _ in range(3)]
    for c, (x, y) in enumerate(prims):
        col = xy_to_XYZ(x, y)
        for r in range(3):
            P[r][c] = col[r]
    S = mvec(minv(P), xy_to_XYZ(*white))
    return [[P[r][c] * S[c] for c in range(3)] for r in range(3)]


D50 = [0.9642, 1.0, 0.8249]                        # ICC.1:2022 table 14, PCS white
WHITE_D65 = (0.3127, 0.3290)                       # IEC 61966-2-1, H.273
D65 = xy_to_XYZ(*WHITE_D65)
BFD = [[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]]   # ICC.1:2022 E.1


def bradford(src, dst):
    """Linear Bradford adaptation matrix from white src to white dst (XYZ, ICC.1:2022 E.2-E.4)."""
    rs, rd = mvec(BFD, src), mvec(BFD, dst)
    D = [[rd[0] / rs[0], 0, 0], [0, rd[1] / rs[1], 0], [0, 0, rd[2] / rs[2]]]
    return mmul(minv(BFD), mmul(D, BFD))


PRIM_SRGB = ((0.64, 0.33), (0.30, 0.60), (0.15, 0.06))      # = BT.709, H.273 primaries 1
PRIM_2020 = ((0.708, 0.292), (0.170, 0.797), (0.131, 0.046))  # H.273 primaries 9
PRIM_P3 = ((0.680, 0.320), (0.265, 0.690), (0.150, 0.060))    # H.273 primaries 11/12
PRIM_ADOBE = ((0.64, 0.33), (0.21, 0.71), (0.15, 0.06))
PRIM_CUSTOM = ((0.66, 0.32), (0.24, 0.68), (0.14, 0.07))
PRIM_PROPHOTO = ((0.7347, 0.2653), (0.1596, 0.8404), (0.0366, 0.0001))
WHITE_DCI = (0.314, 0.351)
WHITE_D50XY = (0.3457, 0.3585)

SRGB_TO_XYZ = rgb_to_xyz_matrix(PRIM_SRGB, WHITE_D65)
XYZ_TO_SRGB = minv(SRGB_TO_XYZ)
D50_TO_D65 = bradford(D50, D65)
D65_TO_D50 = bradford(D65, D50)
PCS_TO_SRGB = mmul(XYZ_TO_SRGB, D50_TO_D65)


def srgb_enc(v):
    v = clamp01(v)
    return 12.92 * v if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055


def srgb_dec(v):
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


def pcs_to_srgb(xyz):
    return [srgb_enc(c) for c in mvec(PCS_TO_SRGB, xyz)]


def to8(v):
    v = int(math.floor(v * 255.0 + 0.5))
    return 0 if v < 0 else 255 if v > 255 else v


def lab_to_xyz(L, a, b):
    fy = (L + 16.0) / 116.0
    fx, fz = fy + a / 500.0, fy - b / 200.0
    e = 6.0 / 29.0

    def finv(t):
        return t * t * t if t > e else 3 * e * e * (t - 4.0 / 29.0)
    return [D50[0] * finv(fx), D50[1] * finv(fy), D50[2] * finv(fz)]


def xyz_to_lab(X, Y, Z):
    e = 6.0 / 29.0

    def f(t):
        return t ** (1.0 / 3.0) if t > e ** 3 else t / (3 * e * e) + 4.0 / 29.0
    fx, fy, fz = f(X / D50[0]), f(Y / D50[1]), f(Z / D50[2])
    return [116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)]


def lstar_of_y(y):
    return 116.0 * y ** (1 / 3) - 16.0 if y > (6 / 29) ** 3 else y * (29 / 3) ** 3


def y_of_lstar(L):
    return ((L + 16) / 116) ** 3 if L > 8 else L / (29 / 3) ** 3


# PQ (SMPTE ST 2084) and HLG (ITU-R BT.2100)
PQ_M1, PQ_M2 = 2610 / 16384, 2523 / 4096 * 128
PQ_C1, PQ_C2, PQ_C3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
HLG_A = 0.17883277
HLG_B = 1 - 4 * HLG_A
HLG_C = 0.5 - HLG_A * math.log(4 * HLG_A)
REF_WHITE = 203.0                                   # BT.2408
TONE_K = 0.75


def pq_eotf(e):
    """Signal in [0, 1] -> cd/m2."""
    p = clamp01(e) ** (1 / PQ_M2)
    return 10000.0 * (max(p - PQ_C1, 0.0) / (PQ_C2 - PQ_C3 * p)) ** (1 / PQ_M1)


def hlg_inv_oetf(e):
    e = clamp01(e)
    return e * e / 3.0 if e <= 0.5 else (math.exp((e - HLG_C) / HLG_A) + HLG_B) / 12.0


def hlg_display(rgb_signal, peak=1000.0):
    """BT.2100 HLG: inverse OETF then OOTF (alpha = peak, black 0, gamma 1.2 at 1000 cd/m2) -> cd/m2 per channel."""
    E = [hlg_inv_oetf(v) for v in rgb_signal]
    gamma = 1.2 + 0.42 * math.log10(peak / 1000.0)
    ys = 0.2627 * E[0] + 0.6780 * E[1] + 0.0593 * E[2]
    if ys <= 0:
        return [0.0, 0.0, 0.0]
    s = peak * ys ** (gamma - 1)
    return [s * v for v in E]


def tone(x, L):
    """Our choice of HDR to SDR curve (see the docstring): identity up to k, then a Reinhard-like shoulder, L -> 1."""
    k = TONE_K
    if x <= k:
        return x
    t, T = (x - k) / (1 - k), (L - k) / (1 - k)
    return k + (1 - k) * t * (1 + t / (T * T)) / (1 + t)


# ================================================================================================ fixed point

def s15(v):
    return int(math.floor(v * 65536.0 + 0.5))


def u16n(v):
    return int(math.floor(clamp01(v) * 65535.0 + 0.5))


def u8n(v):
    return int(math.floor(clamp01(v) * 255.0 + 0.5))


def pad4(n):
    return b'\0' * (-n & 3)


# ================================================================================================ curves

PARA_COUNT = {0: 1, 1: 3, 2: 4, 3: 5, 4: 7}


def c_identity():
    return {'t': 'curv', 'table': []}


def c_gamma(g):
    return {'t': 'curv', 'gamma': int(math.floor(g * 256 + 0.5))}


def c_table(fn, n):
    return {'t': 'curv', 'table': [u16n(fn(i / (n - 1))) for i in range(n)]}


def c_raw(values):
    return {'t': 'curv', 'table': list(values)}


def c_para(f, params):
    assert len(params) == PARA_COUNT[f]
    return {'t': 'para', 'f': f, 'p': [s15(v) for v in params]}


PARA_SRGB = (2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045)          # IEC 61966-2-1 decoding as type 3
PARA_709 = (1 / 0.45, 1 / 1.099, 0.099 / 1.099, 1 / 4.5, 0.081)          # inverse of the BT.709 OETF as type 3
PARA_LSTAR = (1 / 3, 1.16 ** 3, 0.0, (29 / 3) ** 3 / 100, (6 / 29) ** 3, -0.16, 0.0)   # Y -> L*/100 as type 4


def eval_curve(c, x):
    x = clamp01(x)
    if c['t'] == 'curv':
        if 'gamma' in c:
            g = c['gamma'] / 256.0
            return x ** g if x > 0 else (0.0 if g > 0 else 1.0)
        t = c['table']
        n = len(t)
        if n == 0:
            return x
        p = x * (n - 1)
        i = int(p)
        if i >= n - 1:
            return t[-1] / 65535.0
        f = p - i
        return (t[i] + (t[i + 1] - t[i]) * f) / 65535.0
    p = [v / 65536.0 for v in c['p']]
    f = c['f']
    g = p[0]

    def pw(base):
        return max(base, 0.0) ** g
    if f == 0:
        y = pw(x)
    elif f == 1:
        y = pw(p[1] * x + p[2]) if x >= -p[2] / p[1] else 0.0
    elif f == 2:
        y = pw(p[1] * x + p[2]) + p[3] if x >= -p[2] / p[1] else p[3]
    elif f == 3:
        y = pw(p[1] * x + p[2]) if x >= p[4] else p[3] * x
    else:
        y = pw(p[1] * x + p[2]) + p[5] if x >= p[4] else p[3] * x + p[6]
    return clamp01(y)


def invert_curve(c, y):
    """ICC.1:2022 F.1: inverse of a monotonic curve, by bisection (64 steps)."""
    f0, f1 = eval_curve(c, 0.0), eval_curve(c, 1.0)
    inc = f1 >= f0
    lo_y, hi_y = min(f0, f1), max(f0, f1)
    y = min(max(y, lo_y), hi_y)                       # b) nearest y the curve reaches
    if inc:
        if y >= f1:                                   # flat stretch ending at x = 1: its lowest x
            lo, hi = 0.0, 1.0                          # inf{x: f(x) >= f1}
            for _ in range(64):
                mid = (lo + hi) / 2
                if eval_curve(c, mid) >= f1:
                    hi = mid
                else:
                    lo = mid
            return hi
        lo, hi = 0.0, 1.0                              # sup{x: f(x) <= y}: highest x of a flat stretch
        for _ in range(64):
            mid = (lo + hi) / 2
            if eval_curve(c, mid) <= y:
                lo = mid
            else:
                hi = mid
        return lo
    if y <= f1:
        lo, hi = 0.0, 1.0                              # inf{x: f(x) <= f1}
        for _ in range(64):
            mid = (lo + hi) / 2
            if eval_curve(c, mid) <= f1:
                hi = mid
            else:
                lo = mid
        return hi
    lo, hi = 0.0, 1.0                                  # sup{x: f(x) >= y}
    for _ in range(64):
        mid = (lo + hi) / 2
        if eval_curve(c, mid) >= y:
            lo = mid
        else:
            hi = mid
    return lo


def curve_bytes(c):
    if c['t'] == 'curv':
        if 'gamma' in c:
            return b'curv' + bytes(4) + struct.pack('>IH', 1, c['gamma'])
        t = c['table']
        return b'curv' + bytes(4) + struct.pack('>I', len(t)) + struct.pack('>%dH' % len(t), *t)
    return b'para' + bytes(4) + struct.pack('>HH', c['f'], 0) + struct.pack('>%di' % len(c['p']), *c['p'])


def curve_desc(c):
    if c['t'] == 'curv':
        if 'gamma' in c:
            return {'type': 'curv', 'gamma': c['gamma'] / 256.0}
        return {'type': 'curv', 'entries': len(c['table'])}
    return {'type': 'para', 'function': c['f'], 'params': [v / 65536.0 for v in c['p']]}


# ================================================================================================ tags and profiles

def tag_xyz(v):
    return b'XYZ ' + bytes(4) + struct.pack('>3i', *v)


def tag_sf32(raw):
    return b'sf32' + bytes(4) + struct.pack('>%di' % len(raw), *raw)


def tag_desc_v2(text):
    a = text.encode('ascii') + b'\0'
    return b'desc' + bytes(4) + struct.pack('>I', len(a)) + a + struct.pack('>II', 0, 0) + struct.pack('>HB', 0, 0) + \
        bytes(67)


def tag_text_v2(text):
    return b'text' + bytes(4) + text.encode('ascii') + b'\0'


def tag_mluc(text):
    s = text.encode('utf-16-be')
    return b'mluc' + bytes(4) + struct.pack('>II', 1, 12) + b'enUS' + struct.pack('>II', len(s), 28) + s


def lut_bytes(L):
    t = L['t']
    i, o = L['i'], L['o']
    if t in ('mft1', 'mft2'):
        g = L['g']
        head = (b'mft1' if t == 'mft1' else b'mft2') + bytes(4) + bytes((i, o, g, 0)) + struct.pack('>9i', *L['mat'])
        if t == 'mft1':
            return head + bytes(v for tb in L['in'] for v in tb) + bytes(L['clut']) + \
                bytes(v for tb in L['out'] for v in tb)
        n, m = len(L['in'][0]), len(L['out'][0])
        flat_in = [v for tb in L['in'] for v in tb]
        flat_out = [v for tb in L['out'] for v in tb]
        return head + struct.pack('>HH', n, m) + struct.pack('>%dH' % len(flat_in), *flat_in) + \
            struct.pack('>%dH' % len(L['clut']), *L['clut']) + struct.pack('>%dH' % len(flat_out), *flat_out)
    # lutAtoBType
    parts = {}

    def curves_blob(cs):
        b = bytearray()
        for c in cs:
            cb = curve_bytes(c)
            b += cb + pad4(len(cb))
        return bytes(b)
    if L.get('B'):
        parts['B'] = curves_blob(L['B'])
    if L.get('mat'):
        parts['mat'] = struct.pack('>12i', *L['mat'])
    if L.get('M') and 'M' not in L.get('share', {}):
        parts['M'] = curves_blob(L['M'])
    if L.get('clut'):
        c = L['clut']
        body = bytes(c['grid']) + bytes(16 - i) + bytes((c['prec'], 0, 0, 0))
        body += bytes(c['data']) if c['prec'] == 1 else struct.pack('>%dH' % len(c['data']), *c['data'])
        parts['clut'] = body + pad4(len(body))
    if L.get('A') and 'A' not in L.get('share', {}):
        parts['A'] = curves_blob(L['A'])
    out = bytearray(32)
    offs = {}
    for name in L.get('order', ('B', 'mat', 'M', 'clut', 'A')):
        if name in parts:
            offs[name] = len(out)
            out += parts[name]
    for name, other in L.get('share', {}).items():       # curve sets stored once, pointed at twice
        offs[name] = offs[other]
    out[0:32] = b'mAB ' + bytes(4) + bytes((i, o, 0, 0)) + struct.pack(
        '>5I', offs.get('B', 0), offs.get('mat', 0), offs.get('M', 0), offs.get('clut', 0), offs.get('A', 0))
    return bytes(out)


def build_profile(p):
    """Profile bytes from a spec dict (see the make_* functions)."""
    v4 = p['version'][0] == 4
    tags = [('desc', tag_mluc(p['desc']) if v4 else tag_desc_v2(p['desc'])),
            ('cprt', tag_mluc(COPYRIGHT) if v4 else tag_text_v2(COPYRIGHT)),
            ('wtpt', tag_xyz(p.get('wtpt', [s15(v) for v in D50])))]
    if p.get('chad'):
        tags.append(('chad', tag_sf32(p['chad'])))
    if p['kind'] == 'matrix':
        for sig, col in zip(('rXYZ', 'gXYZ', 'bXYZ'), p['colorants']):
            tags.append((sig, tag_xyz(col)))
        if p.get('share_trc'):
            tags += [('rTRC', curve_bytes(p['trc'][0])), ('gTRC', ('same', 'rTRC')), ('bTRC', ('same', 'rTRC'))]
        else:
            tags += [(s, curve_bytes(c)) for s, c in zip(('rTRC', 'gTRC', 'bTRC'), p['trc'])]
    elif p['kind'] == 'gray':
        tags.append(('kTRC', curve_bytes(p['trc'][0])))
    else:
        tags.append(('A2B0', lut_bytes(p['a2b0'])))
    n = len(tags)
    base = 128 + 4 + 12 * n
    data = bytearray()
    table = []
    placed = {}
    for sig, body in tags:
        if isinstance(body, tuple):
            off, ln = placed[body[1]]
        else:
            data += pad4(base + len(data))
            off, ln = base + len(data), len(body)
            data += body
            placed[sig] = (off, ln)
        table.append(struct.pack('>4sII', sig.encode('ascii'), off, ln))
    data += pad4(base + len(data))
    size = base + len(data)
    ver = 0x04400000 if v4 else 0x02400000
    hdr = struct.pack('>I', size) + bytes(4) + struct.pack('>I', ver) + p['cls'].encode() + p['space'].encode() + \
        p['pcs'].encode() + struct.pack('>6H', 2026, 11, 28, 12, 0, 0) + b'acsp' + b'MSFT' + bytes(4) + bytes(4) + \
        bytes(4) + bytes(8) + struct.pack('>I', 0) + struct.pack('>3i', *[s15(v) for v in D50]) + b'GVGt' + \
        bytes(16) + bytes(28)
    assert len(hdr) == 128
    prof = bytearray(hdr + struct.pack('>I', n) + b''.join(table) + data)
    if v4:
        prof[84:100] = hashlib.md5(bytes(prof)).digest()   # flags, intent and ID are zero here (ICC.1:2022 7.2.18)
    return bytes(prof)


# ------------------------------------------------------------------------------------------------ reading (models)

def parse_curve(d, pos):
    """(curve dict, byte length) of a curv or para element at pos."""
    sig = d[pos:pos + 4]
    if sig == b'curv':
        n, = struct.unpack_from('>I', d, pos + 8)
        if n == 1:
            return {'t': 'curv', 'gamma': struct.unpack_from('>H', d, pos + 12)[0]}, 14
        return {'t': 'curv', 'table': list(struct.unpack_from('>%dH' % n, d, pos + 12))}, 12 + 2 * n
    if sig == b'para':
        f, = struct.unpack_from('>H', d, pos + 8)
        k = PARA_COUNT[f]
        return {'t': 'para', 'f': f, 'p': list(struct.unpack_from('>%di' % k, d, pos + 12))}, 12 + 4 * k
    raise ValueError('not a curve: %r' % sig)


def parse_curves(d, pos, count):
    out = []
    for _ in range(count):
        c, ln = parse_curve(d, pos)
        out.append(c)
        pos += ln + (-ln & 3)
    return out


def parse_lut(d, off):
    t = d[off:off + 4]
    i, o = d[off + 8], d[off + 9]
    if t in (b'mft1', b'mft2'):
        g = d[off + 10]
        mat = list(struct.unpack_from('>9i', d, off + 12))
        if t == b'mft1':
            p = off + 48
            tin = [list(d[p + 256 * k:p + 256 * (k + 1)]) for k in range(i)]
            p += 256 * i
            clut = list(d[p:p + g ** i * o])
            p += g ** i * o
            tout = [list(d[p + 256 * k:p + 256 * (k + 1)]) for k in range(o)]
            return {'t': 'mft1', 'i': i, 'o': o, 'g': g, 'mat': mat, 'in': tin, 'clut': clut, 'out': tout}
        n, m = struct.unpack_from('>HH', d, off + 48)
        p = off + 52
        tin = [list(struct.unpack_from('>%dH' % n, d, p + 2 * n * k)) for k in range(i)]
        p += 2 * n * i
        clut = list(struct.unpack_from('>%dH' % (g ** i * o), d, p))
        p += 2 * g ** i * o
        tout = [list(struct.unpack_from('>%dH' % m, d, p + 2 * m * k)) for k in range(o)]
        return {'t': 'mft2', 'i': i, 'o': o, 'g': g, 'mat': mat, 'in': tin, 'clut': clut, 'out': tout}
    if t != b'mAB ':
        raise ValueError('A2B0 of type %r' % t)
    ob, om, omc, oc, oa = struct.unpack_from('>5I', d, off + 12)
    L = {'t': 'mAB', 'i': i, 'o': o, 'offsets': {'B': ob, 'mat': om, 'M': omc, 'clut': oc, 'A': oa}}
    L['B'] = parse_curves(d, off + ob, o) if ob else None
    L['mat'] = list(struct.unpack_from('>12i', d, off + om)) if om else None
    L['M'] = parse_curves(d, off + omc, o) if omc else None
    L['A'] = parse_curves(d, off + oa, i) if oa else None
    if oc:
        p = off + oc
        grid = list(d[p:p + i])
        prec = d[p + 16]
        cnt = o
        for gg in grid:
            cnt *= gg
        vals = list(d[p + 20:p + 20 + cnt]) if prec == 1 else list(struct.unpack_from('>%dH' % cnt, d, p + 20))
        L['clut'] = {'grid': grid, 'prec': prec, 'data': vals}
    else:
        L['clut'] = None
    return L


def parse_model(d, name=''):
    tags = {}
    n, = struct.unpack_from('>I', d, 128)
    for k in range(n):
        sig, off, ln = struct.unpack_from('>4sII', d, 132 + 12 * k)
        tags[sig.decode('latin-1')] = (off, ln)
    m = {'name': name, 'version': [d[8], d[9] >> 4], 'cls': d[12:16].decode('latin-1'),
         'space': d[16:20].decode('latin-1'), 'pcs': d[20:24].decode('latin-1'),
         'tags': {s: d[o:o + 4].decode('latin-1') for s, (o, ln) in tags.items()}}
    if 'A2B0' in tags:
        m['kind'] = 'lut'
        m['a2b0'] = parse_lut(d, tags['A2B0'][0])
    elif all(s in tags for s in ('rXYZ', 'gXYZ', 'bXYZ', 'rTRC', 'gTRC', 'bTRC')):
        m['kind'] = 'matrix'
        m['colorants'] = [list(struct.unpack_from('>3i', d, tags[s][0] + 8)) for s in ('rXYZ', 'gXYZ', 'bXYZ')]
        m['trc'] = [parse_curve(d, tags[s][0])[0] for s in ('rTRC', 'gTRC', 'bTRC')]
        m['shared_trc'] = tags['rTRC'][0] == tags['gTRC'][0] == tags['bTRC'][0]
    elif 'kTRC' in tags:
        m['kind'] = 'gray'
        m['trc'] = [parse_curve(d, tags['kTRC'][0])[0]]
    else:
        raise ValueError('%s: no A2B0, colorant or grey tags' % name)
    m['nch'] = {'RGB ': 3, 'GRAY': 1, 'CMYK': 4}[m['space']]
    return m


# ------------------------------------------------------------------------------------------------ evaluation

def interp1(table, x, top):
    n = len(table)
    p = clamp01(x) * (n - 1)
    i = int(p)
    if i >= n - 1:
        return table[-1] / top
    return (table[i] + (table[i + 1] - table[i]) * (p - i)) / top


def clut_eval(grid, data, o, x, method):
    n = len(grid)
    base, frac, st = [], [], [0] * n
    s = o
    for dd in range(n - 1, -1, -1):
        st[dd] = s
        s *= grid[dd]
    for dd in range(n):
        g = grid[dd]
        p = clamp01(x[dd]) * (g - 1)
        i0 = int(p)
        if i0 >= g - 1:
            i0, f = max(g - 2, 0), (1.0 if g > 1 else 0.0)
        else:
            f = p - i0
        base.append(i0)
        frac.append(f)
    off0 = sum(b * s_ for b, s_ in zip(base, st))
    out = [0.0] * o
    if method == 'nlin':
        for corner in range(1 << n):
            w = 1.0
            off = off0
            for dd in range(n):
                if (corner >> dd) & 1:
                    w *= frac[dd]
                    off += st[dd]
                else:
                    w *= 1.0 - frac[dd]
            if w:
                for k in range(o):
                    out[k] += w * data[off + k]
        return out
    order = sorted(range(n), key=lambda dd: -frac[dd])
    w = 1.0 - frac[order[0]]
    off = off0
    for k in range(o):
        out[k] = w * data[off + k]
    for j, dd in enumerate(order):
        off += st[dd]
        w = frac[dd] - (frac[order[j + 1]] if j + 1 < n else 0.0)
        if w:
            for k in range(o):
                out[k] += w * data[off + k]
    return out


def eval_lut(L, dev, method):
    """Normalised PCS-side values in [0, 1] of the A2B0 transform."""
    t = L['t']
    o = L['o']
    if t in ('mft1', 'mft2'):
        top = 255.0 if t == 'mft1' else 65535.0
        x = [interp1(L['in'][c], dev[c], top) for c in range(L['i'])]
        y = [v / top for v in clut_eval([L['g']] * L['i'], L['clut'], o, x, method)]
        return [interp1(L['out'][k], y[k], top) for k in range(o)]
    x = [clamp01(v) for v in dev]
    if L['A']:
        x = [eval_curve(c, v) for c, v in zip(L['A'], x)]
    if L['clut']:
        c = L['clut']
        top = 255.0 if c['prec'] == 1 else 65535.0
        x = [v / top for v in clut_eval(c['grid'], c['data'], o, x, method)]
    if L['M']:
        x = [eval_curve(c, v) for c, v in zip(L['M'], x)]
    if L['mat']:
        e = [v / 65536.0 for v in L['mat']]
        x = [clamp01(e[3 * r] * x[0] + e[3 * r + 1] * x[1] + e[3 * r + 2] * x[2] + e[9 + r]) for r in range(3)]
    return [eval_curve(c, v) for c, v in zip(L['B'], x)]


def decode_pcs(m, v):
    """(XYZ, Lab or None) from normalised PCS values of the profile's A2B0."""
    t = m['a2b0']['t']
    if m['pcs'] == 'Lab ':
        if t == 'mft2':
            lab = [v[0] * 65535.0 / 65280.0 * 100.0, v[1] * 65535.0 / 256.0 - 128.0, v[2] * 65535.0 / 256.0 - 128.0]
        else:
            lab = [v[0] * 100.0, v[1] * 255.0 - 128.0, v[2] * 255.0 - 128.0]
        return lab_to_xyz(*lab), lab
    return [c * 65535.0 / 32768.0 for c in v], None


def eval_pcs(m, dev, method='nlin'):
    if m['kind'] == 'matrix':
        lin = [eval_curve(c, x) for c, x in zip(m['trc'], dev)]
        M = [[m['colorants'][c][r] / 65536.0 for c in range(3)] for r in range(3)]
        return mvec(M, lin), None
    if m['kind'] == 'gray':
        y = eval_curve(m['trc'][0], dev[0])
        return [D50[0] * y, y, D50[2] * y], None
    return decode_pcs(m, eval_lut(m['a2b0'], dev, method))


def has_clut(m):
    """True when the CLUT interpolation method can matter (a CLUT with two or more inputs)."""
    return m['kind'] == 'lut' and m['a2b0']['i'] >= 2 and (m['a2b0']['t'] != 'mAB' or m['a2b0']['clut'] is not None)


def eval_inverse(m, xyz):
    """Device values a display with this (matrix/TRC or grey) profile needs for PCS value xyz (ICC.1:2022 F)."""
    if m['kind'] == 'gray':
        return [invert_curve(m['trc'][0], clamp01(xyz[1]))]
    M = [[m['colorants'][c][r] / 65536.0 for c in range(3)] for r in range(3)]
    lin = mvec(minv(M), xyz)
    return [invert_curve(c, clamp01(v)) for c, v in zip(m['trc'], lin)]


def describe(m):
    """The structure of a profile's transform, as profiles.json records it (verify derives it again)."""
    d = {'kind': m['kind']}
    if m['kind'] == 'matrix':
        d['colorants'] = [[v / 65536.0 for v in col] for col in m['colorants']]
        d['trc'] = [curve_desc(c) for c in m['trc']]
        d['shared_trc'] = m['shared_trc']
    elif m['kind'] == 'gray':
        d['trc'] = [curve_desc(m['trc'][0])]
    else:
        L = m['a2b0']
        d['type'] = L['t']
        d['inputs'], d['outputs'] = L['i'], L['o']
        if L['t'] in ('mft1', 'mft2'):
            d['grid'] = [L['g']] * L['i']
            d['in_entries'], d['out_entries'] = len(L['in'][0]), len(L['out'][0])
            d['matrix'] = [v / 65536.0 for v in L['mat']]
        else:
            d['elements'] = [e for e in ('A', 'clut', 'M', 'mat', 'B') if L[e]]
            for e in ('A', 'M', 'B'):
                if L[e]:
                    d[e] = [curve_desc(c) for c in L[e]]
            if L['clut']:
                d['grid'] = L['clut']['grid']
                d['precision'] = L['clut']['prec']
            if L['mat']:
                d['matrix'] = [v / 65536.0 for v in L['mat']]
            offs = {k: v for k, v in L['offsets'].items() if v}
            d['storage_order'] = sorted(set(offs.values()))
            d['storage_order'] = [[k for k in ('B', 'mat', 'M', 'clut', 'A') if offs.get(k) == v] for v in
                                  d['storage_order']]
    return d


# ================================================================================================ the profiles

def colorants(prims, white):
    """D50-adapted colorant columns (raw s15Fixed16) of an RGB space."""
    M = mmul(bradford(xy_to_XYZ(*white), D50), rgb_to_xyz_matrix(prims, white))
    return [[s15(M[r][c]) for r in range(3)] for c in range(3)]


def colorant_matrix(prims, white):
    M = mmul(bradford(xy_to_XYZ(*white), D50), rgb_to_xyz_matrix(prims, white))
    return M


def matrix_profile(name, version, prims, trc, desc, white=WHITE_D65, **kw):
    p = {'name': name, 'version': version, 'cls': 'mntr', 'space': 'RGB ', 'pcs': 'XYZ ', 'kind': 'matrix',
         'colorants': colorants(prims, white), 'trc': trc, 'desc': desc}
    p.update(kw)
    return p


def gray_profile(name, version, trc, desc):
    return {'name': name, 'version': version, 'cls': 'mntr', 'space': 'GRAY', 'pcs': 'XYZ ', 'kind': 'gray',
            'trc': [trc], 'desc': desc}


def lut_profile(name, version, space, pcs, lut, desc):
    return {'name': name, 'version': version, 'cls': 'scnr', 'space': space, 'pcs': pcs, 'kind': 'lut',
            'a2b0': lut, 'desc': desc}


# target colour models for the CLUTs (device -> D50 XYZ)

def rgb_target(prims, white, decode):
    M = colorant_matrix(prims, white)
    return lambda rgb: mvec(M, [decode(clamp01(v)) for v in rgb])


def cmyk_target(cmyk):
    c, m, y, k = [clamp01(v) for v in cmyk]
    r = (1 - 0.95 * c) * (1 - 0.12 * m) * (1 - 0.03 * y)
    g = (1 - 0.30 * c) * (1 - 0.92 * m) * (1 - 0.08 * y)
    b = (1 - 0.08 * c) * (1 - 0.35 * m) * (1 - 0.94 * y)
    kk = 1 - 0.93 * k
    return mvec(mmul(D65_TO_D50, SRGB_TO_XYZ), [r * kk, g * kk, b * kk])


def enc_lab_v4(lab):
    return [clamp01(lab[0] / 100.0), clamp01((lab[1] + 128.0) / 255.0), clamp01((lab[2] + 128.0) / 255.0)]


LEG_MAX = 65280.0 / 65535.0


def enc_lab_legacy(lab):
    return [min(clamp01(lab[0] / 100.0 * LEG_MAX), LEG_MAX), min(clamp01((lab[1] + 128.0) * 256.0 / 65535.0), LEG_MAX),
            min(clamp01((lab[2] + 128.0) * 256.0 / 65535.0), LEG_MAX)]


def enc_xyz16(xyz):
    return [clamp01(v * 32768.0 / 65535.0) for v in xyz]


def sample_grid(grid, fn, top):
    data = []
    for idx in itertools.product(*[range(g) for g in grid]):        # first input varies least rapidly
        u = [k / (g - 1) for k, g in zip(idx, grid)]
        data.extend(int(math.floor(clamp01(v) * top + 0.5)) for v in fn(u))
    return data


def table(fn, n, top):
    return [int(math.floor(clamp01(fn(i / (n - 1))) * top + 0.5)) for i in range(n)]


def ident9():
    return [65536, 0, 0, 0, 65536, 0, 0, 0, 65536]


def make_mft(t, nin, g, fwd_in, inv_in, target, enc, fwd_out, inv_out, n_in=256, n_out=256):
    """lut8/lut16 from ideal per-channel input curves (fwd_in, their inverses), a target device -> PCS function, the
    PCS encoding and per-channel output curves."""
    top = 255 if t == 'mft1' else 65535
    if t == 'mft1':
        n_in = n_out = 256
    tin = [table(fwd_in[c], n_in, top) for c in range(nin)]
    tout = [table(fwd_out[k], n_out, top) for k in range(3)]

    def clut_fn(u):
        dev = [inv_in[c](u[c]) for c in range(nin)]
        v = enc(target(dev))
        return [inv_out[k](v[k]) for k in range(3)]
    return {'t': t, 'i': nin, 'o': 3, 'g': g, 'mat': ident9(), 'in': tin, 'clut': sample_grid([g] * nin, clut_fn, top),
            'out': tout}


def ident(x):
    return x


def pw(e):
    return lambda x: clamp01(x) ** e


def mat12(M, offsets, scale=1.0):
    return [s15(M[r][c] * scale) for r in range(3) for c in range(3)] + [s15(v) for v in offsets]


def make_profiles():
    """The profile specs: (spec, features, purpose)."""
    out = []

    def add(p, feats, why):
        out.append((p, feats, why))

    flat_tab = c_raw([0, 0, 0] + [int(65535 * ((k - 2) / 11) ** 2.0) for k in range(3, 13)] + [65535, 65535, 65535])
    # --- matrix/TRC
    add(matrix_profile('mtx_v2_gamma22_shared', (2, 4), PRIM_SRGB, [c_gamma(2.2)] * 3,
                       'GVG test: v2 matrix, curv gamma 2.2, one TRC shared by three tags, wtpt D65',
                       share_trc=True, wtpt=[s15(v) for v in D65]),
        ['v2', 'matrix', 'curv_gamma', 'shared_tag_data', 'wtpt_not_d50'],
        'gamma stored as u8Fixed8 (563/256); rTRC/gTRC/bTRC point at the same data; a D65 wtpt must not change it')
    add(matrix_profile('mtx_v2_linear', (2, 4), PRIM_ADOBE, [c_identity()] * 3,
                       'GVG test: v2 matrix, curv count 0 (identity)'),
        ['v2', 'matrix', 'curv_identity'], 'count 0 curves are the identity')
    add(matrix_profile('mtx_v2_table2', (2, 4), PRIM_P3, [c_raw([4096, 61440])] * 3,
                       'GVG test: v2 matrix, 2-entry curv tables with offsets'),
        ['v2', 'matrix', 'curv_table_2', 'curve_range_not_full'],
        'two-entry tables are straight lines (0.0625..0.9375); inversion needs F.1 b)')
    add(matrix_profile('mtx_v2_table3_17_256', (2, 4), PRIM_CUSTOM,
                       [c_raw([0, 20000, 65535]), c_table(srgb_dec, 17), c_table(pw(1.8), 256)],
                       'GVG test: v2 matrix, curv tables of 3, 17 and 256 entries'),
        ['v2', 'matrix', 'curv_table_3', 'curv_table_17', 'curv_table_256', 'different_curves_per_channel'],
        'short tables are linearly interpolated, a different one per channel')
    add(matrix_profile('mtx_v2_table1024', (2, 4), PRIM_SRGB, [c_table(lambda x: y_of_lstar(100 * x), 1024)] * 3,
                       'GVG test: v2 matrix, 1024-entry L* curves'),
        ['v2', 'matrix', 'curv_table_1024'], 'an L* (CIE lightness) curve sampled at 1024 points')
    add(matrix_profile('mtx_v2_table4096', (2, 4), PRIM_2020,
                       [c_table(lambda x: x / 4.5 if x < 0.081 else ((x + 0.099) / 1.099) ** (1 / 0.45), 4096)] * 3,
                       'GVG test: v2 matrix, BT.2020 primaries, 4096-entry curves'),
        ['v2', 'matrix', 'curv_table_4096', 'wide_gamut'], 'largest curv table; colours outside sRGB clip')
    add(matrix_profile('mtx_v4_para0', (4, 4), PRIM_SRGB, [c_para(0, [2.4])] * 3,
                       'GVG test: v4 matrix, para type 0 (gamma 2.4)'),
        ['v4', 'matrix', 'para_0'], 'para function 0: Y = X^g')
    add(matrix_profile('mtx_v4_para1', (4, 4), PRIM_ADOBE, [c_para(1, [2.6, 1.1, -0.1])] * 3,
                       'GVG test: v4 matrix, para type 1, zero below -b/a'),
        ['v4', 'matrix', 'para_1', 'flat_curve_start'], 'para function 1 with -b/a = 0.0909: flat black stretch')
    add(matrix_profile('mtx_v4_para2', (4, 4), PRIM_P3, [c_para(2, [2.2, 0.9, 0.1, -0.02])] * 3,
                       'GVG test: v4 matrix, para type 2 with negative c'),
        ['v4', 'matrix', 'para_2', 'para_clipped_low', 'curve_range_not_full'],
        'para function 2: (aX+b)^g + c is below 0 near black (clipped) and tops out at 0.98')
    add(matrix_profile('mtx_v4_para3', (4, 4), PRIM_SRGB, [c_para(3, PARA_SRGB)] * 3,
                       'GVG test: v4 matrix, para type 3 = sRGB curve'),
        ['v4', 'matrix', 'para_3', 'near_identity'], 'an sRGB profile written as v4: output = input within rounding')
    add(matrix_profile('mtx_v4_para4', (4, 4), PRIM_2020,
                       [c_para(4, (2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045, 0.02, 0.02))] * 3,
                       'GVG test: v4 matrix, para type 4 with offsets e and f'),
        ['v4', 'matrix', 'para_4', 'para_clipped_high', 'wide_gamut'],
        'para function 4: lifted black (f = 0.02) and e = 0.02 pushing the top past 1 (clipped)')
    add(matrix_profile('mtx_v4_mixed', (4, 4), PRIM_CUSTOM,
                       [c_table(pw(2.0), 64), c_para(3, PARA_709), c_gamma(1.8)],
                       'GVG test: v4 matrix, curv table, para and curv gamma mixed'),
        ['v4', 'matrix', 'curv_table_64', 'para_3', 'curv_gamma', 'different_curves_per_channel'],
        'one curve type per channel')
    chad = mmul(bradford(D65, D50), [[1, 0, 0], [0, 1, 0], [0, 0, 1]])
    add(matrix_profile('mtx_v4_chad', (4, 4), PRIM_P3, [c_para(3, PARA_SRGB)] * 3,
                       'GVG test: v4 Display P3 with chad', chad=[s15(chad[r][c]) for r in range(3) for c in range(3)]),
        ['v4', 'matrix', 'para_3', 'chad', 'wide_gamut'],
        'chad (Bradford D65 to D50) is informational: the colorants are already D50, applying chad again is wrong')
    add(matrix_profile('mtx_v2_flat_decreasing', (2, 4), PRIM_SRGB,
                       [flat_tab, c_raw([0, 65535]), c_table(lambda x: 1 - x ** 2.2, 33)],
                       'GVG test: v2 matrix, flat-ended and decreasing curves'),
        ['v2', 'matrix', 'curv_table_16', 'flat_curve_start', 'flat_curve_end', 'decreasing_curve'],
        'curves with flat runs at both ends and a decreasing one: the inverse follows ICC.1:2022 F.1')
    # --- grey
    add(gray_profile('gray_v2_gamma18', (2, 4), c_gamma(1.8), 'GVG test: v2 grey, gamma 1.8'),
        ['v2', 'gray', 'curv_gamma'], 'kTRC as a gamma; PCS = Y times the D50 white')
    add(gray_profile('gray_v4_para3', (4, 4), c_para(3, PARA_SRGB), 'GVG test: v4 grey, sRGB curve'),
        ['v4', 'gray', 'para_3', 'near_identity'], 'grey with the sRGB curve: grey in = grey out')
    add(gray_profile('gray_v2_table256', (2, 4), c_table(lambda x: y_of_lstar(100 * x), 256),
                     'GVG test: v2 grey, L* table'), ['v2', 'gray', 'curv_table_256'], 'perceptually uniform grey')
    add(gray_profile('gray_v4_identity', (4, 4), c_identity(), 'GVG test: v4 grey, linear'),
        ['v4', 'gray', 'curv_identity'], 'linear grey')
    add(gray_profile('gray_v4_para4', (4, 4), c_para(4, (2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045, 0.02,
                                                         0.02)),
                     'GVG test: v4 grey, para 4 with offsets'), ['v4', 'gray', 'para_4', 'para_clipped_high'],
        'lifted black, clipped top')

    # --- lut8 / lut16
    srgb_xyz = rgb_target(PRIM_SRGB, WHITE_D65, srgb_dec)
    adobe_xyz = rgb_target(PRIM_ADOBE, WHITE_D65, pw(2.2))
    p3_xyz = rgb_target(PRIM_P3, WHITE_D65, srgb_dec)
    bt2020_xyz = rgb_target(PRIM_2020, WHITE_D65, pw(2.4))

    def lab_of(f):
        return lambda dev: xyz_to_lab(*f(dev))

    add(lut_profile('rgb_lut8_lab', (2, 4), 'RGB ', 'Lab ',
                    make_mft('mft1', 3, 9, [pw(0.9)] * 3, [pw(1 / 0.9)] * 3, lab_of(srgb_xyz), enc_lab_v4,
                             [ident] * 3, [ident] * 3), 'GVG test: RGB lut8 (mft1), Lab, grid 9'),
        ['v2', 'lut8', 'pcs_lab', 'lab_8bit', 'clut_grid_9'], 'sRGB as an 8-bit LUT to Lab: close to the input')
    add(lut_profile('cmyk_lut8_lab', (2, 4), 'CMYK', 'Lab ',
                    make_mft('mft1', 4, 6, [ident] * 4, [ident] * 4, lab_of(cmyk_target), enc_lab_v4,
                             [ident] * 3, [ident] * 3), 'GVG test: CMYK lut8 (mft1), Lab, grid 6'),
        ['v2', 'lut8', 'cmyk', 'pcs_lab', 'lab_8bit', 'clut_grid_6'], 'four-input 8-bit LUT')
    lcurve = lambda v: LEG_MAX * clamp01(v / LEG_MAX) ** 0.95 if v < LEG_MAX else LEG_MAX     # noqa: E731
    lcurve_inv = lambda v: LEG_MAX * clamp01(v / LEG_MAX) ** (1 / 0.95)                       # noqa: E731
    add(lut_profile('rgb_lut16_lab_v2', (2, 4), 'RGB ', 'Lab ',
                    make_mft('mft2', 3, 17, [pw(0.8)] * 3, [pw(1 / 0.8)] * 3, lab_of(adobe_xyz), enc_lab_legacy,
                             [lcurve, ident, ident], [lcurve_inv, ident, ident], 256, 4096),
                    'GVG test: RGB lut16 (mft2), legacy Lab, grid 17'),
        ['v2', 'lut16', 'pcs_lab', 'lab_legacy16', 'clut_grid_17', 'table_256', 'table_4096'],
        'lut16 Lab uses the legacy 16-bit encoding (0xFF00 = L 100); 4096-entry output tables')
    add(lut_profile('rgb_lut16_xyz_v2', (2, 4), 'RGB ', 'XYZ ',
                    make_mft('mft2', 3, 5, [ident] * 3, [ident] * 3, p3_xyz, enc_xyz16, [ident] * 3, [ident] * 3,
                             2, 2),
                    'GVG test: RGB lut16 (mft2), XYZ, grid 5, 2-entry tables'),
        ['v2', 'lut16', 'pcs_xyz', 'xyz_u1fixed15', 'clut_grid_5', 'table_2', 'wide_gamut'],
        'lut16 XYZ: 0x8000 = 1.0; two-entry tables')
    add(lut_profile('rgb_lut16_lab_v4', (4, 4), 'RGB ', 'Lab ',
                    make_mft('mft2', 3, 3, [pw(1 / 1.2)] * 3, [pw(1.2)] * 3, lab_of(bt2020_xyz), enc_lab_legacy,
                             [ident] * 3, [ident] * 3, 1024, 512),
                    'GVG test: RGB lut16 in a v4 profile, legacy Lab, grid 3'),
        ['v4', 'lut16', 'pcs_lab', 'lab_legacy16', 'clut_grid_3', 'table_1024', 'table_512', 'wide_gamut'],
        'a v4 profile\'s lut16 still uses the legacy Lab encoding; a coarse grid')
    add(lut_profile('cmyk_lut16_lab', (2, 4), 'CMYK', 'Lab ',
                    make_mft('mft2', 4, 9, [lambda x: x + 0.15 * x * (1 - x)] * 4,
                             [lambda y: (1.15 - math.sqrt(1.15 ** 2 - 0.6 * y)) / 0.3] * 4, lab_of(cmyk_target),
                             enc_lab_legacy, [ident] * 3, [ident] * 3, 256, 256),
                    'GVG test: CMYK lut16 (mft2), legacy Lab, grid 9'),
        ['v2', 'lut16', 'cmyk', 'pcs_lab', 'lab_legacy16', 'clut_grid_9', 'table_256'], 'CMYK with dot-gain tables')
    add(lut_profile('cmyk_lut16_xyz_v4', (4, 4), 'CMYK', 'XYZ ',
                    make_mft('mft2', 4, 7, [ident] * 4, [ident] * 4, cmyk_target, enc_xyz16, [ident] * 3, [ident] * 3,
                             2, 2), 'GVG test: CMYK lut16, XYZ, grid 7'),
        ['v4', 'lut16', 'cmyk', 'pcs_xyz', 'xyz_u1fixed15', 'clut_grid_7', 'table_2'], 'CMYK to XYZ')

    # --- lutAtoBType
    sx = 32768.0 / 65535.0
    srgb_mat = colorant_matrix(PRIM_SRGB, WHITE_D65)
    lab_rows = [[0.2225, 0.7169, 0.0606], [0.6, -0.6, 0.0], [0.0, 0.5, -0.5]]

    def mab(i, A=None, clut=None, M=None, mat=None, B=None, **kw):
        L = {'t': 'mAB', 'i': i, 'o': 3, 'A': A, 'clut': clut, 'M': M, 'mat': mat, 'B': B}
        L.update(kw)
        return L

    def clut_of(grid, prec, fn):
        return {'grid': list(grid), 'prec': prec, 'data': sample_grid(grid, fn, 255 if prec == 1 else 65535)}

    add(lut_profile('rgb_mab_B_xyz', (4, 4), 'RGB ', 'XYZ ',
                    mab(3, B=[c_para(1, [2.2, (D50[k] * sx) ** (1 / 2.2), 0.0]) for k in range(3)]),
                    'GVG test: lutAtoBType, B curves only, XYZ'),
        ['v4', 'mAB', 'mab_B', 'pcs_xyz', 'para_1'], 'B only: R, G, B go straight to X, Y, Z (odd colours, by design)')
    add(lut_profile('rgb_mab_B_lab', (4, 4), 'RGB ', 'Lab ',
                    mab(3, B=[c_table(pw(0.8), 256), c_raw([16384, 49151]), c_para(1, [1.0, 0.5, 0.25])]),
                    'GVG test: lutAtoBType, B curves only, Lab'),
        ['v4', 'mAB', 'mab_B', 'pcs_lab', 'lab_v4_16', 'curv_table_256', 'curv_table_2', 'para_1'],
        'B only: R -> L, G -> a, B -> b (both -64..63, so XYZ stays inside the PCSXYZ range)')
    add(lut_profile('rgb_mab_MmB_xyz', (4, 4), 'RGB ', 'XYZ ',
                    mab(3, M=[c_para(3, PARA_SRGB)] * 3, mat=mat12(srgb_mat, [0.002] * 3, sx),
                        B=[c_raw([0, 65535])] * 3), 'GVG test: lutAtoBType, M, matrix with offsets, B; XYZ'),
        ['v4', 'mAB', 'mab_M_matrix_B', 'pcs_xyz', 'matrix_offsets', 'para_3', 'curv_table_2'],
        'the matrix form of sRGB (scaled by 32768/65535) plus a 0.002 offset (lifted black)')
    add(lut_profile('rgb_mab_MmB_lab', (4, 4), 'RGB ', 'Lab ',
                    mab(3, M=[c_gamma(2.2)] * 3, mat=mat12(lab_rows, [0.0, 0.5, 0.5]),
                        B=[c_para(4, PARA_LSTAR), c_identity(), c_identity()]),
                    'GVG test: lutAtoBType, M, matrix, B; Lab; matrix output clipped'),
        ['v4', 'mAB', 'mab_M_matrix_B', 'pcs_lab', 'lab_v4_16', 'matrix_offsets', 'matrix_clip', 'para_4',
         'curv_gamma', 'curv_identity'],
        'matrix rows give Y, 0.5 + 0.6(r - g), 0.5 + 0.5(g - b): saturated colours leave [0, 1] and are clipped')
    add(lut_profile('rgb_mab_ACB_xyz', (4, 4), 'RGB ', 'XYZ ',
                    mab(3, A=[c_identity()] * 3, B=[c_identity()] * 3, share={'A': 'B'}, order=('A', 'clut', 'B'),
                        clut=clut_of((17, 17, 17), 2, lambda u: enc_xyz16(
                            [v + 0.03 * u[0] * u[1] * (1 - u[2]) for v in adobe_xyz(u)]))),
                    'GVG test: lutAtoBType, A, CLUT 17^3 16-bit, B; XYZ; stored in processing order, A = B'),
        ['v4', 'mAB', 'mab_A_clut_B', 'pcs_xyz', 'clut_grid_17', 'clut_16bit', 'shared_curves', 'storage_order',
         'curv_identity'],
        'A and B offsets point at the same curves; elements stored A, CLUT, B (readers must follow the offsets)')
    add(lut_profile('rgb_mab_ACB_lab', (4, 4), 'RGB ', 'Lab ',
                    mab(3, A=[c_para(3, PARA_709), c_table(pw(2.0), 16), c_para(0, [1.8])],
                        clut=clut_of((5, 9, 17), 1, lambda u: (lambda v: [v[0] ** (1 / 0.8), v[1], v[2]])(
                            enc_lab_v4(xyz_to_lab(*adobe_xyz([1.099 * u[0] ** 0.45 - 0.099 if u[0] >= 0.018
                                                              else u[0] * 4.5,
                                                              u[1] ** 0.5, u[2] ** (1 / 1.8)]))))),
                        B=[c_table(pw(0.8), 256), c_identity(), c_gamma(1.0)]),
                    'GVG test: lutAtoBType, A, CLUT 5x9x17 8-bit, B; Lab'),
        ['v4', 'mAB', 'mab_A_clut_B', 'pcs_lab', 'lab_v4_16', 'clut_grid_per_dimension', 'clut_8bit', 'para_3',
         'para_0', 'curv_table_16', 'curv_table_256', 'curv_gamma'],
        'a different number of grid points per input (5, 9, 17), 8-bit CLUT entries')
    add(lut_profile('rgb_mab_ACMmB_xyz', (4, 4), 'RGB ', 'XYZ ',
                    mab(3, A=[c_gamma(1 / 2.2)] * 3,
                        clut=clut_of((2, 3, 4), 2, lambda u: [clamp01(u[0] * 0.96 + 0.04 * u[1]),
                                                              clamp01(u[1] * 0.98 + 0.02 * u[2]),
                                                              clamp01(u[2] * 0.97 + 0.03 * u[0])]),
                        M=[c_gamma(2.2)] * 3, mat=mat12(srgb_mat, [0.001, 0.001, 0.001], sx),
                        B=[c_para(0, [1.0])] * 3),
                    'GVG test: lutAtoBType, all five elements, CLUT 2x3x4; XYZ'),
        ['v4', 'mAB', 'mab_A_clut_M_matrix_B', 'pcs_xyz', 'clut_grid_per_dimension', 'clut_grid_2', 'clut_16bit',
         'matrix_offsets', 'curv_gamma', 'para_0'],
        'all five elements; the smallest grids (2, 3 and 4 points)')
    add(lut_profile('rgb_mab_ACMmB_lab', (4, 4), 'RGB ', 'Lab ',
                    mab(3, A=[c_para(3, PARA_SRGB)] * 3,
                        clut=clut_of((9, 9, 9), 2, lambda u: [clamp01(1.05 * u[0] - 0.05 * (u[1] + u[2]) / 2),
                                                              clamp01(1.05 * u[1] - 0.05 * (u[0] + u[2]) / 2),
                                                              clamp01(1.05 * u[2] - 0.05 * (u[0] + u[1]) / 2)]),
                        M=[c_table(ident, 1024)] * 3, mat=mat12(lab_rows, [0.0, 0.5, 0.5]),
                        B=[c_para(4, PARA_LSTAR), c_para(0, [1.0]), c_para(0, [1.0])],
                        order=('M', 'mat', 'A', 'clut', 'B')),
                    'GVG test: lutAtoBType, all five elements, CLUT 9^3; Lab; unusual storage order'),
        ['v4', 'mAB', 'mab_A_clut_M_matrix_B', 'pcs_lab', 'lab_v4_16', 'clut_grid_9', 'clut_16bit', 'matrix_clip',
         'matrix_offsets', 'para_3', 'para_4', 'curv_table_1024', 'storage_order'],
        'elements stored M, matrix, A, CLUT, B: only the offsets say where each one is')
    add(lut_profile('rgb_mab_big_lab', (4, 4), 'RGB ', 'Lab ',
                    mab(3, A=[c_identity()] * 3, clut=clut_of((33, 33, 33), 2, lambda u: enc_lab_v4(
                        xyz_to_lab(*p3_xyz(u)))), B=[c_identity()] * 3),
                    'GVG test: lutAtoBType, CLUT 33^3 16-bit (large profile); Lab'),
        ['v4', 'mAB', 'mab_A_clut_B', 'pcs_lab', 'lab_v4_16', 'clut_grid_33', 'clut_16bit', 'large_profile',
         'wide_gamut'],
        'Display P3 as a 216 KB CLUT: more than one JPEG APP2 segment')
    add(lut_profile('cmyk_mab_ACB_lab', (4, 4), 'CMYK', 'Lab ',
                    mab(4, A=[c_para(0, [1.0]), c_para(0, [1.1]), c_para(0, [1.2]), c_para(0, [1.3])],
                        clut=clut_of((5, 6, 7, 8), 2, lambda u: enc_lab_v4(xyz_to_lab(*cmyk_target(
                            [u[0], u[1] ** (1 / 1.1), u[2] ** (1 / 1.2), u[3] ** (1 / 1.3)])))),
                        B=[c_identity()] * 3),
                    'GVG test: CMYK lutAtoBType, A, CLUT 5x6x7x8, B; Lab'),
        ['v4', 'mAB', 'cmyk', 'mab_A_clut_B', 'pcs_lab', 'lab_v4_16', 'clut_grid_per_dimension', 'clut_16bit',
         'para_0'], 'four inputs, a different grid size per input')
    dot = lambda x: x + 0.12 * x * (1 - x)                                                   # noqa: E731
    dot_inv = lambda y: (1.12 - math.sqrt(1.12 ** 2 - 0.48 * y)) / 0.24                        # noqa: E731
    add(lut_profile('cmyk_mab_ACMmB_xyz', (4, 4), 'CMYK', 'XYZ ',
                    mab(4, A=[c_table(dot, 64)] * 4,
                        clut=clut_of((9, 9, 9, 9), 1, lambda u: [
                            clamp01(v) ** (1 / 2.2) for v in mvec(minv(mmul(D65_TO_D50, SRGB_TO_XYZ)),
                                                                   cmyk_target([dot_inv(x) for x in u]))]),
                        M=[c_gamma(2.2)] * 3, mat=mat12(srgb_mat, [0.0] * 3, sx), B=[c_identity()] * 3),
                    'GVG test: CMYK lutAtoBType, all elements, CLUT 9^4 8-bit; XYZ'),
        ['v4', 'mAB', 'cmyk', 'mab_A_clut_M_matrix_B', 'pcs_xyz', 'clut_grid_9', 'clut_8bit', 'curv_table_64',
         'curv_gamma'], 'CMYK through a CLUT to gamma-encoded RGB, then M curves and the matrix')
    add(lut_profile('gray_mab_lab', (4, 4), 'GRAY', 'Lab ',
                    mab(1, A=[c_para(3, PARA_SRGB)], B=[c_identity()] * 3,
                        clut=clut_of((17,), 2, lambda u: enc_lab_v4([lstar_of_y(u[0]), 24 * u[0] * (1 - u[0]),
                                                                     60 * u[0] * (1 - u[0])]))),
                    'GVG test: grey lutAtoBType, 1 to 3 through a 17-point CLUT (toned grey); Lab'),
        ['v4', 'mAB', 'gray', 'mab_A_clut_B', 'pcs_lab', 'lab_v4_16', 'clut_grid_17', 'clut_16bit', 'para_3'],
        'one input, three outputs: a sepia-toned grey')
    return out


# ================================================================================================ patches

def patch_inputs(nch, seed):
    rng = random.Random(seed)
    pts = []
    pts += [list(c) for c in itertools.product((0, 255), repeat=nch)]
    if nch == 1:
        pts += [[v] for v in range(0, 256, 5)] + [[rng.randrange(256)] for _ in range(10)]
    else:
        for v in range(0, 256, 17):
            pts.append([v] * 3 if nch == 3 else [v, v, v, 0])
            if nch == 4:
                pts.append([0, 0, 0, v])
        for c in range(nch):
            for v in (32, 64, 128, 192, 224):
                p = [0] * nch
                p[c] = v
                pts.append(p)
        if nch == 3:
            pts += [[255, 128, 0], [128, 255, 0], [0, 128, 255], [255, 0, 128], [64, 32, 16], [250, 250, 245],
                    [5, 3, 1], [1, 1, 1], [254, 254, 254], [200, 150, 120]]
        target = 120 if nch == 3 else 140
        while len(pts) < target:
            pts.append([rng.randrange(256) for _ in range(nch)])
    seen, out = set(), []
    for p in pts:
        t = tuple(p)
        if t not in seen:
            seen.add(t)
            out.append(p)
    return out


def r9(v):
    return [float('%.10g' % x) for x in v]


def make_patches(m, seed):
    recs = []
    for p in patch_inputs(m['nch'], seed):
        dev = [v / 255.0 for v in p]
        xyz, lab = eval_pcs(m, dev, 'nlin')
        s = pcs_to_srgb(xyz)
        r = {'in8': p, 'pcs': r9(xyz), 'srgb': r9(s), 'srgb8': [to8(v) for v in s]}
        if lab is not None:
            r['lab'] = r9(lab)
            if min(xyz) < 0.0 or max(xyz) > 65535.0 / 32768.0:
                r['pcs_outside_u1fixed15'] = True       # an integer-PCS CMM clips here (ICC.1:2022 6.4); we don't
        if has_clut(m):
            xyz2, lab2 = eval_pcs(m, dev, 'simplex')
            s2 = pcs_to_srgb(xyz2)
            r['pcs_simplex'] = r9(xyz2)
            r['srgb_simplex'] = r9(s2)
            r['srgb8_simplex'] = [to8(v) for v in s2]
        recs.append(r)
    entry = {'profile': m['name'], 'channels': m['nch'], 'patches': recs}
    if m['kind'] in ('matrix', 'gray'):
        extra = [[0.0, 0.0, 0.0], [D50[0] * 1.2, 1.2, D50[2] * 1.2], [D50[0] * 0.5, 0.5, D50[2] * 0.5],
                 mvec(mmul(D65_TO_D50, rgb_to_xyz_matrix(PRIM_2020, WHITE_D65)), [0, 1, 0]),
                 mvec(mmul(D65_TO_D50, rgb_to_xyz_matrix(PRIM_2020, WHITE_D65)), [1, 0, 0]),
                 mvec(mmul(D65_TO_D50, rgb_to_xyz_matrix(PRIM_2020, WHITE_D65)), [0, 0, 1]),
                 [0.01, 0.002, 0.03], [0.9, 0.3, 0.05], [0.2, 0.6, 1.1]]
        inv = []
        for xyz in [rr['pcs'] for rr in recs] + extra:
            inv.append({'pcs': r9(xyz), 'device': r9(eval_inverse(m, xyz))})
        entry['inverse'] = inv
    return entry


# ================================================================================================ picture sources

def hsv(h, s, v):
    h = (h % 1.0) * 6
    i = int(h)
    f = h - i
    p, q, t = v * (1 - s), v * (1 - s * f), v * (1 - s * (1 - f))
    return [(v, t, p), (q, v, p), (p, v, t), (p, q, v), (t, p, v), (v, p, q)][i % 6]


W, H = 64, 48


def pattern_rgb(maxv, w=W, h=H):
    bars = [(1, 1, 1), (1, 1, 0), (0, 1, 1), (0, 1, 0), (1, 0, 1), (1, 0, 0), (0, 0, 1), (0, 0, 0)]
    px = []
    for y in range(h):
        for x in range(w):
            t = x / (w - 1)
            if y < 12:
                band = y // 3
                c = [t] * 3 if band == 3 else [t if k == band else 0.0 for k in range(3)]
            elif y < 24:
                lvl = 1.0 if y < 18 else 0.5
                c = [b * lvl for b in bars[x * 8 // w]]
            elif y < 36:
                c = hsv(t, 1.0, 1.0 - (y - 24) / 24.0)
            else:
                c = hsv(t, 1.0 - (y - 36) / 12.0, 1.0)
            px.append(tuple(int(math.floor(clamp01(v) * maxv + 0.5)) for v in c))
    return px


def pq_signal(nits):
    y = (nits / 10000.0) ** PQ_M1
    return ((PQ_C1 + PQ_C2 * y) / (1 + PQ_C3 * y)) ** PQ_M2


def pattern_hdr(tc, maxv, w=W, h=H):
    """Like pattern_rgb, but bars at the reference-white signal (203 cd/m2) and at 1000 cd/m2, hue sweeps between."""
    ref, hi = (pq_signal(203.0), pq_signal(1000.0)) if tc == 16 else (0.75, 1.0)
    bars = [(1, 1, 1), (1, 1, 0), (0, 1, 1), (0, 1, 0), (1, 0, 1), (1, 0, 0), (0, 0, 1), (0, 0, 0)]
    px = []
    for y in range(h):
        for x in range(w):
            t = x / (w - 1)
            if y < 12:
                band = y // 3
                c = [t] * 3 if band == 3 else [t if k == band else 0.0 for k in range(3)]
            elif y < 24:
                lvl = ref if y < 18 else hi
                c = [b * lvl for b in bars[x * 8 // w]]
            elif y < 36:
                c = [v * hi for v in hsv(t, 1.0, 1.0 - (y - 24) / 24.0)]
            else:
                c = [v * ref for v in hsv(t, 1.0 - (y - 36) / 12.0, 1.0)]
            px.append(tuple(int(math.floor(clamp01(v) * maxv + 0.5)) for v in c))
    return px


def pattern_gray(maxv, w=W, h=H):
    px = []
    for y in range(h):
        for x in range(w):
            t = x / (w - 1)
            if y < 16:
                v = t
            elif y < 32:
                v = (x // 8) / 7.0 if y < 24 else 1.0 - (x // 4) / 15.0
            else:
                v = ((x + y) % 16) / 15.0 * (0.25 if y < 40 else 1.0)
            px.append((int(math.floor(clamp01(v) * maxv + 0.5)),))
    return px


def alpha_of(x, y, w=W, h=H):
    """Never 0, so the colour of every pixel is defined whatever a decoder does with fully transparent ones."""
    return 255 - (x * 247) // (w - 1) if y < h // 2 else (255 if x % 2 else 96)


class Source:
    """How a picture's samples become sRGB: an ICC model, or PNG chunks (sRGB, gAMA, cHRM, cICP)."""

    def __init__(self, kind, **kw):
        self.kind = kind
        self.kw = kw
        self.cache = {}
        if kind == 'gamma_chrm':
            ch = kw['chrm']
            white = (ch[0], ch[1])
            prims = ((ch[2], ch[3]), (ch[4], ch[5]), (ch[6], ch[7]))
            self.M = mmul(XYZ_TO_SRGB, mmul(bradford(xy_to_XYZ(*white), D65), rgb_to_xyz_matrix(prims, white)))
        if kind == 'cicp':
            prims, white = CICP_PRIMARIES[kw['cp']]
            self.M = mmul(XYZ_TO_SRGB, mmul(bradford(xy_to_XYZ(*white), D65), rgb_to_xyz_matrix(prims, white)))

    def __call__(self, dev, method='nlin'):
        key = (tuple(dev), method)
        r = self.cache.get(key)
        if r is None:
            r = self.cache[key] = self._eval(dev, method)
        return r

    def _eval(self, dev, method):
        k = self.kind
        if k == 'icc':
            m = self.kw['model']
            if m['nch'] == 1 and len(dev) == 3:
                dev = dev[:1]
            return pcs_to_srgb(eval_pcs(m, dev, method)[0])
        if len(dev) == 1:
            dev = dev * 3
        if k == 'srgb':
            return [clamp01(v) for v in dev]
        if k == 'gamma':
            return [srgb_enc(v ** (1.0 / self.kw['gamma'])) for v in dev]
        if k == 'gamma_chrm':
            lin = [v ** (1.0 / self.kw['gamma']) for v in dev]
            return [srgb_enc(v) for v in mvec(self.M, lin)]
        tc = self.kw['tc']
        if tc == 13:
            return [srgb_enc(v) for v in mvec(self.M, [srgb_dec(v) for v in dev])]
        if tc == 16:
            lin, L = [pq_eotf(v) / REF_WHITE for v in dev], 10000.0 / REF_WHITE
        elif tc == 18:
            lin, L = [v / REF_WHITE for v in hlg_display(dev)], 1000.0 / REF_WHITE
        else:
            raise ValueError('transfer %d' % tc)
        return [srgb_enc(tone(v, L)) for v in mvec(self.M, lin)]

    def simplex_differs(self):
        return self.kind == 'icc' and has_clut(self.kw['model'])


CICP_PRIMARIES = {1: (PRIM_SRGB, WHITE_D65), 9: (PRIM_2020, WHITE_D65), 11: (PRIM_P3, WHITE_DCI),
                  12: (PRIM_P3, WHITE_D65)}


def expected_rgba(src, px, maxv, alpha, method):
    out = bytearray()
    for i, p in enumerate(px):
        s = src([v / maxv for v in p], method)
        out += bytes(to8(v) for v in s) + bytes((alpha[i] if alpha else 255,))
    return out


def sidecar(w, h, rgba):
    return struct.pack('<II', w, h) + bytes(rgba)


def tolerance_map(src, px, maxv, floor=3, step=1):
    """Per-pixel tolerance for lossy pictures: the largest change of the expected 8-bit result when one decoded
    channel moves by +-step levels (decoders' IDCT and colour conversion round differently), plus 1, at least floor."""
    out = bytearray()
    memo = {}
    for p in px:
        t = memo.get(p)
        if t is None:
            base = [to8(v) for v in src([v / maxv for v in p])]
            w = 0
            for ch in range(len(p)):
                for d in (-step, step):
                    q = list(p)
                    q[ch] = min(maxv, max(0, q[ch] + d))
                    o = [to8(v) for v in src([v / maxv for v in q])]
                    w = max(w, max(abs(a - b) for a, b in zip(o, base)))
            t = memo[p] = min(255, max(floor, w + 1))
        out.append(t)
    return out


# ================================================================================================ file writers

def png_chunk(t, data):
    return struct.pack('>I', len(data)) + t + data + struct.pack('>I', zlib.crc32(t + data) & 0xFFFFFFFF)


def png_filter(ft, row, prev, bpp):
    out = bytearray(len(row))
    for i in range(len(row)):
        a = row[i - bpp] if i >= bpp else 0
        b = prev[i]
        c = prev[i - bpp] if i >= bpp else 0
        if ft == 0:
            pr = 0
        elif ft == 1:
            pr = a
        elif ft == 2:
            pr = b
        elif ft == 3:
            pr = (a + b) >> 1
        else:
            p = a + b - c
            pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
            pr = a if pa <= pb and pa <= pc else b if pb <= pc else c
        out[i] = (row[i] - pr) & 255
    return out


def png_bytes(w, h, ctype, depth, samples, pre, plte=None, trns=None):
    """samples: per pixel a tuple of channel values (index for palette images)."""
    nch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]
    bpp = max(1, nch * depth // 8)
    raw = bytearray()
    prev = bytes(w * bpp)
    for y in range(h):
        row = bytearray()
        for x in range(w):
            for v in samples[y * w + x]:
                row += struct.pack('>H', v) if depth == 16 else bytes((v,))
        ft = y % 5
        raw.append(ft)
        raw += png_filter(ft, row, prev, bpp)
        prev = bytes(row)
    out = b'\x89PNG\r\n\x1a\n' + png_chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, depth, ctype, 0, 0, 0))
    for t, d in pre:
        out += png_chunk(t, d)
    if plte:
        out += png_chunk(b'PLTE', plte)
    if trns:
        out += png_chunk(b'tRNS', trns)
    return out + png_chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + png_chunk(b'IEND', b'')


def iccp_chunk(name, prof):
    """PNG keyword rules: 1-79 printable Latin-1 characters, no leading, trailing or double spaces."""
    kw = ' '.join(''.join(ch if 32 <= ord(ch) <= 126 else ' ' for ch in name).split())[:79].strip()
    return (b'iCCP', kw.encode('latin-1') + b'\0\0' + zlib.compress(prof, 9))


def jpeg_idct_planes(fr):
    """Float inverse DCT of the encoder's coefficient blocks -> one 0..255 plane per component (4:4:4 only)."""
    cosv = [[(math.sqrt(0.5) if u == 0 else 1.0) * 0.5 * math.cos((2 * x + 1) * u * math.pi / 16) for u in range(8)]
            for x in range(8)]
    planes = []
    for c in fr.comps:
        qt = fr.qts[c.tq]
        pl = [0] * (fr.w * fr.h)
        for by in range(c.bh):
            for bx in range(c.bw):
                blk = c.blocks[by * c.gw + bx]
                F = [blk[k] * qt[k] for k in range(64)]
                tmp = [[sum(cosv[y][v] * F[v * 8 + u] for v in range(8)) for u in range(8)] for y in range(8)]
                for y in range(8):
                    yy = by * 8 + y
                    if yy >= fr.h:
                        break
                    for x in range(8):
                        xx = bx * 8 + x
                        if xx >= fr.w:
                            continue
                        s = sum(cosv[x][u] * tmp[y][u] for u in range(8)) + 128
                        pl[yy * fr.w + xx] = min(255, max(0, int(math.floor(s + 0.5))))
        planes.append(pl)
    return planes


def ycc_to_rgb(Y, Cb, Cr):
    """T.871 conversion, rounded and clamped."""
    def cl(v):
        v = int(math.floor(v + 0.5))
        return 0 if v < 0 else 255 if v > 255 else v
    return (cl(Y + 1.402 * (Cr - 128)), cl(Y - (0.114 * 1.772 * (Cb - 128) + 0.299 * 1.402 * (Cr - 128)) / 0.587),
            cl(Y + 1.772 * (Cb - 128)))


def icc_app2(prof, chunk):
    pieces = [prof[i:i + chunk] for i in range(0, len(prof), chunk)]
    if len(pieces) > 255:
        raise ValueError('profile needs more than 255 APP2 segments')
    return [jpeg_enc.segment(0xE2, b'ICC_PROFILE\0' + bytes((k + 1, len(pieces))) + p) for k, p in enumerate(pieces)]


def jpeg_with_icc(px, gray, prof, chunk=65519, order=None, place='app0'):
    """(JPEG bytes, decoded RGB pixel tuples) for 8-bit RGB (or grey) pixels."""
    rgb = bytearray()
    for p in px:
        rgb += bytes(p * 3 if gray else p)
    fr = jpeg_enc.build_frame(rgb, W, H, [(1, 1)] if gray else [(1, 1)] * 3, 100)
    data, _ = jpeg_enc.encode(fr, jpeg_enc.Opts())
    segs = icc_app2(prof, chunk) if prof else []
    if order == 'reverse':
        segs = segs[::-1]
    if place == 'app0':
        pos = 4 + struct.unpack_from('>H', data, 4)[0]          # after SOI and APP0
    else:
        pos = data.index(b'\xFF\xDB')
        pos += 2 + struct.unpack_from('>H', data, pos + 2)[0]    # after the DQT segment
    data = data[:pos] + b''.join(segs) + data[pos:]
    planes = jpeg_idct_planes(fr)
    if gray:
        dec = [(v,) for v in planes[0]]
    else:
        dec = [ycc_to_rgb(planes[0][i], planes[1][i], planes[2][i]) for i in range(W * H)]
    return data, dec


def webp_with_icc(px, alpha, prof):
    argb = [((alpha[i] if alpha else 255) << 24) | (p[0] << 16) | (p[1] << 8) | p[2] for i, p in enumerate(px)]
    bs =webp_enc.vp8l_encode(argb, W, H, webp_enc.auto_opts(argb))
    w2, h2, back = webp_enc.vp8l_decode(bs)
    if (w2, h2) != (W, H) or back != argb:
        raise AssertionError('VP8L round trip failed')
    return webp_enc.riff([webp_enc.vp8x_chunk(W, H, icc=True, alpha=bool(alpha)), webp_enc.chunk(b'ICCP', prof),
                          webp_enc.chunk(b'VP8L', bs)])


# ================================================================================================ suite

def load_profiles(outdir, log=print):
    """Write our profiles and copy Windows' ones; returns [(name, file, bytes, model, features, why, spec_desc)]."""
    pdir = os.path.join(outdir, 'profiles')
    os.makedirs(pdir, exist_ok=True)
    res = []
    for spec, feats, why in make_profiles():
        data = build_profile(spec)
        fn = spec['name'] + '.icc'
        with open(os.path.join(pdir, fn), 'wb') as f:
            f.write(data)
        m = parse_model(data, spec['name'])
        res.append((spec['name'], fn, data, m, feats, why, spec['desc']))
    for name, src in WIN_PROFILES:
        path = os.path.join(WINCOLOR, src)
        if not os.path.exists(path):
            log('%s not found: skipped' % path)
            continue
        fn = name + '.icm'
        shutil.copyfile(path, os.path.join(pdir, fn))
        data = open(path, 'rb').read()
        m = parse_model(data, name)
        kind = 'matrix' if m['kind'] == 'matrix' else m['a2b0']['t']
        feats = ['v%d' % m['version'][0], 'windows', m['kind'] if m['kind'] != 'lut' else 'lut16']
        if m['space'] == 'CMYK':
            feats.append('cmyk')
        res.append((name, fn, data, m, feats, 'shipped with Windows (%s): a real-world %s profile' % (src, kind),
                    src))
    return res


def build_pictures(outdir, profs, log=print):
    pdir = os.path.join(outdir, 'pictures')
    os.makedirs(pdir, exist_ok=True)
    by = {p[0]: p for p in profs}
    cases = []
    rgb8, rgb16 = pattern_rgb(255), pattern_rgb(65535)
    g8, g16 = pattern_gray(255), pattern_gray(65535)
    alpha = [alpha_of(i % W, i // W) for i in range(W * H)]

    def emit(name, fmt, blob, src, px, maxv, alpha_vals, profile, feats, why, tol=1, decoded=None):
        fn = name + '.' + fmt
        with open(os.path.join(pdir, fn), 'wb') as f:
            f.write(blob)
        use = decoded if decoded is not None else px
        exp = expected_rgba(src, use, maxv, alpha_vals, 'nlin')
        with open(os.path.join(pdir, name + '.srgb'), 'wb') as f:
            f.write(sidecar(W, H, exp))
        rec = {'file': fn, 'format': fmt, 'profile': profile, 'features': feats, 'tolerance': tol, 'why': why,
               'sidecar': name + '.srgb', 'size': [W, H]}
        if decoded is not None:                        # lossy: where a decoder's rounding matters more than tol
            tm = tolerance_map(src, decoded, maxv, floor=tol)
            with open(os.path.join(pdir, name + '.tol'), 'wb') as f:
                f.write(struct.pack('<II', W, H) + bytes(tm))
            rec['tolerance_map'] = name + '.tol'
            rec['tolerance_map_max'] = max(tm)
            rec['pixels_above_tolerance'] = sum(1 for t in tm if t > tol)
        if src.simplex_differs():
            exp2 = expected_rgba(src, use, maxv, alpha_vals, 'simplex')
            if exp2 != exp:
                with open(os.path.join(pdir, name + '.simplex.srgb'), 'wb') as f:
                    f.write(sidecar(W, H, exp2))
                rec['alt_sidecar'] = name + '.simplex.srgb'
                rec['alt_differs_max'] = max(abs(a - b) for a, b in zip(exp, exp2))
        cases.append(rec)

    def icc_src(pname):
        return Source('icc', model=by[pname][3])

    # PNG with iCCP: every RGB profile at least once
    rgb_icc = [p[0] for p in profs if p[3]['space'] == 'RGB ']
    for pname in rgb_icc:
        prof = by[pname][2]
        feats = ['png', 'iCCP'] + by[pname][4]
        if pname == 'mtx_v4_para3':
            blob = png_bytes(W, H, 2, 16, rgb16, [iccp_chunk('v4 sRGB-like', prof)])
            emit('png16_' + pname, 'png', blob, icc_src(pname), rgb16, 65535, None, pname, feats + ['16bit'],
                 '16-bit samples through a v4 para profile')
        if pname == 'mtx_v4_mixed':
            samples = [p + (alpha[i],) for i, p in enumerate(rgb8)]
            blob = png_bytes(W, H, 6, 8, samples, [iccp_chunk('mixed curves', prof)])
            emit('pngA_' + pname, 'png', blob, icc_src(pname), rgb8, 255, alpha, pname, feats + ['alpha'],
                 'RGBA: colour converted, alpha passed through unchanged (straight)')
        blob = png_bytes(W, H, 2, 8, rgb8, [iccp_chunk(by[pname][6][:79], prof)])
        emit('png_' + pname, 'png', blob, icc_src(pname), rgb8, 255, None, pname, feats, by[pname][5])
    # grey PNGs
    for pname in [p[0] for p in profs if p[3]['space'] == 'GRAY']:
        prof = by[pname][2]
        feats = ['png', 'iCCP', 'grey_image'] + by[pname][4]
        blob = png_bytes(W, H, 0, 8, g8, [iccp_chunk('grey', prof)])
        emit('png_' + pname, 'png', blob, icc_src(pname), g8, 255, None, pname, feats, by[pname][5])
    blob = png_bytes(W, H, 0, 16, g16, [iccp_chunk('grey 16', by['gray_v4_para4'][2])])
    emit('png16_gray_v4_para4', 'png', blob, icc_src('gray_v4_para4'), g16, 65535, None, 'gray_v4_para4',
         ['png', 'iCCP', 'grey_image', '16bit', 'para_4'], '16-bit grey')
    ga = [g8[i] + (alpha[i],) for i in range(W * H)]
    blob = png_bytes(W, H, 4, 8, ga, [iccp_chunk('grey alpha', by['gray_v2_gamma18'][2])])
    emit('pngA_gray_v2_gamma18', 'png', blob, icc_src('gray_v2_gamma18'), g8, 255, alpha, 'gray_v2_gamma18',
         ['png', 'iCCP', 'grey_image', 'alpha', 'curv_gamma'], 'grey + alpha')
    # palette
    pal_cols = sorted(set(rgb8))
    step = max(1, len(pal_cols) // 200)
    pal = pal_cols[::step][:200] + [(255, 255, 255), (0, 0, 0)] + [(v, v, v) for v in range(0, 256, 16)]
    pal = list(dict.fromkeys(pal))[:256]
    idx = []
    for p in rgb8:
        best = min(range(len(pal)), key=lambda k: sum((a - b) ** 2 for a, b in zip(pal[k], p)))
        idx.append(best)
    trns = bytes(255 if k % 7 else 128 for k in range(min(len(pal), 64)))
    pal_alpha = [trns[k] if k < len(trns) else 255 for k in idx]
    blob = png_bytes(W, H, 3, 8, [(k,) for k in idx], [iccp_chunk('palette', by['rgb_lut8_lab'][2])],
                     plte=b''.join(bytes(c) for c in pal), trns=trns)
    emit('pngP_rgb_lut8_lab', 'png', blob, icc_src('rgb_lut8_lab'), [pal[k] for k in idx], 255, pal_alpha,
         'rgb_lut8_lab', ['png', 'iCCP', 'palette', 'tRNS', 'lut8', 'pcs_lab'],
         'palette entries are converted (PLTE + tRNS alpha passed through)')

    # PNG without ICC: sRGB, gAMA, cHRM, cICP
    def chrm(vals):
        return (b'cHRM', struct.pack('>8I', *[int(round(v * 100000)) for v in vals]))

    def gama(g):
        return (b'gAMA', struct.pack('>I', int(round(g * 100000))))

    def cicp(cp, tc):
        return (b'cICP', bytes((cp, tc, 0, 1)))
    ch_srgb = (0.3127, 0.3290, 0.64, 0.33, 0.30, 0.60, 0.15, 0.06)
    ch_2020 = (0.3127, 0.3290, 0.708, 0.292, 0.170, 0.797, 0.131, 0.046)
    ch_pro = (0.3457, 0.3585, 0.7347, 0.2653, 0.1596, 0.8404, 0.0366, 0.0001)
    srgb_src = Source('srgb')
    emit('png_srgb_chunk', 'png', png_bytes(W, H, 2, 8, rgb8, [(b'sRGB', b'\0')]), srgb_src, rgb8, 255, None,
         'sRGB chunk', ['png', 'sRGB'], 'sRGB chunk: the samples are sRGB already, unchanged')
    for g, nm in ((0.45455, 'gama045455'), (1.0, 'gama100000'), (0.55556, 'gama055556')):
        gg = int(round(g * 100000)) / 100000
        emit('png_' + nm, 'png', png_bytes(W, H, 2, 8, rgb8, [gama(g)]), Source('gamma', gamma=gg), rgb8, 255, None,
             'gAMA %d' % int(round(g * 100000)), ['png', 'gAMA'],
             'gAMA alone: sRGB primaries, light = sample^(1/gamma)')
    emit('png_gray_gama045455', 'png', png_bytes(W, H, 0, 8, g8, [gama(0.45455)]), Source('gamma', gamma=0.45455),
         g8, 255, None, 'gAMA 45455', ['png', 'gAMA', 'grey_image'], 'gAMA on a grey image')
    for nm, ch, g in (('chrm_srgb', ch_srgb, 0.45455), ('chrm_2020', ch_2020, 1 / 2.4), ('chrm_prophoto', ch_pro, 1 / 1.8)):
        gg = int(round(g * 100000)) / 100000
        chv = [int(round(v * 100000)) / 100000 for v in ch]
        emit('png_gama_' + nm, 'png', png_bytes(W, H, 2, 8, rgb8, [gama(g), chrm(ch)]),
             Source('gamma_chrm', gamma=gg, chrm=chv), rgb8, 255, None, 'gAMA %d + cHRM %s' %
             (int(round(g * 100000)), nm[5:]), ['png', 'gAMA', 'cHRM'] + (['white_d50'] if nm == 'chrm_prophoto' else []),
             'gAMA + cHRM: primaries and white from cHRM, Bradford from that white to D65')
    for cp, tc, nm, depth in ((1, 13, 'cicp_709_srgb', 8), (12, 13, 'cicp_p3_srgb', 8), (9, 16, 'cicp_2020_pq', 16),
                              (9, 18, 'cicp_2020_hlg', 16), (12, 16, 'cicp_p3d65_pq', 16), (11, 16, 'cicp_dcip3_pq', 16)):
        px = rgb8 if depth == 8 else pattern_hdr(tc, 65535)
        mx = 255 if depth == 8 else 65535
        feats = ['png', 'cICP', {13: 'transfer_srgb', 16: 'pq', 18: 'hlg'}[tc],
                 {1: 'bt709', 9: 'bt2020', 11: 'p3_dci_white', 12: 'p3_d65'}[cp]] + (['16bit'] if depth == 16 else []) + \
            (['tone_curve'] if tc in (16, 18) else [])
        emit('png_' + nm, 'png', png_bytes(W, H, 2, depth, px, [cicp(cp, tc)]), Source('cicp', cp=cp, tc=tc), px, mx,
             None, 'cICP %d/%d/0/1' % (cp, tc), feats,
             {13: 'SDR cICP', 16: 'PQ: 203 cd/m2 = 1.0, then our tone curve', 18: 'HLG at 1000 cd/m2, then our tone curve'}
             [tc])
    # precedence
    emit('png_prec_cicp_over_all', 'png',
         png_bytes(W, H, 2, 8, rgb8, [cicp(12, 13), iccp_chunk('ignored', by['rgb_mab_B_lab'][2]), (b'sRGB', b'\0'),
                                      gama(1.0), chrm(ch_2020)]), Source('cicp', cp=12, tc=13), rgb8, 255, None,
         'cICP 12/13/0/1 (iCCP rgb_mab_B_lab, sRGB, gAMA, cHRM ignored)', ['png', 'cICP', 'iCCP', 'sRGB', 'gAMA', 'cHRM',
                                                                         'precedence'],
         'cICP takes precedence over iCCP, sRGB, gAMA and cHRM')
    emit('png_prec_iccp_over_srgb', 'png',
         png_bytes(W, H, 2, 8, rgb8, [(b'sRGB', b'\0'), iccp_chunk('wins', by['mtx_v4_para4'][2]), gama(1.0)]),
         icc_src('mtx_v4_para4'), rgb8, 255, None, 'mtx_v4_para4 (sRGB and gAMA ignored)',
         ['png', 'iCCP', 'sRGB', 'gAMA', 'precedence'], 'iCCP over sRGB and gAMA (the spec says not to write both)')
    emit('png_prec_srgb_over_gama', 'png',
         png_bytes(W, H, 2, 8, rgb8, [gama(1.0), chrm(ch_2020), (b'sRGB', b'\0')]), srgb_src, rgb8, 255, None,
         'sRGB chunk (gAMA, cHRM ignored)', ['png', 'sRGB', 'gAMA', 'cHRM', 'precedence'], 'sRGB over gAMA and cHRM')
    emit('png_prec_iccp_over_gama_chrm', 'png',
         png_bytes(W, H, 2, 8, rgb8, [gama(1.0), chrm(ch_pro), iccp_chunk('wins', by['rgb_lut16_lab_v2'][2])]),
         icc_src('rgb_lut16_lab_v2'), rgb8, 255, None, 'rgb_lut16_lab_v2 (gAMA, cHRM ignored)',
         ['png', 'iCCP', 'gAMA', 'cHRM', 'precedence', 'lut16'], 'iCCP over gAMA + cHRM')

    # JPEG
    def jpg(name, pname, gray, feats, why, **kw):
        px = g8 if gray else rgb8
        blob, dec = jpeg_with_icc(px, gray, by[pname][2], **kw)
        nseg = blob.count(b'ICC_PROFILE\0')
        emit(name, 'jpg', blob, icc_src(pname), px, 255, None, pname,
             ['jpeg', 'APP2_ICC_PROFILE', 'segments_%d' % nseg] + feats + by[pname][4], why, tol=3, decoded=dec)
    jpg('jpg_mtx_v4_para4', 'mtx_v4_para4', False, [], 'one APP2 segment')
    jpg('jpg_mab_big_lab', 'rgb_mab_big_lab', False, ['multi_segment'], 'a 216 KB profile in 4 full APP2 segments')
    jpg('jpg_lut16_small_chunks', 'rgb_lut16_lab_v2', False, ['multi_segment', 'small_segments'],
        'the profile split into 2000-byte APP2 segments', chunk=2000)
    jpg('jpg_reverse_order', 'rgb_mab_ACMmB_lab', False, ['multi_segment', 'segments_out_of_order'],
        'segments stored last first: reassemble by sequence number (ICC.1:2001-04 B.4)', chunk=1500, order='reverse')
    jpg('jpg_after_dqt', 'mtx_v4_chad', False, ['app2_after_dqt'], 'the APP2 segment after DQT, not right after APP0',
        place='dqt')
    jpg('jpg_gray_para3', 'gray_v4_para3', True, ['grey_image'], 'one-component JPEG with a grey profile')
    jpg('jpg_gray_table256', 'gray_v2_table256', True, ['grey_image'], 'grey JPEG, L* table')

    # WebP lossless
    def webp(name, pname, use_alpha, feats, why):
        blob = webp_with_icc(rgb8, alpha if use_alpha else None, by[pname][2])
        emit(name, 'webp', blob, icc_src(pname), rgb8, 255, alpha if use_alpha else None, pname,
             ['webp', 'VP8X', 'ICCP', 'VP8L'] + feats + by[pname][4], why)
    webp('webp_mtx_v4_mixed', 'mtx_v4_mixed', False, [], 'VP8X ICC flag + ICCP chunk')
    webp('webp_mab_ACMmB_lab', 'rgb_mab_ACMmB_lab', False, [], 'lutAtoBType in WebP')
    webp('webpA_lut16_xyz', 'rgb_lut16_xyz_v2', True, ['alpha'], 'with alpha (VP8X alpha flag, VP8L alpha)')
    webp('webp_mtx_v2_gamma22', 'mtx_v2_gamma22_shared', False, [], 'v2 profile in WebP')
    return cases


PS_WIN = r'''
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName PresentationCore
Add-Type -AssemblyName WindowsBase
$jobs = [IO.File]::ReadAllText('__JOBS__') | ConvertFrom-Json
$dst = New-Object System.Windows.Media.ColorContext -ArgumentList ([Uri]'__DST__')
$res = New-Object System.Collections.ArrayList
foreach ($j in $jobs) {
  $e = [ordered]@{ name = $j.name; ok = $false }
  foreach ($of in @('Rgb48', 'Rgb24', 'Bgr24')) {
    try {
      $bytes = [IO.File]::ReadAllBytes($j.input)
      $fmt = [System.Windows.Media.PixelFormats]::($j.format)
      $src = [System.Windows.Media.Imaging.BitmapSource]::Create([int]$j.n, 1, 96.0, 96.0, $fmt, $null, $bytes, [int]$j.stride)
      $ctx = New-Object System.Windows.Media.ColorContext -ArgumentList ([Uri]$j.profile)
      $ofmt = [System.Windows.Media.PixelFormats]::$of
      $cc = New-Object System.Windows.Media.Imaging.ColorConvertedBitmap -ArgumentList $src, $ctx, $dst, $ofmt
      $bpp = [int]($ofmt.BitsPerPixel / 8)
      $stride = [int]$j.n * $bpp
      $buf = New-Object byte[] ($stride)
      $cc.CopyPixels($buf, $stride, 0)
      [IO.File]::WriteAllBytes($j.output, $buf)
      $e.ok = $true
      $e.outformat = $of
      if ($e.Contains('error')) { $e.Remove('error') }
      break
    } catch {
      $e.error = $_.Exception.Message
      if ($_.Exception.InnerException) { $e.error += ' / ' + $_.Exception.InnerException.Message }
    }
  }
  [void]$res.Add($e)
}
[IO.File]::WriteAllText('__OUT__', (ConvertTo-Json -InputObject $res -Depth 4))
'''


def windows_check(outdir, log=print, keep=False):
    """Convert every profile's patches with Windows' CMM (WIC through WPF's ColorConvertedBitmap) to the Windows sRGB
    profile and record the largest difference from the reference in profiles.json."""
    with open(os.path.join(outdir, 'profiles.json'), encoding='utf-8') as f:
        pj = json.load(f)
    with open(os.path.join(outdir, 'patches.json'), encoding='utf-8') as f:
        patches = {e['profile']: e for e in json.load(f)['profiles']}
    tmp = os.path.join(outdir, '_windows')
    os.makedirs(tmp, exist_ok=True)
    dst = os.path.join(WINCOLOR, 'sRGB Color Space Profile.icm')
    jobs = []
    for e in pj['profiles']:
        pt = patches[e['name']]['patches']
        nch = patches[e['name']]['channels']
        n = len(pt)
        if nch == 3:                                   # WIC refuses 48-bit input for colour conversion
            raw = b''.join(bytes(p['in8']) for p in pt)
            fmt, stride = 'Rgb24', 3 * n
        elif nch == 1:
            raw = b''.join(bytes(p['in8']) for p in pt)
            fmt, stride = 'Gray8', n
        else:
            raw = b''.join(bytes(p['in8']) for p in pt)
            fmt, stride = 'Cmyk32', 4 * n
        inp = os.path.join(tmp, e['name'] + '.in')
        with open(inp, 'wb') as f:
            f.write(raw)
        jobs.append({'name': e['name'], 'input': inp, 'output': os.path.join(tmp, e['name'] + '.out'), 'n': n,
                     'stride': stride, 'format': fmt, 'profile': os.path.abspath(os.path.join(outdir, 'profiles',
                                                                                              e['file']))})
    jpath = os.path.join(tmp, 'jobs.json')
    with open(jpath, 'w', encoding='utf-8') as f:
        json.dump(jobs, f)
    rpath = os.path.join(tmp, 'result.json')
    script = PS_WIN.replace('__JOBS__', jpath.replace("'", "''")).replace('__DST__', dst.replace("'", "''")).replace(
        '__OUT__', rpath.replace("'", "''"))
    enc = base64.b64encode(script.encode('utf-16-le')).decode('ascii')
    r = subprocess.run(['powershell', '-NoProfile', '-NonInteractive', '-EncodedCommand', enc], capture_output=True,
                       text=True)
    if r.returncode != 0 or not os.path.exists(rpath):
        raise RuntimeError('PowerShell failed: ' + (r.stderr or r.stdout)[-2000:])
    with open(rpath, encoding='utf-8-sig') as f:
        res = json.load(f)
    if isinstance(res, dict):
        res = [res]
    res = {x['name']: x for x in res}
    summary = {}
    for e in pj['profiles']:
        x = res.get(e['name'], {'ok': False, 'error': 'not run'})
        if not x.get('ok'):
            e['windows_max_diff'] = None
            e['windows_note'] = 'Windows refused: ' + str(x.get('error', ''))[:300]
            log('%-24s Windows: %s' % (e['name'], e['windows_note']))
            continue
        pt = patches[e['name']]['patches']
        out = open(os.path.join(tmp, e['name'] + '.out'), 'rb').read()
        if x['outformat'] == 'Rgb48':
            vals = [[v / 65535.0 * 255.0 for v in struct.unpack_from('<3H', out, 6 * k)] for k in range(len(pt))]
        elif x['outformat'] == 'Rgb24':
            vals = [[float(v) for v in out[3 * k:3 * k + 3]] for k in range(len(pt))]
        else:
            vals = [[float(out[3 * k + 2]), float(out[3 * k + 1]), float(out[3 * k])] for k in range(len(pt))]
        d1 = max(abs(a - b * 255.0) for p, v in zip(pt, vals) for a, b in zip(v, p['srgb']))
        worst = max(range(len(pt)), key=lambda k: max(abs(a - b * 255.0) for a, b in zip(vals[k], pt[k]['srgb'])))
        per = sorted(max(abs(a - b * 255.0) for a, b in zip(v, p['srgb'])) for p, v in zip(pt, vals))
        core = []
        for p, v in zip(pt, vals):                    # in gamut (nothing clipped) and away from black
            lin = mvec(PCS_TO_SRGB, p['pcs'])
            if min(lin) >= 0.0 and max(lin) <= 1.0 and min(p['srgb']) * 255.0 >= 24.0:
                core.append(max(abs(a - b * 255.0) for a, b in zip(v, p['srgb'])))
        e['windows_max_diff'] = round(d1, 2)
        e['windows_median_diff'] = round(per[len(per) // 2], 2)
        e['windows_max_diff_core'] = round(max(core), 2) if core else None
        e['windows_core_patches'] = len(core)
        e['windows_mean_diff'] = round(sum(abs(a - b * 255.0) for p, v in zip(pt, vals) for a, b in zip(v, p['srgb'])) /
                                       (3 * len(pt)), 3)
        e['windows_output'] = x['outformat']
        e['windows_worst_patch'] = {'in8': pt[worst]['in8'], 'reference': [round(v * 255, 2) for v in pt[worst]['srgb']],
                                    'windows': [round(v, 2) for v in vals[worst]]}
        if 'srgb_simplex' in pt[0]:
            d2 = max(abs(a - b * 255.0) for p, v in zip(pt, vals) for a, b in zip(v, p['srgb_simplex']))
            e['windows_max_diff_simplex'] = round(d2, 2)
        e.pop('windows_note', None)
        log('%-24s Windows max diff %6.2f, median %5.2f, in gamut away from black %s (%d patches)%s' % (
            e['name'], d1, e['windows_median_diff'], e['windows_max_diff_core'], len(core),
            '  (simplex max %.2f)' % e['windows_max_diff_simplex'] if 'windows_max_diff_simplex' in e else ''))
        summary.setdefault(e['kind_label'], []).append((d1, e['windows_median_diff'], e['windows_max_diff_core']))
    pj['windows_summary'] = {
        k: {'profiles': len(v), 'max': round(max(x[0] for x in v), 2),
            'median_of_medians': round(sorted(x[1] for x in v)[len(v) // 2], 2),
            'max_in_gamut_away_from_black': round(max((x[2] for x in v if x[2] is not None), default=0), 2)}
        for k, v in summary.items()}
    pj['windows_method'] = ('WPF ColorConvertedBitmap (WIC IWICColorTransform, the Windows CMM): a one-row bitmap of the '
                            'patches (Rgb24 / Gray8 / Cmyk32: WIC refuses 48-bit input for colour conversion) from a '
                            'ColorContext of the profile file to a ColorContext of %s, read back as the first output '
                            'format WIC accepts (Rgb48, Rgb24, Bgr24); differences in 8-bit levels against "srgb". '
                            '"core" = patches whose reference is in gamut (no channel clipped) and at least 24 levels '
                            'from black.' % dst)
    pj['windows_findings'] = [
        'Mid-tones agree within about 1 level (median 0.5-1 for matrix/TRC, grey and lut16; 1-2 for lutAtoB).',
        'Near black Windows drifts by up to ~10-20 levels, sometimes non-neutral for neutral input (e.g. a v4 grey '
        'profile with the sRGB para curve: 20 -> 12/9/12); a linear-light difference below 0.01 is enough there.',
        'Out of gamut Windows does not clip each channel to 0 exactly: up to ~20 levels where the reference is 0.',
        'Windows ignores the lutAtoBType matrix offsets (e10-e12): without them the reference matches Windows to a '
        'median of 1 level (rgb_mab_MmB_xyz), with them 5.',
        'Windows is closer to simplex (tetrahedral) CLUT interpolation: grid-3 rgb_lut16_lab_v4 max 16 against '
        'simplex, 42 against multilinear.',
        'Lab encodings: Windows fits the legacy reading of lut16 Lab better than the v4 one (mean 0.55 vs 1.06 levels) '
        'and the v4 reading of lutAtoB Lab better than the legacy one (mean 1.6 vs 2.2).',
        'Windows refuses the grey lutAtoBType profile (1 input, 3 outputs): "Bitmap color context is not valid".',
    ]
    with open(os.path.join(outdir, 'profiles.json'), 'w', encoding='utf-8') as f:
        json.dump(pj, f, indent=1)
    if not keep:
        shutil.rmtree(tmp, ignore_errors=True)
    return pj['windows_summary']


def kind_label(m):
    if m['kind'] != 'lut':
        return m['kind'] + ('_v4' if m['version'][0] == 4 else '_v2')
    t = m['a2b0']['t']
    return {'mft1': 'lut8', 'mft2': 'lut16', 'mAB': 'lutAtoB'}[t] + ('_cmyk' if m['space'] == 'CMYK' else '')


def cmd_suite(a):
    outdir = a.outdir
    os.makedirs(outdir, exist_ok=True)
    profs = load_profiles(outdir)
    pj = {'generator': 'tests/icc_make.py', 'profiles': []}
    patches = {'about': 'device values in8/255 -> D50 PCS XYZ (Y of white = 1) -> sRGB; see the docstring of '
                        'tests/icc_make.py', 'profiles': []}
    for k, (name, fn, data, m, feats, why, desc) in enumerate(profs):
        pj['profiles'].append({'name': name, 'file': fn, 'size': len(data), 'version': '%d.%d' % tuple(m['version']),
                               'class': m['cls'], 'space': m['space'], 'pcs': m['pcs'], 'kind_label': kind_label(m),
                               'description': desc, 'why': why, 'features': feats,
                               'tags': m['tags'], 'details': describe(m)})
        patches['profiles'].append(make_patches(m, 1000 + k))
    with open(os.path.join(outdir, 'profiles.json'), 'w', encoding='utf-8') as f:
        json.dump(pj, f, indent=1)
    with open(os.path.join(outdir, 'patches.json'), 'w', encoding='utf-8') as f:
        json.dump(patches, f, separators=(',', ':'))
    print('%d profiles, %d patches' % (len(profs), sum(len(e['patches']) for e in patches['profiles'])))
    cases = build_pictures(outdir, profs)
    feats = sorted({f for c in cases for f in c['features']})
    with open(os.path.join(outdir, 'cases.json'), 'w', encoding='utf-8') as f:
        json.dump({'about': 'pictures and their expected look on an sRGB display (NAME.srgb: u32 w, u32 h, RGBA8 '
                            'straight alpha); tolerance in 8-bit levels per channel', 'features': feats,
                   'cases': cases}, f, indent=1)
    print('%d pictures (%d with a simplex sidecar)' % (len(cases), sum(1 for c in cases if 'alt_sidecar' in c)))
    if not a.no_windows:
        windows_check(outdir)
    return 0


def cmd_windows(a):
    s = windows_check(a.outdir, keep=a.keep)
    for k, v in sorted(s.items()):
        print('%-12s %s' % (k, v))
    return 0


# ================================================================================================ verify
# A second reader and evaluator, written apart from the generator above (it calls none of its functions): it
# parses each profile from its bytes with structural checks, derives the structure profiles.json records, evaluates
# every patch and inverse again, and redoes every picture's sidecar from the picture file itself (its own PNG
# decoder and chunk precedence, JPEG APP2 reassembly by sequence number, RIFF parsing).

class VError(Exception):
    pass


def v_be(b, p, n, signed=False):
    if p < 0 or p + n > len(b):
        raise VError('read past the end (%d+%d of %d)' % (p, n, len(b)))
    return int.from_bytes(b[p:p + n], 'big', signed=signed)


def v_s15(b, p):
    return v_be(b, p, 4, True) / 65536.0


def v_gauss_inverse(m):
    """3x3 inverse by Gauss-Jordan elimination with partial pivoting."""
    a = [list(m[r]) + [1.0 if r == c else 0.0 for c in range(3)] for r in range(3)]
    for c in range(3):
        piv = max(range(c, 3), key=lambda r: abs(a[r][c]))
        a[c], a[piv] = a[piv], a[c]
        d = a[c][c]
        a[c] = [v / d for v in a[c]]
        for r in range(3):
            if r != c:
                f = a[r][c]
                a[r] = [x - f * y for x, y in zip(a[r], a[c])]
    return [row[3:] for row in a]


def v_mm(a, b):
    return [[a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c] for c in range(3)] for r in range(3)]


def v_mv(m, v):
    return [m[r][0] * v[0] + m[r][1] * v[1] + m[r][2] * v[2] for r in range(3)]


def v_white(x, y):
    return [x / y, 1.0, (1 - x - y) / y]


def v_rgb2xyz(prims, white):
    cols = [v_white(*p) for p in prims]
    P = [[cols[c][r] for c in range(3)] for r in range(3)]
    s = v_mv(v_gauss_inverse(P), v_white(*white))
    return [[P[r][c] * s[c] for c in range(3)] for r in range(3)]


def v_cat(src, dst):
    """Linear Bradford: M^-1 diag(dst cone / src cone) M, the M of ICC.1:2022 annex E."""
    M = [[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]]
    cs, cd = v_mv(M, src), v_mv(M, dst)
    scaled = [[M[r][c] * cd[r] / cs[r] for c in range(3)] for r in range(3)]
    return v_mm(v_gauss_inverse(M), scaled)


V_PCSW = [0.9642, 1.0, 0.8249]
V_D65 = v_white(0.3127, 0.3290)
V_SRGB = v_gauss_inverse(v_rgb2xyz(((0.64, 0.33), (0.30, 0.60), (0.15, 0.06)), (0.3127, 0.3290)))
V_PCS2SRGB = v_mm(V_SRGB, v_cat(V_PCSW, V_D65))


def v_oetf_srgb(lin):
    """IEC 61966-2-1 encoding of a clipped linear value."""
    lin = 0.0 if lin < 0 else 1.0 if lin > 1 else lin
    if lin <= 0.0031308:
        return lin * 12.92
    return 1.055 * math.exp(math.log(lin) / 2.4) - 0.055


def v_eotf_srgb(v):
    return v / 12.92 if v <= 0.04045 else math.pow((v + 0.055) / 1.055, 2.4)


def v_lab2xyz(L, a, b):
    eps, kap = 216.0 / 24389.0, 24389.0 / 27.0       # CIE: (6/29)^3 and (29/3)^3
    fy = (L + 16.0) / 116.0
    fx = a / 500.0 + fy
    fz = fy - b / 200.0
    xr = fx ** 3 if fx ** 3 > eps else (116.0 * fx - 16.0) / kap
    yr = fy ** 3 if L > kap * eps else L / kap
    zr = fz ** 3 if fz ** 3 > eps else (116.0 * fz - 16.0) / kap
    return [xr * V_PCSW[0], yr * V_PCSW[1], zr * V_PCSW[2]]


def v_to_srgb(xyz):
    return [v_oetf_srgb(c) for c in v_mv(V_PCS2SRGB, xyz)]


class VCurve:
    """A curv or para element, read and evaluated on its own."""

    def __init__(self, b, p, end):
        if b[p + 4:p + 8] != bytes(4):
            raise VError('curve reserved bytes not 0')
        sig = b[p:p + 4]
        if sig == b'curv':
            self.kind = 'curv'
            self.n = v_be(b, p + 8, 4)
            if self.n == 1:
                self.gamma = v_be(b, p + 12, 2) / 256.0
                self.size = 14
            else:
                self.size = 12 + 2 * self.n
                self.pts = [v_be(b, p + 12 + 2 * k, 2) / 65535.0 for k in range(self.n)]
        elif sig == b'para':
            self.kind = 'para'
            self.ft = v_be(b, p + 8, 2)
            if self.ft > 4:
                raise VError('para function type %d' % self.ft)
            if v_be(b, p + 10, 2):
                raise VError('para reserved bytes not 0')
            cnt = (1, 3, 4, 5, 7)[self.ft]
            self.size = 12 + 4 * cnt
            self.prm = [v_s15(b, p + 12 + 4 * k) for k in range(cnt)]
        else:
            raise VError('expected curv or para, found %r' % sig)
        if p + self.size > end:
            raise VError('curve runs past its element')

    def desc(self):
        if self.kind == 'curv':
            return {'type': 'curv', 'gamma': self.gamma} if self.n == 1 else {'type': 'curv', 'entries': self.n}
        return {'type': 'para', 'function': self.ft, 'params': self.prm}

    def __call__(self, x):
        x = 0.0 if x < 0 else 1.0 if x > 1 else x
        if self.kind == 'curv':
            if self.n == 0:
                return x
            if self.n == 1:
                return math.pow(x, self.gamma) if x > 0 else 0.0
            seg = x * (self.n - 1)
            k = min(int(seg), self.n - 2)
            t = seg - k
            return self.pts[k] * (1 - t) + self.pts[k + 1] * t
        P = self.prm
        g = P[0]

        def pw(v):
            return math.pow(v, g) if v > 0 else 0.0
        ft = self.ft
        if ft == 0:
            y = pw(x)
        elif ft in (1, 2):
            base = P[1] * x + P[2]
            low = 0.0 if ft == 1 else P[3]
            y = (pw(base) + (P[3] if ft == 2 else 0.0)) if x >= -P[2] / P[1] else low
        elif ft == 3:
            y = pw(P[1] * x + P[2]) if x >= P[4] else P[3] * x
        else:
            y = pw(P[1] * x + P[2]) + P[5] if x >= P[4] else P[3] * x + P[6]
        return 0.0 if y < 0 else 1.0 if y > 1 else y

    def inverse(self, y):
        """ICC.1:2022 F.1. Tables are inverted segment by segment; gamma in closed form; para by bisection."""
        a, b = self(0.0), self(1.0)
        lo, hi = min(a, b), max(a, b)
        y = lo if y < lo else hi if y > hi else y
        if self.kind == 'curv' and self.n == 1:
            return math.pow(y, 1.0 / self.gamma) if y > 0 else 0.0
        if self.kind == 'curv' and self.n == 0:
            return y
        if self.kind == 'curv':
            p = self.pts
            n = len(p)
            up = p[-1] >= p[0]
            q = p if up else [-v for v in p]
            yy = y if up else -y
            if yy >= q[-1]:                              # reaches the end value: lowest such x
                k = next(k for k in range(n) if q[k] >= q[-1])
                if k == 0:
                    return 0.0
                return (k - 1 + (q[-1] - q[k - 1]) / (q[k] - q[k - 1])) / (n - 1)
            k = max(k for k in range(n) if q[k] <= yy)   # highest x with f(x) <= y
            return (k + (yy - q[k]) / (q[k + 1] - q[k])) / (n - 1)
        up = b >= a
        end = b
        f = self if up else (lambda x: -self(x))
        yy, end = (y, end) if up else (-y, -end)
        lo_x, hi_x = 0.0, 1.0
        if yy >= end:
            for _ in range(80):
                mid = 0.5 * (lo_x + hi_x)
                if f(mid) >= end:
                    hi_x = mid
                else:
                    lo_x = mid
            return hi_x
        for _ in range(80):
            mid = 0.5 * (lo_x + hi_x)
            if f(mid) <= yy:
                lo_x = mid
            else:
                hi_x = mid
        return lo_x


def v_curves(b, p, n, end):
    out = []
    for _ in range(n):
        c = VCurve(b, p, end)
        out.append(c)
        p += (c.size + 3) // 4 * 4
    return out, p


def v_clut_lookup(grid, vals, nout, x, method):
    """Multilinear (recursive along each input) or Kuhn-simplex interpolation."""
    n = len(grid)
    strides = []
    s = nout
    for g in reversed(grid):
        strides.insert(0, s)
        s *= g
    cells, fr = [], []
    for d in range(n):
        pos = (0.0 if x[d] < 0 else 1.0 if x[d] > 1 else x[d]) * (grid[d] - 1)
        c = min(int(pos), grid[d] - 2)
        cells.append(c)
        fr.append(pos - c)
    base = sum(c * st for c, st in zip(cells, strides))
    if method == 'nlin':
        def rec(d, off):
            if d == n:
                return vals[off:off + nout]
            lo = rec(d + 1, off)
            hi = rec(d + 1, off + strides[d])
            return [l_ + (h_ - l_) * fr[d] for l_, h_ in zip(lo, hi)]
        return rec(0, base)
    order = sorted(range(n), key=lambda d: fr[d], reverse=True)
    acc = list(vals[base:base + nout])
    prev = acc[:]
    off = base
    for d in order:
        off += strides[d]
        cur = vals[off:off + nout]
        acc = [a + (c - p) * fr[d] for a, c, p in zip(acc, cur, prev)]
        prev = cur
    return acc


class VLut:
    """lut8, lut16 or lutAtoBType A2B0, with the structural rules of ICC.1:2022 10.10-10.12."""

    def __init__(self, b, off, size):
        end = off + size
        self.sig = b[off:off + 4].decode('latin-1')
        if b[off + 4:off + 8] != bytes(4):
            raise VError('%s reserved bytes' % self.sig)
        self.i, self.o = b[off + 8], b[off + 9]
        if self.sig in ('mft1', 'mft2'):
            g = b[off + 10]
            if b[off + 11]:
                raise VError('lut padding byte')
            self.mat = [v_s15(b, off + 12 + 4 * k) for k in range(9)]
            if self.mat != [1.0, 0, 0, 0, 1.0, 0, 0, 0, 1.0]:
                raise VError('matrix not identity for device input')
            if g < 2:
                raise VError('grid %d' % g)
            self.grid = [g] * self.i
            if self.sig == 'mft1':
                w, p, n, m = 1, off + 48, 256, 256
            else:
                w, p = 2, off + 52
                n, m = v_be(b, off + 48, 2), v_be(b, off + 50, 2)
                if not (2 <= n <= 4096 and 2 <= m <= 4096):
                    raise VError('lut16 table entries %d/%d' % (n, m))
            top = 255.0 if w == 1 else 65535.0
            need = w * (n * self.i + g ** self.i * self.o + m * self.o)
            if p + need > end:
                raise VError('%s data past the tag (%d > %d)' % (self.sig, p + need - off, size))

            def rd(cnt):
                nonlocal p
                v = [v_be(b, p + w * k, w) / top for k in range(cnt)]
                p += w * cnt
                return v
            self.tin = [rd(n) for _ in range(self.i)]
            self.cl = rd(g ** self.i * self.o)
            self.tout = [rd(m) for _ in range(self.o)]
            self.nin, self.nout_e = n, m
            return
        if self.sig != 'mAB ':
            raise VError('A2B0 type %r' % self.sig)
        if b[off + 10:off + 12] != bytes(2):
            raise VError('mAB padding')
        offs = {k: v_be(b, off + 12 + 4 * j, 4) for j, k in enumerate(('B', 'mat', 'M', 'clut', 'A'))}
        self.offs = offs
        for k, v in offs.items():
            if v and (v % 4 or v >= size):
                raise VError('mAB offset %s = %d' % (k, v))
        present = frozenset(k for k, v in offs.items() if v)
        allowed = [frozenset(s) for s in (('B',), ('M', 'mat', 'B'), ('A', 'clut', 'B'), ('A', 'clut', 'M', 'mat', 'B'))]
        if present not in allowed:
            raise VError('mAB elements %s not a permitted combination' % sorted(present))
        if self.i != self.o and 'clut' not in present:
            raise VError('mAB: inputs != outputs without a CLUT')
        if 'mat' in present and self.o != 3:
            raise VError('matrix needs three outputs')
        self.B = v_curves(b, off + offs['B'], self.o, end)[0]
        self.M = v_curves(b, off + offs['M'], self.o, end)[0] if offs['M'] else None
        self.A = v_curves(b, off + offs['A'], self.i, end)[0] if offs['A'] else None
        self.matrix = [v_s15(b, off + offs['mat'] + 4 * k) for k in range(12)] if offs['mat'] else None
        self.grid = None
        if offs['clut']:
            p = off + offs['clut']
            self.grid = list(b[p:p + self.i])
            if any(b[p + self.i:p + 16]):
                raise VError('unused CLUT grid entries not 0')
            if min(self.grid) < 2:
                raise VError('CLUT grid %s' % self.grid)
            self.prec = b[p + 16]
            if self.prec not in (1, 2) or any(b[p + 17:p + 20]):
                raise VError('CLUT precision %d / padding' % self.prec)
            cnt = self.o
            for gg in self.grid:
                cnt *= gg
            if p + 20 + cnt * self.prec > end:
                raise VError('CLUT past the tag')
            top = 255.0 if self.prec == 1 else 65535.0
            self.cl = [v_be(b, p + 20 + self.prec * k, self.prec) / top for k in range(cnt)]

    def describe(self):
        d = {'type': self.sig, 'inputs': self.i, 'outputs': self.o}
        if self.sig in ('mft1', 'mft2'):
            d['grid'] = self.grid
            d['in_entries'], d['out_entries'] = self.nin, self.nout_e
            d['matrix'] = self.mat
            return d
        d['elements'] = [k for k, ok in (('A', self.A), ('clut', self.grid), ('M', self.M), ('mat', self.matrix),
                                         ('B', self.B)) if ok]
        for k, cs in (('A', self.A), ('M', self.M), ('B', self.B)):
            if cs:
                d[k] = [c.desc() for c in cs]
        if self.grid:
            d['grid'], d['precision'] = self.grid, self.prec
        if self.matrix:
            d['matrix'] = self.matrix
        groups = {}
        for k in ('B', 'mat', 'M', 'clut', 'A'):
            if self.offs[k]:
                groups.setdefault(self.offs[k], []).append(k)
        d['storage_order'] = [groups[o] for o in sorted(groups)]
        return d

    def run(self, dev, method):
        if self.sig in ('mft1', 'mft2'):
            def t1(tab, x):
                n = len(tab)
                pos = (0.0 if x < 0 else 1.0 if x > 1 else x) * (n - 1)
                k = min(int(pos), n - 2)
                return tab[k] + (tab[k + 1] - tab[k]) * (pos - k)
            x = [t1(self.tin[c], dev[c]) for c in range(self.i)]
            y = v_clut_lookup(self.grid, self.cl, self.o, x, method)
            return [t1(self.tout[k], y[k]) for k in range(self.o)]
        x = [min(1.0, max(0.0, v)) for v in dev]
        if self.A:
            x = [c(v) for c, v in zip(self.A, x)]
        if self.grid:
            x = v_clut_lookup(self.grid, self.cl, self.o, x, method)
        if self.M:
            x = [c(v) for c, v in zip(self.M, x)]
        if self.matrix:
            e = self.matrix
            x = [min(1.0, max(0.0, sum(e[3 * r + c] * x[c] for c in range(3)) + e[9 + r])) for r in range(3)]
        return [c(v) for c, v in zip(self.B, x)]


class VProfile:
    def __init__(self, data, ours, name):
        self.name = name
        b = self.b = data
        self.notes = []
        if len(b) < 132:
            raise VError('shorter than a header and tag count')
        if v_be(b, 0, 4) != len(b):
            raise VError('header size %d, file %d' % (v_be(b, 0, 4), len(b)))
        if b[36:40] != b'acsp':
            raise VError('no acsp signature')
        self.major, self.minor = b[8], b[9] >> 4
        if self.major not in (2, 4):
            raise VError('version %d' % self.major)
        self.cls, self.space, self.pcs = (b[12:16].decode('latin-1'), b[16:20].decode('latin-1'),
                                          b[20:24].decode('latin-1'))
        if self.pcs not in ('XYZ ', 'Lab '):
            raise VError('PCS %r' % self.pcs)
        if v_be(b, 64, 4) > 3:
            raise VError('rendering intent')
        if ours:
            if len(b) % 4:
                raise VError('size not a multiple of 4')
            if [v_be(b, 68 + 4 * k, 4, True) for k in range(3)] != [63190, 65536, 54061]:
                raise VError('PCS illuminant is not the D50 encoding')
            if any(b[100:128]):
                raise VError('reserved header bytes')
        if self.major == 4 and any(b[84:100]):
            z = bytearray(b)
            z[44:48] = bytes(4)
            z[64:68] = bytes(4)
            z[84:100] = bytes(16)
            if hashlib.md5(bytes(z)).digest() != b[84:100]:
                raise VError('profile ID is not the MD5 of the profile')
            self.notes.append('profile ID checked')
        n = v_be(b, 128, 4)
        if 132 + 12 * n > len(b):
            raise VError('tag table past the end')
        self.tags = {}
        spans = []
        for k in range(n):
            sig = b[132 + 12 * k:136 + 12 * k].decode('latin-1')
            off, ln = v_be(b, 136 + 12 * k, 4), v_be(b, 140 + 12 * k, 4)
            if sig in self.tags:
                raise VError('tag %s twice' % sig)
            if off < 132 + 12 * n or off + ln > len(b):
                raise VError('tag %s at %d+%d outside the data' % (sig, off, ln))
            if ours and off % 4:
                raise VError('tag %s not 4-byte aligned' % sig)
            self.tags[sig] = (off, ln)
            spans.append((off, ln, sig))
        spans = sorted(set((o, ln) for o, ln, s in spans))
        for (o1, l1), (o2, l2) in zip(spans, spans[1:]):
            if o1 + l1 > o2:
                raise VError('tag data overlap at %d' % o2)
            if ours and o2 - (o1 + l1) > 3:
                raise VError('gap of %d bytes between tags' % (o2 - o1 - l1))
        if ours and spans[0][0] - (132 + 12 * n) > 3:
            raise VError('gap after the tag table')
        for req in ('desc', 'cprt', 'wtpt'):
            if req not in self.tags:
                raise VError('required tag %s missing' % req)
        if ours:
            want = 'mluc' if self.major == 4 else 'desc'
            if self.ttype('desc') != want:
                raise VError('desc of type %s in a v%d profile' % (self.ttype('desc'), self.major))
            if self.ttype('cprt') != ('mluc' if self.major == 4 else 'text'):
                raise VError('cprt type')
            if self.major == 2 and any(self.ttype(s) in ('para', 'mAB ', 'mluc', 'mBA ') for s in self.tags):
                raise VError('a version 4 tag type in a version 2 profile')
        self.nch = {'RGB ': 3, 'GRAY': 1, 'CMYK': 4}.get(self.space)
        if self.nch is None:
            raise VError('colour space %r' % self.space)
        if 'A2B0' in self.tags:
            self.kind = 'lut'
            off, ln = self.tags['A2B0']
            self.lut = VLut(b, off, ln)
            if self.lut.i != self.nch or self.lut.o != 3:
                raise VError('A2B0 has %d inputs, %d outputs' % (self.lut.i, self.lut.o))
            if self.lut.sig == 'mft1' and self.pcs == 'XYZ ':
                raise VError('lut8 with an XYZ PCS (no 8-bit XYZ encoding)')
            if self.lut.sig == 'mAB ' and self.major < 4:
                raise VError('lutAtoBType in a version 2 profile')
        elif 'rXYZ' in self.tags:
            if self.space != 'RGB ' or self.pcs != 'XYZ ':
                raise VError('matrix/TRC needs RGB and PCSXYZ')
            self.kind = 'matrix'
            self.cols = []
            for s in ('rXYZ', 'gXYZ', 'bXYZ'):
                off, ln = self.tags[s]
                if self.ttype(s) != 'XYZ ' or ln < 20:
                    raise VError('%s not an XYZType' % s)
                self.cols.append([v_s15(b, off + 8 + 4 * k) for k in range(3)])
            self.trc = [VCurve(b, self.tags[s][0], sum(self.tags[s])) for s in ('rTRC', 'gTRC', 'bTRC')]
        elif 'kTRC' in self.tags:
            self.kind = 'gray'
            self.trc = [VCurve(b, self.tags['kTRC'][0], sum(self.tags['kTRC']))]
        else:
            raise VError('no transform tags')

    def ttype(self, sig):
        o = self.tags[sig][0]
        return self.b[o:o + 4].decode('latin-1')

    def describe(self):
        if self.kind == 'matrix':
            return {'kind': 'matrix', 'colorants': self.cols, 'trc': [c.desc() for c in self.trc],
                    'shared_trc': self.tags['rTRC'][0] == self.tags['gTRC'][0] == self.tags['bTRC'][0]}
        if self.kind == 'gray':
            return {'kind': 'gray', 'trc': [self.trc[0].desc()]}
        d = {'kind': 'lut'}
        d.update(self.lut.describe())
        d['type'] = d['type'].strip()
        return d

    def pcs_of(self, dev, method='nlin'):
        if self.kind == 'matrix':
            lin = [c(v) for c, v in zip(self.trc, dev)]
            return [sum(self.cols[c][r] * lin[c] for c in range(3)) for r in range(3)], None
        if self.kind == 'gray':
            y = self.trc[0](dev[0])
            return [V_PCSW[0] * y, y, V_PCSW[2] * y], None
        v = self.lut.run(dev, method)
        if self.pcs == 'XYZ ':
            return [c * (65535.0 / 32768.0) for c in v], None
        if self.lut.sig == 'mft2':                      # legacy 16-bit Lab: 0xFF00 = 100 or 127
            V = [c * 65535.0 for c in v]
            lab = [V[0] * 100.0 / 65280.0, V[1] / 256.0 - 128.0, V[2] / 256.0 - 128.0]
        else:
            lab = [v[0] * 100.0, v[1] * 255.0 - 128.0, v[2] * 255.0 - 128.0]
        return v_lab2xyz(*lab), lab

    def inverse(self, xyz):
        if self.kind == 'gray':
            return [self.trc[0].inverse(min(1.0, max(0.0, xyz[1])))]
        M = [[self.cols[c][r] for c in range(3)] for r in range(3)]
        lin = v_mv(v_gauss_inverse(M), xyz)
        return [c.inverse(min(1.0, max(0.0, v))) for c, v in zip(self.trc, lin)]


def v_same(a, b, tol=1e-9, path=''):
    """Compare two JSON-like structures, floats within tol; returns a list of differences."""
    if isinstance(a, dict) and isinstance(b, dict):
        out = []
        for k in sorted(set(a) | set(b)):
            if k not in a or k not in b:
                out.append('%s.%s only on one side' % (path, k))
            else:
                out += v_same(a[k], b[k], tol, path + '.' + str(k))
        return out
    if isinstance(a, (list, tuple)) and isinstance(b, (list, tuple)):
        if len(a) != len(b):
            return ['%s: length %d vs %d' % (path, len(a), len(b))]
        out = []
        for k, (x, y) in enumerate(zip(a, b)):
            out += v_same(x, y, tol, '%s[%d]' % (path, k))
        return out
    if isinstance(a, bool) or isinstance(b, bool) or isinstance(a, str) or isinstance(b, str):
        return [] if a == b else ['%s: %r vs %r' % (path, a, b)]
    if isinstance(a, (int, float)) and isinstance(b, (int, float)):
        return [] if abs(a - b) <= tol else ['%s: %r vs %r' % (path, a, b)]
    return [] if a == b else ['%s: %r vs %r' % (path, a, b)]


def v_round8(v):
    return min(255, max(0, int(math.floor(v * 255.0 + 0.5))))


# --- non-ICC sources (verify's own versions)

def v_pq(e):
    m1, m2, c1, c2, c3 = 0.1593017578125, 78.84375, 0.8359375, 18.8515625, 18.6875
    e = 0.0 if e < 0 else 1.0 if e > 1 else e
    p = math.pow(e, 1.0 / m2)
    num = p - c1
    return 10000.0 * math.pow(num / (c2 - c3 * p), 1.0 / m1) if num > 0 else 0.0


def v_hlg(sig):
    a, b, c = 0.17883277, 0.28466892, 0.55991073
    lin = [(s * s / 3.0 if s <= 0.5 else (math.exp((s - c) / a) + b) / 12.0) for s in sig]
    ys = 0.2627 * lin[0] + 0.6780 * lin[1] + 0.0593 * lin[2]
    return [0.0] * 3 if ys <= 0 else [1000.0 * math.pow(ys, 0.2) * v for v in lin]


def v_tone(x, peak):
    k = 0.75
    if x <= k:
        return x
    t = (x - k) / (1 - k)
    T = (peak - k) / (1 - k)
    return k + (1 - k) * (t + t * t / (T * T)) / (1 + t)


V_CICP = {1: (((0.64, 0.33), (0.30, 0.60), (0.15, 0.06)), (0.3127, 0.3290)),
          9: (((0.708, 0.292), (0.170, 0.797), (0.131, 0.046)), (0.3127, 0.3290)),
          11: (((0.680, 0.320), (0.265, 0.690), (0.150, 0.060)), (0.314, 0.351)),
          12: (((0.680, 0.320), (0.265, 0.690), (0.150, 0.060)), (0.3127, 0.3290))}


def v_to_srgb_matrix(prims, white):
    return v_mm(V_SRGB, v_mm(v_cat(v_white(*white), V_D65), v_rgb2xyz(prims, white)))


class VSource:
    def __init__(self, how, prof=None, **kw):
        self.how, self.prof, self.kw = how, prof, kw
        if how == 'cicp':
            self.M = v_to_srgb_matrix(*V_CICP[kw['cp']])
        if how == 'chrm':
            c = kw['chrm']
            self.M = v_to_srgb_matrix(((c[2], c[3]), (c[4], c[5]), (c[6], c[7])), (c[0], c[1]))
        self.memo = {}

    def rgb(self, s, method):
        key = (s, method)
        if key not in self.memo:
            self.memo[key] = self._rgb(list(s), method)
        return self.memo[key]

    def _rgb(self, s, method):
        h = self.how
        if h == 'icc':
            if self.prof.nch == 1:
                s = s[:1]
            return v_to_srgb(self.prof.pcs_of(s, method)[0])
        if len(s) == 1:
            s = s * 3
        if h == 'srgb':
            return s
        if h == 'gamma':
            return [v_oetf_srgb(math.pow(v, 1.0 / self.kw['g'])) for v in s]
        if h == 'chrm':
            return [v_oetf_srgb(v) for v in v_mv(self.M, [math.pow(v, 1.0 / self.kw['g']) for v in s])]
        tc = self.kw['tc']
        if tc == 13:
            return [v_oetf_srgb(v) for v in v_mv(self.M, [v_eotf_srgb(v) for v in s])]
        if tc == 16:
            lin, peak = [v_pq(v) / 203.0 for v in s], 10000.0 / 203.0
        elif tc == 18:
            lin, peak = [v / 203.0 for v in v_hlg(s)], 1000.0 / 203.0
        else:
            raise VError('transfer characteristics %d' % tc)
        return [v_oetf_srgb(v_tone(v, peak)) for v in v_mv(self.M, lin)]


# --- picture readers

def v_png(data):
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise VError('not a PNG')
    p = 8
    chunks = []
    while p < len(data):
        ln = v_be(data, p, 4)
        t = data[p + 4:p + 8]
        body = data[p + 8:p + 8 + ln]
        if v_be(data, p + 8 + ln, 4) != zlib.crc32(t + body) & 0xFFFFFFFF:
            raise VError('CRC of %r' % t)
        chunks.append((t.decode('latin-1'), body))
        p += 12 + ln
    names = [c[0] for c in chunks]
    if names[0] != 'IHDR' or names[-1] != 'IEND':
        raise VError('IHDR/IEND')
    first_data = min(names.index(n) for n in ('PLTE', 'IDAT') if n in names)
    for n in ('cICP', 'iCCP', 'sRGB', 'gAMA', 'cHRM'):
        if n in names and names.index(n) > first_data:
            raise VError('%s after PLTE/IDAT' % n)
    ih = chunks[0][1]
    w, h, depth, ct = v_be(ih, 0, 4), v_be(ih, 4, 4), ih[8], ih[9]
    if ih[12]:
        raise VError('interlaced')
    nch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ct]
    bpp = max(1, nch * depth // 8)
    raw = zlib.decompress(b''.join(b for n, b in chunks if n == 'IDAT'))
    stride = w * nch * depth // 8
    rows, prev, p = [], bytearray(stride), 0
    for _ in range(h):
        ft = raw[p]
        cur = bytearray(raw[p + 1:p + 1 + stride])
        p += 1 + stride
        for i in range(stride):
            left = cur[i - bpp] if i >= bpp else 0
            up = prev[i]
            ul = prev[i - bpp] if i >= bpp else 0
            if ft == 1:
                cur[i] = (cur[i] + left) & 255
            elif ft == 2:
                cur[i] = (cur[i] + up) & 255
            elif ft == 3:
                cur[i] = (cur[i] + (left + up) // 2) & 255
            elif ft == 4:
                est = left + up - ul
                da, db, dc = abs(est - left), abs(est - up), abs(est - ul)
                cur[i] = (cur[i] + (left if da <= db and da <= dc else up if db <= dc else ul)) & 255
            elif ft != 0:
                raise VError('filter %d' % ft)
        rows.append(bytes(cur))
        prev = cur
    smax = (1 << depth) - 1
    info = {c[0]: c[1] for c in chunks if c[0] in ('cICP', 'iCCP', 'sRGB', 'gAMA', 'cHRM', 'PLTE', 'tRNS')}
    pix, alpha = [], []
    for r in rows:
        for x in range(w):
            if depth == 16:
                s = [v_be(r, 2 * (x * nch + k), 2) for k in range(nch)]
            else:
                s = [r[x * nch + k] for k in range(nch)]
            if ct == 3:
                pal = info['PLTE']
                tr = info.get('tRNS', b'')
                k = s[0]
                pix.append(tuple(pal[3 * k + j] / 255.0 for j in range(3)))
                alpha.append(tr[k] if k < len(tr) else 255)
                continue
            col = s[:3] if ct in (2, 6) else s[:1]
            pix.append(tuple(v / smax for v in col))
            if ct in (4, 6):
                a = s[-1]
                alpha.append(a if depth == 8 else v_round8(a / 65535.0))
            else:
                alpha.append(255)
    return w, h, pix, alpha, info


def v_png_source(info, profs_by_bytes, nch):
    """The PNG third edition's order: cICP, iCCP, sRGB, then gAMA (+ cHRM)."""
    if 'cICP' in info:
        cp, tc, mc, fr = info['cICP']
        if mc != 0 or fr != 1:
            raise VError('cICP matrix %d / range %d' % (mc, fr))
        return VSource('cicp', cp=cp, tc=tc), 'cICP %d/%d/%d/%d' % (cp, tc, mc, fr)
    if 'iCCP' in info:
        body = info['iCCP']
        z = body.index(b'\0')
        if not 1 <= z <= 79 or body[z + 1] != 0:
            raise VError('iCCP name/method')
        prof = zlib.decompress(body[z + 2:])
        name = profs_by_bytes.get(prof)
        if name is None:
            raise VError('iCCP profile is not one of profiles\\')
        return 'icc', name
    if 'sRGB' in info:
        return VSource('srgb'), 'sRGB chunk'
    if 'gAMA' in info:
        g = v_be(info['gAMA'], 0, 4) / 100000.0
        if 'cHRM' in info:
            c = [v_be(info['cHRM'], 4 * k, 4) / 100000.0 for k in range(8)]
            return VSource('chrm', g=g, chrm=c), 'gAMA %d + cHRM' % v_be(info['gAMA'], 0, 4)
        return VSource('gamma', g=g), 'gAMA %d' % v_be(info['gAMA'], 0, 4)
    raise VError('no colour information')


def v_jpeg(data, profs_by_bytes):
    pos = 2
    segs = []
    while True:
        if data[pos] != 0xFF:
            raise VError('marker expected')
        m = data[pos + 1]
        if m == 0xDA:
            break
        ln = v_be(data, pos + 2, 2)
        body = data[pos + 4:pos + 2 + ln]
        if m == 0xE2 and body[:12] == b'ICC_PROFILE\0':
            segs.append((body[12], body[13], body[14:]))
        pos += 2 + ln
    if not segs:
        raise VError('no ICC_PROFILE segment')
    count = segs[0][1]
    if any(s[1] != count for s in segs) or sorted(s[0] for s in segs) != list(range(1, count + 1)):
        raise VError('ICC_PROFILE sequence numbers / counts')
    if max(len(s[2]) + 16 for s in segs) > 65535:
        raise VError('APP2 segment too long')
    prof = b''.join(s[2] for s in sorted(segs))
    name = profs_by_bytes.get(prof)
    if name is None:
        raise VError('reassembled profile is not one of profiles\\')
    fr, info = jpeg_enc.decode_coefficients(data)
    ct = [[(1 / math.sqrt(2) if u == 0 else 1.0) * math.cos((2 * x + 1) * u * math.pi / 16) for u in range(8)]
          for x in range(8)]
    planes = []
    for c in fr.comps:                                   # T.81 A.3.3 IDCT, summed directly per sample
        q = info['qts'][c.tq]
        pl = []
        for y in range(fr.h):
            for x in range(fr.w):
                blk = c.blocks[(y // 8) * c.gw + x // 8]
                cy, cx = ct[y % 8], ct[x % 8]
                acc = 0.0
                for k in range(64):
                    if blk[k]:
                        acc += cx[k & 7] * cy[k >> 3] * blk[k] * q[k]
                pl.append(min(255, max(0, int(math.floor(acc / 4 + 128 + 0.5)))))
        planes.append(pl)
    if len(planes) == 1:
        pix = [(v / 255.0,) for v in planes[0]]
    else:
        pix = []
        for Y, cb, cr in zip(*planes):
            r = Y + 1.402 * (cr - 128)
            g = Y - (0.114 * 1.772 * (cb - 128) + 0.299 * 1.402 * (cr - 128)) / 0.587
            b = Y + 1.772 * (cb - 128)
            pix.append(tuple(min(255, max(0, int(math.floor(v + 0.5)))) / 255.0 for v in (r, g, b)))
    order = [s[0] for s in segs]
    return fr.w, fr.h, pix, [255] * len(pix), name, order


def v_webp(data, profs_by_bytes):
    if data[:4] != b'RIFF' or data[8:12] != b'WEBP' or int.from_bytes(data[4:8], 'little') != len(data) - 8:
        raise VError('RIFF header')
    p, chunks = 12, []
    while p < len(data):
        ln = int.from_bytes(data[p + 4:p + 8], 'little')
        chunks.append((data[p:p + 4], data[p + 8:p + 8 + ln]))
        p += 8 + ln + (ln & 1)
    names = [c[0] for c in chunks]
    if names[0] != b'VP8X' or names[1] != b'ICCP' or names[2] not in (b'VP8L', b'VP8 ', b'ALPH'):
        raise VError('chunk order %s' % names)
    flags = chunks[0][1][0]
    if not flags & 0x20:
        raise VError('VP8X ICC flag not set')
    name = profs_by_bytes.get(chunks[1][1])
    if name is None:
        raise VError('ICCP profile is not one of profiles\\')
    w, h, argb = webp_enc.vp8l_decode(chunks[2][1])
    vw, vh = int.from_bytes(chunks[0][1][4:7], 'little') + 1, int.from_bytes(chunks[0][1][7:10], 'little') + 1
    if (vw, vh) != (w, h):
        raise VError('VP8X canvas %dx%d, VP8L %dx%d' % (vw, vh, w, h))
    pix = [(((v >> 16) & 255) / 255.0, ((v >> 8) & 255) / 255.0, (v & 255) / 255.0) for v in argb]
    alpha = [v >> 24 for v in argb]
    if any(a != 255 for a in alpha) and not flags & 0x10:
        raise VError('alpha without the VP8X alpha flag')
    return w, h, pix, alpha, name


def cmd_verify(a):
    outdir = a.outdir
    with open(os.path.join(outdir, 'profiles.json'), encoding='utf-8') as f:
        pj = json.load(f)
    with open(os.path.join(outdir, 'patches.json'), encoding='utf-8') as f:
        patches = {e['profile']: e for e in json.load(f)['profiles']}
    with open(os.path.join(outdir, 'cases.json'), encoding='utf-8') as f:
        cases = json.load(f)['cases']
    bad = []
    vprofs, by_bytes = {}, {}
    worst = {'pcs': 0.0, 'srgb': 0.0, 'inverse': 0.0}
    npatch = ninv = 0
    for e in pj['profiles']:
        name = e['name']
        data = open(os.path.join(outdir, 'profiles', e['file']), 'rb').read()
        ours = 'windows' not in e['features']
        try:
            vp = VProfile(data, ours, name)
        except (VError, IndexError, struct.error, ValueError) as ex:
            bad.append('%s: %s' % (name, ex))
            continue
        vprofs[name] = vp
        by_bytes[data] = name
        if e['version'] != '%d.%d' % (vp.major, vp.minor) or e['class'] != vp.cls or e['space'] != vp.space or \
                e['pcs'] != vp.pcs:
            bad.append('%s: header differs from profiles.json' % name)
        if e['tags'] != {s: vp.ttype(s) for s in vp.tags}:
            bad.append('%s: tag list differs from profiles.json' % name)
        diffs = v_same(vp.describe(), e['details'], 1e-9)
        if diffs:
            bad.append('%s: details differ: %s' % (name, '; '.join(diffs[:4])))
        pe = patches.get(name)
        if pe is None or not 50 <= len(pe['patches']) <= 200:
            bad.append('%s: patch count' % name)
            continue
        ins = [tuple(p['in8']) for p in pe['patches']]
        corners = set(itertools.product((0, 255), repeat=vp.nch))
        if not corners <= set(ins) or len(set(ins)) != len(ins):
            bad.append('%s: corners missing or duplicate patches' % name)
        for p in pe['patches']:
            npatch += 1
            dev = [v / 255.0 for v in p['in8']]
            for method, kp, ks, k8 in (('nlin', 'pcs', 'srgb', 'srgb8'),
                                       ('simplex', 'pcs_simplex', 'srgb_simplex', 'srgb8_simplex')):
                if kp not in p:
                    continue
                xyz, lab = vp.pcs_of(dev, method)
                rgb = v_to_srgb(xyz)
                dp = max(abs(x - y) for x, y in zip(xyz, p[kp]))
                ds = max(abs(x - y) for x, y in zip(rgb, p[ks]))
                worst['pcs'] = max(worst['pcs'], dp)
                worst['srgb'] = max(worst['srgb'], ds)
                if dp > 1e-6 or ds > 1e-6:
                    bad.append('%s %s %s: pcs off by %.3g, srgb by %.3g' % (name, p['in8'], method, dp, ds))
                for x8, xf in zip(p[k8], rgb):
                    if x8 != v_round8(xf) and abs(xf * 255.0 - math.floor(xf * 255.0) - 0.5) > 1e-6:
                        bad.append('%s %s: srgb8 %s' % (name, p['in8'], p[k8]))
                        break
                if lab is not None and kp == 'pcs' and max(abs(x - y) for x, y in zip(lab, p['lab'])) > 1e-6:
                    bad.append('%s %s: Lab differs' % (name, p['in8']))
            if vp.kind == 'lut' and len(vp.lut.grid or []) >= 2 and 'pcs_simplex' not in p:
                bad.append('%s: simplex values missing' % name)
        if vp.kind in ('matrix', 'gray'):
            for r in pe.get('inverse', []):
                ninv += 1
                dv = vp.inverse(r['pcs'])
                d = max(abs(x - y) for x, y in zip(dv, r['device']))
                worst['inverse'] = max(worst['inverse'], d)
                if d > 1e-6:
                    bad.append('%s inverse of %s: %s vs %s' % (name, r['pcs'], [round(v, 6) for v in dv],
                                                               r['device']))
            if not pe.get('inverse'):
                bad.append('%s: no inverse records' % name)
    # pictures
    pdir = os.path.join(outdir, 'pictures')
    counts = {}
    for c in cases:
        fn = c['file']
        try:
            data = open(os.path.join(pdir, fn), 'rb').read()
            if c['format'] == 'png':
                w, h, pix, alpha, info = v_png(data)
                nch = len(pix[0])
                src, label = v_png_source(info, by_bytes, nch)
                if src == 'icc':
                    if label != c['profile'].split(' (')[0]:
                        raise VError('iCCP holds %s, cases.json says %s' % (label, c['profile']))
                    src = VSource('icc', vprofs[label])
                elif not c['profile'].split(' (')[0].startswith(label):
                    raise VError('colour source %s, cases.json says %s' % (label, c['profile']))
                tol = 0
            elif c['format'] == 'jpg':
                w, h, pix, alpha, label, order = v_jpeg(data, by_bytes)
                if label != c['profile']:
                    raise VError('APP2 holds %s, cases.json says %s' % (label, c['profile']))
                if 'segments_out_of_order' in c['features'] and order == sorted(order):
                    raise VError('segments are in order')
                src = VSource('icc', vprofs[label])
                tol = 1
            else:
                w, h, pix, alpha, label = v_webp(data, by_bytes)
                if label != c['profile']:
                    raise VError('ICCP holds %s, cases.json says %s' % (label, c['profile']))
                src = VSource('icc', vprofs[label])
                tol = 0
            if src.how == 'icc' and src.prof.space == 'GRAY' and len(pix[0]) != 1:
                raise VError('grey profile on a colour picture')
            if src.how == 'icc' and src.prof.space == 'RGB ' and len(pix[0]) != 3:
                raise VError('RGB profile on a grey picture')
            for side, method in ((c['sidecar'], 'nlin'), (c.get('alt_sidecar'), 'simplex')):
                if not side:
                    continue
                sc = open(os.path.join(pdir, side), 'rb').read()
                sw, sh = struct.unpack_from('<II', sc)
                if (sw, sh) != (w, h) or len(sc) != 8 + 4 * w * h:
                    raise VError('%s is %dx%d' % (side, sw, sh))
                dmax = n1 = 0
                for i, (s, al) in enumerate(zip(pix, alpha)):
                    rgb = src.rgb(s, method)
                    want = [v_round8(v) for v in rgb] + [al]
                    got = sc[8 + 4 * i:12 + 4 * i]
                    for x, y in zip(want, got):
                        d = abs(x - y)
                        if d:
                            n1 += 1
                            dmax = max(dmax, d)
                if dmax > tol:
                    raise VError('%s: largest difference %d (%d samples)' % (side, dmax, n1))
                counts[c['format']] = counts.get(c['format'], 0) + (1 if method == 'nlin' else 0)
            if not isinstance(c.get('tolerance'), int) or not c.get('why') or not c.get('features'):
                raise VError('cases.json record incomplete')
            if c['format'] == 'jpg':
                tm = open(os.path.join(pdir, c['tolerance_map']), 'rb').read()
                if struct.unpack_from('<II', tm) != (w, h) or len(tm) != 8 + w * h or min(tm[8:]) < c['tolerance'] \
                        or max(tm[8:]) != c['tolerance_map_max']:
                    raise VError('tolerance map')
        except (VError, IndexError, struct.error, ValueError, KeyError, zlib.error, jpeg_enc.JpegError,
                webp_enc.VP8LError) as ex:
            bad.append('%s: %s' % (fn, ex))
    print('profiles: %d of %d read back and checked' % (len(vprofs), len(pj['profiles'])))
    print('patches: %d evaluated again (largest PCS difference %.2g, sRGB %.2g); inverse records: %d (largest %.2g)' %
          (npatch, worst['pcs'], worst['srgb'], ninv, worst['inverse']))
    print('pictures: %s re-derived from the files' % ', '.join('%d %s' % (v, k) for k, v in sorted(counts.items())))
    for b_ in bad[:60]:
        print('FAIL', b_)
    print('verify: %s (%d problems)' % ('OK' if not bad else 'FAILED', len(bad)))
    return 1 if bad else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    s = sub.add_parser('suite')
    s.add_argument('outdir')
    s.add_argument('--no-windows', action='store_true')
    s.set_defaults(fn=cmd_suite)
    s = sub.add_parser('verify')
    s.add_argument('outdir')
    s.set_defaults(fn=cmd_verify)
    s = sub.add_parser('windows')
    s.add_argument('outdir')
    s.add_argument('--keep', action='store_true', help='keep OUTDIR\\_windows (inputs and Windows\' raw output)')
    s.set_defaults(fn=cmd_windows)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == '__main__':
    sys.exit(main())
