# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""TIFF test files for GVG's TIFF decoder, with the pixels a decoder should give, and a separate checking reader.

Written only from published specifications: Adobe's TIFF 6.0 specification (1992); TIFF Technical Note 2 (JPEG
compression 7, JPEGTables); the Adobe Deflate technical note (compression 8 and the older 32946, zlib streams per RFC
1950); Adobe Photoshop TIFF Technical Note 3 (floating point predictor 3, 16- and 24-bit floats); the BigTIFF format
description (libtiff site); ITU-T T.4 and T.6 (modified Huffman, modified READ, Group 4); ICC.1 for the small
profiles. JPEG-compressed strips and tiles come from tests\\jpeg_enc.py (T.81 / T.871, written the same way).
Standard library only; nothing here comes from another TIFF implementation.

Commands
  suite OUTDIR [--seed N] [--no-windows]   write every file, its sidecar and OUTDIR\\cases.json; unless --no-windows,
                                           also the TIFFs Windows' TiffBitmapEncoder writes (OUTDIR\\win_*.tif) and
                                           the result of Windows' decoder on every file (cases.json "windows")
  verify DIR                               read every file in DIR\\cases.json back with the separate reader at the end
                                           of this file and compare it with its sidecar (or check that it refuses)
  windows DIR                              run only Windows' decoder again and update cases.json

Sidecars: for NAME.tif, the first image (IFD 0) as stored (Orientation not applied, no colour management):
NAME.rgba = u32 width, u32 height (little-endian), then RGBA 8-bit, straight alpha, top row first, for sources of 8
bits or fewer per sample (and for floating point, JPEG, YCbCr); NAME.rgba16 = the same with little-endian u16
samples, for integer sources of 9 to 32 bits per sample (and 16-bit palette indices).

Rules the sidecars follow ([spec] = said by the specification named, [ours] = our choice where it says nothing):
  * Integer samples of n < 8 bits: round(v * 255 / (2^n - 1)); 9..32 bits go to 16 bits as round(v * 65535 /
    (2^n - 1)) (16 bits unchanged, 32 bits = round(v / 65537)) [ours; TIFF 6.0 only fixes 0 and 2^n - 1 as the ends].
  * Samples that are not 8, 16, 32 or 64 bits wide (1, 2, 4, 12, ...) are one MSB-first bit stream per row, padded
    to a byte, in both byte orders [spec: FillOrder 1, section 8; that this holds for II files with 12-bit samples
    is our reading]; 8/16/32/64-bit samples and floats are in the file's byte order [spec]. 24-bit integers appear
    only in MM files, where both readings agree [ours].
  * WhiteIsZero is inverted [spec, PhotometricInterpretation]. Bilevel CCITT data: white runs are 0 bits, so
    WhiteIsZero is the normal case and BlackIsZero shows reversed [spec, sections 10 and 11].
  * Palette: ColorMap's 16-bit entries, to 8 bits as round(v * 255 / 65535) for indices of 8 bits or fewer, unchanged
    in .rgba16 for 16-bit indices [ours]. Most files use multiples of 257, where v >> 8 agrees; one does not
    (tolerance 1).
  * CMYK (Separated, InkSet 1), no profile: R = round((M - C)(M - K) / M), G and B likewise with M and Y, M = 2^n - 1
    [ours; section 16 says there is no single conversion].
  * YCbCr: ReferenceBlackWhite expands each code, FullRange = (code - RefBlack) * CodingRange / (RefWhite -
    RefBlack), CodingRange 255 for Y and 127 for Cb and Cr [spec, section 20]; then R = Cr(2 - 2 LumaRed) + Y,
    B = Cb(2 - 2 LumaBlue) + Y, G = (Y - LumaBlue B - LumaRed R) / LumaGreen with YCbCrCoefficients (default
    299/1000, 587/1000, 114/1000) [spec, section 21]; rounded and clamped. Subsampled chroma is repeated over the
    block it covers, whatever YCbCrPositioning says [ours], tolerance 1. YCbCrSubSampling defaults to (2,2) [spec].
    ReferenceBlackWhite is required for YCbCr [spec]; the one file without it is read with [0,255,128,255,128,255]
    (TN2's minimum) [ours: the spec's own default, [0,255,0,255,0,255], is called "inappropriate" for YCbCr].
  * CIELab: 8-bit L* = v * 100 / 255, a* and b* signed bytes [spec, section 23]; 16-bit L* = v * 100 / 65535, a* and
    b* signed 16-bit / 256 [ours; TIFF 6.0 defines 8 bits only]. Reference white D50 (ICC PCS 0.9642, 1, 0.8249),
    Bradford adaptation to D65, the IEC 61966-2-1 matrix, clamped to [0,1], the sRGB curve [ours]; tolerance 1.
    One sample means L* only [spec].
  * ExtraSamples [spec, section 8]: 2 (unassociated alpha) as is; 1 (associated alpha) colours divided back by alpha,
    rounded, colour 0 where alpha is 0 [spec, section 18], tolerance 1; 0 (unspecified) ignored. The first extra
    sample that is 1 or 2 is the alpha, any others are ignored [ours]; no alpha means opaque.
  * Floating point (SampleFormat 3; 16-bit IEEE half, 24-bit TN3 float with 1 sign, 7 exponent bits biased by 63 and
    16 mantissa bits, 32 and 64-bit IEEE) is linear light: clamped to [0,1], sRGB curve, 8 bits, tolerance 1; a float
    alpha is clamped but not curved [ours].
  * Signed integers (SampleFormat 2): -2^(n-1)..2^(n-1)-1 map to 0..2^n-1 (v + 2^(n-1)), then as unsigned [ours].
  * JPEG (compression 7, TN2): the decoder is T.81 baseline; the sidecar uses a float inverse DCT, rounding, chroma
    repeated, T.871 YCbCr (the TIFF formulas with ReferenceBlackWhite [0,255,128,255,128,255]); tolerance 2, plus the
    largest difference between repeated and bilinear chroma upsampling of that file [ours].
  * Predictor 2: differences of whole samples (16/32-bit samples as numbers), stride SamplesPerPixel in chunky data
    [spec, section 14]. Predictor 3: each row's bytes regrouped most significant byte first, whatever the byte order,
    then byte differences with stride SamplesPerPixel [TN3].
  * Broken files: what cannot be decoded is transparent black (0,0,0,0) [ours]; "why" in cases.json says per file
    what a forgiving decoder should do. A Group 4 strip whose EOFB comes early has its missing rows white [spec,
    section 11].

cases.json is a list with one record per file: file, features[], width, height, pages (IFDs in the main chain),
orientation, expected ("pixels" or "refuse"), tolerance (the largest per-sample difference, in the sidecar's units,
a decoder may show), why (what the file tests; for broken files what a forgiving decoder should do), icc (tag 34675
present), sidecar, depth (8 or 16), bytes, and windows = {decodes, max_diff (sidecar units), note}: the result of
Windows' own decoder (WPF / WIC, colour profiles ignored), with the cause where it differs.
win_*.tif were written by Windows' TiffBitmapEncoder (None, Lzw, Zip, Rle, Ccitt3, Ccitt4) from bitmaps made here;
their sidecars are those bitmaps, an independent check on the reader's CCITT, LZW, PackBits and Deflate decoding.

Other readings where the specifications leave room: LZW strips are written both ways TIFF 6.0 allows when the table
fills (ClearCode after entry 4094, or the pending byte as a 12-bit code first), plus early ClearCodes and one strip
without EndOfInformation; a missing StripByteCounts is computed for uncompressed data; ImageWidth etc. may be SHORT or
LONG; JPEG strip SOFs carry the strip's own row count (TN2), JPEG with Photometric RGB or Separated has no colour
transform.
"""
import argparse
import hashlib
import json
import math
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from bisect import bisect_right

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import jpeg_enc as J  # noqa: E402

# ------------------------------------------------------------------------------------------------ tags

NEWSUBFILE, WIDTH, LENGTH, BPS, COMPRESSION, PHOTOMETRIC, FILLORDER = 254, 256, 257, 258, 259, 262, 266
DESCRIPTION, STRIPOFFSETS, ORIENTATION, SPP, ROWSPERSTRIP, STRIPBYTECOUNTS = 270, 273, 274, 277, 278, 279
XRES, YRES, PLANAR, PAGENAME, T4OPTIONS, T6OPTIONS, RESUNIT, PAGENUMBER = 282, 283, 284, 285, 292, 293, 296, 297
SOFTWARE, DATETIME, PREDICTOR, COLORMAP = 305, 306, 317, 320
TILEWIDTH, TILELENGTH, TILEOFFSETS, TILEBYTECOUNTS, SUBIFDS = 322, 323, 324, 325, 330
INKSET, NUMBEROFINKS, EXTRASAMPLES, SAMPLEFORMAT, JPEGTABLES = 332, 334, 338, 339, 347
YCBCRCOEFFICIENTS, YCBCRSUBSAMPLING, YCBCRPOSITIONING, REFBLACKWHITE = 529, 530, 531, 532
EXIFIFD, ICCPROFILE = 34665, 34675

TYPE_SIZE = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 6: 1, 7: 1, 8: 2, 9: 4, 10: 8, 11: 4, 12: 8, 13: 4, 16: 8, 17: 8, 18: 8}
TYPE_FMT = {1: 'B', 2: 'B', 3: 'H', 4: 'I', 6: 'b', 7: 'B', 8: 'h', 9: 'i', 11: 'f', 12: 'd', 13: 'I', 16: 'Q',
            17: 'q', 18: 'Q'}


def rnd(x):
    """Round half up (Python's round() rounds halves to even)."""
    return int(math.floor(x + 0.5))


def scale_int(v, n, d):
    """Unsigned n-bit v to d bits, round(v * (2^d - 1) / (2^n - 1)) in exact integer arithmetic."""
    if n == d:
        return v
    m, big = (1 << n) - 1, (1 << d) - 1
    return (2 * v * big + m) // (2 * m)


def cdiv(a, b):
    return -(-a // b)


def clamp(v, lo, hi):
    return lo if v < lo else hi if v > hi else v


# ------------------------------------------------------------------------------------------------ test pictures

def _rng(seed):
    return random.Random(seed * 7919 + 17)


def gen_unit(w, h, nch, seed, kind='mix'):
    """Interleaved floats in [0, 1]. mix: folded gradient, a flat block, stripes, two discs, a noise patch.
    smooth: gradient and soft blobs (for JPEG). noise: uniform random."""
    rng = _rng(seed)
    n = w * h * nch
    if kind == 'noise':
        return [rng.random() for _ in range(n)]
    ch = []
    m = max(1, min(w, h))
    for _ in range(nch):
        ch.append(dict(gx=rng.uniform(-1.2, 1.2), gy=rng.uniform(-1.2, 1.2), g0=rng.random(),
                       discs=[(rng.random() * w, rng.random() * h, (0.12 + 0.22 * rng.random()) * m, rng.random())
                              for _ in range(2)],
                       blobs=[(rng.random() * w, rng.random() * h, 1.0 / (2 * ((0.2 + 0.3 * rng.random()) * m) ** 2),
                               rng.random()) for _ in range(2)],
                       flat=rng.random(), s1=rng.random(), s2=rng.random()))
    out = [0.0] * n
    i = 0
    for y in range(h):
        fy = y / (h - 1) if h > 1 else 0.0
        for x in range(w):
            fx = x / (w - 1) if w > 1 else 0.0
            for c in ch:
                t = c['g0'] + c['gx'] * fx + c['gy'] * fy
                t = t % 2.0
                v = 2.0 - t if t > 1.0 else t
                if kind == 'smooth':
                    v = 0.25 + 0.5 * clamp(c['g0'] + 0.35 * c['gx'] * fx + 0.35 * c['gy'] * fy, 0.0, 1.0)
                    for bx, by, k, col in c['blobs']:
                        g = 0.6 * math.exp(-((x - bx) ** 2 + (y - by) ** 2) * k * 0.35)
                        v = v * (1 - g) + col * g
                else:
                    if x < w * 0.25 and y < h * 0.3:
                        v = c['flat']
                    elif x >= w * 0.6 and y < h * 0.35:
                        v = c['s1'] if (x // 2) & 1 else c['s2']
                    elif x >= w * 0.65 and y >= h * 0.6:
                        v = rng.random()
                    else:
                        for dx, dy, r, col in c['discs']:
                            if (x - dx) ** 2 + (y - dy) ** 2 < r * r:
                                v = col
                out[i] = v
                i += 1
    return out


def gen_int(w, h, nch, bits, seed, kind='mix'):
    """Interleaved unsigned samples of the given width; the first two pixels are 0 and the maximum."""
    mx = (1 << bits) - 1
    out = [clamp(int(f * mx + 0.5), 0, mx) for f in gen_unit(w, h, nch, seed, kind)]
    if w * h >= 2 and kind != 'smooth':
        for c in range(nch):
            out[c] = 0
            out[nch + c] = mx
    return out


def gen_float(w, h, nch, seed, lo=-0.15, hi=1.25):
    return [lo + (hi - lo) * f for f in gen_unit(w, h, nch, seed)]


def gen_bw(w, h, seed, kind='doc'):
    """Bilevel picture, 1 = black. doc: rows of glyph-like boxes, a disc, diagonal lines, a checkerboard, a dithered
    patch and a solid bar (every T.4 2D mode); noise; white; black; checker; vlines."""
    rng = _rng(seed)
    img = [0] * (w * h)
    if kind == 'white':
        return img
    if kind == 'black':
        return [1] * (w * h)
    if kind == 'noise':
        return [1 if rng.random() < 0.35 else 0 for _ in range(w * h)]
    if kind == 'checker':
        return [((x >> 1) ^ (y >> 1)) & 1 for y in range(h) for x in range(w)]
    if kind == 'vlines':
        return [1 if x % 5 < 2 else 0 for y in range(h) for x in range(w)]
    if kind == 'wide':                          # runs of 2600 to 3800 pixels (repeated 2560 make-up codes)
        for y in range(h):
            a = (y * 397) % 1500
            b = a + 2600 + (y * 211) % 1200
            for x in range(a, min(b, w)):
                img[y * w + x] = 1
            for _ in range(3):
                x = rng.randrange(w)
                img[y * w + x] ^= 1
        return img

    def box(x0, y0, x1, y1, v=1):
        for yy in range(max(0, y0), min(h, y1)):
            row = yy * w
            for xx in range(max(0, x0), min(w, x1)):
                img[row + xx] = v

    y = 2
    while y + 9 < h:
        x = 2 + rng.randrange(5)
        while x + 8 < w * 0.7:
            gw, gh = 2 + rng.randrange(6), 5 + rng.randrange(4)
            box(x, y + 9 - gh, x + gw, y + 9)
            if gw > 3 and gh > 6 and rng.random() < 0.5:
                box(x + 1, y + 10 - gh, x + gw - 1, y + 8, 0)
            x += gw + 1 + rng.randrange(2)
            if rng.random() < 0.15:
                x += 4 + rng.randrange(5)
        y += 12 + rng.randrange(3)
    cx, cy, r = w * 0.82, h * 0.3, max(2.0, min(w, h) * 0.15)
    for yy in range(h):
        for xx in range(int(w * 0.7), w):
            if (xx - cx) ** 2 + (yy - cy) ** 2 < r * r:
                img[yy * w + xx] = 1
    for t in range(0, max(w, h)):
        for k in (0, 1, 2):
            xx, yy = int(w * 0.7) + t // 3 + k, t
            if xx < w and yy < h:
                img[yy * w + xx] = 1
    box(int(w * 0.72), int(h * 0.6), int(w * 0.85), int(h * 0.75))
    for yy in range(int(h * 0.78), min(h, int(h * 0.78) + 12)):
        for xx in range(int(w * 0.72), w):
            img[yy * w + xx] = ((xx >> 1) ^ (yy >> 1)) & 1
    for yy in range(int(h * 0.9), h):
        for xx in range(int(w * 0.72), w):
            img[yy * w + xx] = 1 if rng.random() < 0.5 else 0
    return img


# ------------------------------------------------------------------------------------------------ colour

def mat_mul(m, v):
    return tuple(sum(m[i][k] * v[k] for k in range(3)) for i in range(3))


def mat_mat(a, b):
    return tuple(tuple(sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)) for i in range(3))


def mat_inv(m):
    a, b, c = m[0]
    d, e, f = m[1]
    g, h, i = m[2]
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    return ((( e * i - f * h) / det, -(b * i - c * h) / det, ( b * f - c * e) / det),
            (-(d * i - f * g) / det, ( a * i - c * g) / det, -(a * f - c * d) / det),
            (( d * h - e * g) / det, -(a * h - b * g) / det, ( a * e - b * d) / det))


D50 = (0.9642, 1.0, 0.8249)            # ICC PCS white
D65 = (0.95047, 1.0, 1.08883)
BRADFORD = ((0.8951, 0.2664, -0.1614), (-0.7502, 1.7135, 0.0367), (0.0389, -0.0685, 1.0296))
XYZ_TO_SRGB = ((3.2406, -1.5372, -0.4986), (-0.9689, 1.8758, 0.0415), (0.0557, -0.2040, 1.0570))


def _adapt(src, dst):
    s, d = mat_mul(BRADFORD, src), mat_mul(BRADFORD, dst)
    diag = ((d[0] / s[0], 0, 0), (0, d[1] / s[1], 0), (0, 0, d[2] / s[2]))
    return mat_mat(mat_inv(BRADFORD), mat_mat(diag, BRADFORD))


D50_TO_D65 = _adapt(D50, D65)
XYZ50_TO_LINEAR = mat_mat(XYZ_TO_SRGB, D50_TO_D65)
LINEAR_TO_XYZ50 = mat_inv(XYZ50_TO_LINEAR)


def srgb_curve(v):
    v = clamp(v, 0.0, 1.0)
    return 12.92 * v if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055


def srgb_linear(v):
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


def lab_to_unit_rgb(L, a, b):
    """CIE L*a*b* (D50) to gamma-encoded sRGB in [0, 1]."""
    fy = (L + 16) / 116
    fx, fz = fy + a / 500, fy - b / 200

    def finv(t):
        return t ** 3 if t > 6 / 29 else 3 * (6 / 29) ** 2 * (t - 4 / 29)
    xyz = (D50[0] * finv(fx), D50[1] * finv(fy), D50[2] * finv(fz))
    return tuple(srgb_curve(c) for c in mat_mul(XYZ50_TO_LINEAR, xyz))


def unit_rgb_to_lab(r, g, b):
    xyz = mat_mul(LINEAR_TO_XYZ50, (srgb_linear(r), srgb_linear(g), srgb_linear(b)))

    def f(t):
        return t ** (1 / 3) if t > (6 / 29) ** 3 else t / (3 * (6 / 29) ** 2) + 4 / 29
    fx, fy, fz = (f(xyz[i] / D50[i]) for i in range(3))
    return 116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)


LUMA_601 = ((299, 1000), (587, 1000), (114, 1000))
LUMA_709 = ((2125, 10000), (7154, 10000), (721, 10000))
RBW_FULL = ((0, 1), (255, 1), (128, 1), (255, 1), (128, 1), (255, 1))
RBW_601 = ((16, 1), (235, 1), (128, 1), (240, 1), (128, 1), (240, 1))


def _f(r):
    return r[0] / r[1]


def ycc_to_rgb(yv, cb, cr, coef, rbw):
    """TIFF 6.0 sections 20 and 21: codes to full range with ReferenceBlackWhite, then the inverse matrix."""
    lr, lg, lb = (_f(c) for c in coef)
    rb = [_f(v) for v in rbw]
    y = (yv - rb[0]) * 255 / (rb[1] - rb[0])
    u = (cb - rb[2]) * 127 / (rb[3] - rb[2])
    v = (cr - rb[4]) * 127 / (rb[5] - rb[4])
    r = v * (2 - 2 * lr) + y
    b = u * (2 - 2 * lb) + y
    g = (y - lb * b - lr * r) / lg
    return tuple(clamp(rnd(c), 0, 255) for c in (r, g, b))


def rgb_to_ycc(r, g, b, coef, rbw):
    """The forward direction, to full-range floats then codes (the encoder side; not used by any sidecar)."""
    lr, lg, lb = (_f(c) for c in coef)
    rb = [_f(v) for v in rbw]
    y = lr * r + lg * g + lb * b
    u = (b - y) / (2 - 2 * lb)
    v = (r - y) / (2 - 2 * lr)
    return (y * (rb[1] - rb[0]) / 255 + rb[0], u * (rb[3] - rb[2]) / 127 + rb[2], v * (rb[5] - rb[4]) / 127 + rb[4])


# ------------------------------------------------------------------------------------------------ floats

def f24_encode(x):
    """TN3 24-bit float: sign, 7-bit exponent biased by 63, 16-bit mantissa; rounded to nearest."""
    s = 0x800000 if (x < 0 or (x == 0 and math.copysign(1, x) < 0)) else 0
    x = abs(x)
    if x == 0:
        return s
    if math.isinf(x):
        return s | 0x7F0000
    m, e = math.frexp(x)                    # x = m * 2^e, m in [0.5, 1)
    exp = e - 1 + 63
    if exp <= 0:                            # denormal: x = M * 2^(1 - 63 - 16)
        return s | min(rnd(x / 2.0 ** (1 - 63 - 16)), 0xFFFF)
    mant = rnd((m * 2 - 1) * 65536)
    if mant == 65536:
        mant, exp = 0, exp + 1
    if exp >= 127:
        return s | 0x7F0000
    return s | (exp << 16) | mant


def f24_decode(v):
    s = -1.0 if v & 0x800000 else 1.0
    e, m = (v >> 16) & 0x7F, v & 0xFFFF
    if e == 0:
        return s * m * 2.0 ** (1 - 63 - 16)
    if e == 127:
        return s * float('inf') if m == 0 else float('nan')
    return s * (1 + m / 65536) * 2.0 ** (e - 63)


def float_bytes(v, bits, e):
    if bits == 16:
        return struct.pack(e + 'e', v)
    if bits == 24:
        u = f24_encode(v)
        return u.to_bytes(3, 'little' if e == '<' else 'big')
    if bits == 32:
        return struct.pack(e + 'f', v)
    return struct.pack(e + 'd', v)


def float_stored(v, bits):
    """The value a float of this width actually holds."""
    if bits == 16:
        return struct.unpack('<e', struct.pack('<e', v))[0]
    if bits == 24:
        return f24_decode(f24_encode(v))
    if bits == 32:
        return struct.unpack('<f', struct.pack('<f', v))[0]
    return v


# ------------------------------------------------------------------------------------------------ bits

class BitWriter:
    """MSB-first bit stream (FillOrder 1)."""
    def __init__(self):
        self.out = bytearray()
        self.acc = 0
        self.n = 0

    def put(self, code, nbits):
        self.acc = (self.acc << nbits) | code
        self.n += nbits
        while self.n >= 8:
            self.n -= 8
            self.out.append((self.acc >> self.n) & 0xFF)
        self.acc &= (1 << self.n) - 1

    def puts(self, s):
        self.put(int(s, 2), len(s))

    def bitpos(self):
        return len(self.out) * 8 + self.n

    def align(self):
        if self.n:
            self.put(0, 8 - self.n)

    def getvalue(self):
        self.align()
        return bytes(self.out)


REV = bytes(int('{:08b}'.format(i)[::-1], 2) for i in range(256))


def reverse_bits(data):
    return bytes(data).translate(REV)


def pack_row(vals, bits, sf, e):
    """One row of samples as stored: 8/16/32/64-bit integers and floats in byte order e, 24-bit integers in byte
    order e, anything else as an MSB-first bit stream padded to a byte."""
    if sf == 3:
        return b''.join(float_bytes(v, bits, e) for v in vals)
    mask = (1 << bits) - 1
    if bits in (8, 16, 32, 64):
        return struct.pack(e + {8: 'B', 16: 'H', 32: 'I', 64: 'Q'}[bits] * len(vals), *[v & mask for v in vals])
    if bits == 24:
        order = 'little' if e == '<' else 'big'
        return b''.join((v & mask).to_bytes(3, order) for v in vals)
    bw = BitWriter()
    for v in vals:
        bw.put(v & mask, bits)
    return bw.getvalue()


def hdiff(vals, stride, bits):
    """Predictor 2 (TIFF 6.0 section 14): differences of samples stride apart, modulo 2^bits."""
    mask = (1 << bits) - 1
    out = [v & mask for v in vals]
    for i in range(len(out) - 1, stride - 1, -1):
        out[i] = (out[i] - out[i - stride]) & mask
    return out


def fpdiff(vals, stride, bits):
    """Predictor 3 (TN3): the row's samples as big-endian bytes regrouped by significance (all most significant
    bytes first), then byte differences stride apart."""
    nb = bits // 8
    n = len(vals)
    buf = bytearray(n * nb)
    for i, v in enumerate(vals):
        be = float_bytes(v, bits, '>')
        for b in range(nb):
            buf[b * n + i] = be[b]
    for j in range(len(buf) - 1, stride - 1, -1):
        buf[j] = (buf[j] - buf[j - stride]) & 0xFF
    return bytes(buf)


# ------------------------------------------------------------------------------------------------ PackBits

def packbits_row(row, mode='std'):
    """TIFF 6.0 section 9. std: runs of 3 or more replicate, 2-byte repeats inside literals merge into them;
    rep2: every repeat of 2 or more replicates; literal: literal runs only."""
    out = bytearray()
    lit = bytearray()
    n = len(row)
    i = 0

    def flush():
        if lit:
            out.append(len(lit) - 1)
            out.extend(lit)
            lit.clear()
    while i < n:
        j = i + 1
        while j < n and row[j] == row[i] and j - i < 128:
            j += 1
        run = j - i
        if mode != 'literal' and (run >= 3 or (run == 2 and (mode == 'rep2' or not lit))):
            flush()
            out.append(257 - run)               # -(run - 1) as a signed byte
            out.append(row[i])
            i = j
        else:
            lit.append(row[i])
            i += 1
            if len(lit) == 128:
                flush()
    flush()
    return bytes(out)


def packbits(raw, row_bytes, mode='std', noop_every=0):
    """Each row packed separately (TIFF 6.0); noop_every > 0 puts a -128 no-op byte before every so many codes."""
    out = bytearray()
    for r in range(0, len(raw), row_bytes):
        enc = packbits_row(raw[r:r + row_bytes], mode)
        if noop_every:
            p = 0
            k = 0
            while p < len(enc):
                if k % noop_every == 0:
                    out.append(0x80)
                c = enc[p]
                ln = c + 2 if c < 128 else 2
                out += enc[p:p + ln]
                p += ln
                k += 1
        else:
            out += enc
    return bytes(out)


# ------------------------------------------------------------------------------------------------ LZW

def lzw_encode(data, early_flush=False, clear_every=0, no_eoi=False, cut_codes=None):
    """TIFF 6.0 section 13: ClearCode first; 9-bit codes, 10 bits after entry 511 is added, 11 after 1023, 12 after
    2047; ClearCode as soon as entry 4094 is added (or, early_flush, the pending one-byte string written as a
    12-bit code right after entry 4093 and then ClearCode). clear_every > 0 also clears after that many entries.
    Each code written counts towards the width, so EndOfInformation follows the last code at the right width.
    cut_codes: list that receives (bit position after each code, bytes decoded so far) for truncation tests."""
    bw = BitWriter()
    dic = {}
    nxt = 258
    width = 9
    out_len = 0
    lens = {}                                   # code -> string length (for cut_codes)

    def put(code, ln):
        nonlocal out_len
        bw.put(code, width)
        if code < 256:
            out_len += 1
        elif code >= 258:
            out_len += lens[code]
        if cut_codes is not None and code not in (256, 257):
            cut_codes.append((bw.bitpos(), out_len))

    def wid(n):
        return min(12, max(9, n.bit_length()))

    bw.put(256, 9)
    cur = -1
    cur_len = 0
    for k in data:
        if cur < 0:
            cur, cur_len = k, 1
            continue
        key = (cur << 8) | k
        c = dic.get(key)
        if c is not None:
            cur = c
            cur_len += 1
            continue
        put(cur, cur_len)
        dic[key] = nxt
        lens[nxt] = cur_len + 1
        nxt += 1
        width = wid(nxt)
        cur, cur_len = k, 1
        if early_flush and nxt == 4094:
            put(cur, 1)
            nxt += 1
            width = wid(nxt)
            bw.put(256, width)
            dic.clear()
            nxt, width, cur = 258, 9, -1
        elif nxt == 4095 or (clear_every and nxt - 258 >= clear_every):
            bw.put(256, width)
            dic.clear()
            nxt, width = 258, 9
    if cur >= 0:
        put(cur, cur_len)
        nxt += 1
        width = wid(nxt)
    if not no_eoi:
        bw.put(257, width)
    return bw.getvalue()


# ------------------------------------------------------------------------------------------------ CCITT T.4 / T.6

def _codes(text):
    out = {}
    for item in text.split():
        run, code = item.split(':')
        out[int(run)] = code
    return out


# T.4 tables 1 and 2 (as reprinted in TIFF 6.0 section 10)
WHITE_TERM = _codes('''0:00110101 1:000111 2:0111 3:1000 4:1011 5:1100 6:1110 7:1111 8:10011 9:10100 10:00111
11:01000 12:001000 13:000011 14:110100 15:110101 16:101010 17:101011 18:0100111 19:0001100 20:0001000
21:0010111 22:0000011 23:0000100 24:0101000 25:0101011 26:0010011 27:0100100 28:0011000 29:00000010
30:00000011 31:00011010 32:00011011 33:00010010 34:00010011 35:00010100 36:00010101 37:00010110 38:00010111
39:00101000 40:00101001 41:00101010 42:00101011 43:00101100 44:00101101 45:00000100 46:00000101 47:00001010
48:00001011 49:01010010 50:01010011 51:01010100 52:01010101 53:00100100 54:00100101 55:01011000 56:01011001
57:01011010 58:01011011 59:01001010 60:01001011 61:00110010 62:00110011 63:00110100''')
BLACK_TERM = _codes('''0:0000110111 1:010 2:11 3:10 4:011 5:0011 6:0010 7:00011 8:000101 9:000100 10:0000100
11:0000101 12:0000111 13:00000100 14:00000111 15:000011000 16:0000010111 17:0000011000 18:0000001000
19:00001100111 20:00001101000 21:00001101100 22:00000110111 23:00000101000 24:00000010111 25:00000011000
26:000011001010 27:000011001011 28:000011001100 29:000011001101 30:000001101000 31:000001101001
32:000001101010 33:000001101011 34:000011010010 35:000011010011 36:000011010100 37:000011010101
38:000011010110 39:000011010111 40:000001101100 41:000001101101 42:000011011010 43:000011011011
44:000001010100 45:000001010101 46:000001010110 47:000001010111 48:000001100100 49:000001100101
50:000001010010 51:000001010011 52:000000100100 53:000000110111 54:000000111000 55:000000100111
56:000000101000 57:000001011000 58:000001011001 59:000000101011 60:000000101100 61:000001011010
62:000001100110 63:000001100111''')
WHITE_MAKE = _codes('''64:11011 128:10010 192:010111 256:0110111 320:00110110 384:00110111 448:01100100
512:01100101 576:01101000 640:01100111 704:011001100 768:011001101 832:011010010 896:011010011 960:011010100
1024:011010101 1088:011010110 1152:011010111 1216:011011000 1280:011011001 1344:011011010 1408:011011011
1472:010011000 1536:010011001 1600:010011010 1664:011000 1728:010011011''')
BLACK_MAKE = _codes('''64:0000001111 128:000011001000 192:000011001001 256:000001011011 320:000000110011
384:000000110100 448:000000110101 512:0000001101100 576:0000001101101 640:0000001001010 704:0000001001011
768:0000001001100 832:0000001001101 896:0000001110010 960:0000001110011 1024:0000001110100 1088:0000001110101
1152:0000001110110 1216:0000001110111 1280:0000001010010 1344:0000001010011 1408:0000001010100
1472:0000001010101 1536:0000001011010 1600:0000001011011 1664:0000001100100 1728:0000001100101''')
EXT_MAKE = _codes('''1792:00000001000 1856:00000001100 1920:00000001101 1984:000000010010 2048:000000010011
2112:000000010100 2176:000000010101 2240:000000010110 2304:000000010111 2368:000000011100 2432:000000011101
2496:000000011110 2560:000000011111''')
EOL = '000000000001'
MODE_P, MODE_H = '0001', '001'
MODE_V = {0: '1', 1: '011', 2: '000011', 3: '0000011', -1: '010', -2: '000010', -3: '0000010'}


def put_run(bw, run, colour):
    """T.4 4.1.1: make-up codes (2560 repeated for runs of 2624 and more) then one terminating code."""
    term = BLACK_TERM if colour else WHITE_TERM
    make = BLACK_MAKE if colour else WHITE_MAKE
    while run > 2623:
        bw.puts(EXT_MAKE[2560])
        run -= 2560
    if run >= 64:
        m = run // 64 * 64
        bw.puts(make[m] if m <= 1728 else EXT_MAKE[m])
        run -= m
    bw.puts(term[run])


def changes(row):
    """Changing elements: positions whose colour differs from the one before (an imaginary white before 0)."""
    out = []
    prev = 0
    for i, v in enumerate(row):
        if v != prev:
            out.append(i)
            prev = v
    return out


def encode_1d(bw, row, w):
    pos, colour = 0, 0
    ch = changes(row) + [w]
    k = 0
    while pos < w:
        nxt = ch[k]
        k += 1
        put_run(bw, nxt - pos, colour)
        pos = nxt
        colour ^= 1


def encode_2d(bw, row, ref, w):
    """T.4 4.2 / T.6 2.2: pass, vertical and horizontal modes."""
    cur, rc = changes(row), changes(ref)

    def after(lst, p):
        i = bisect_right(lst, p)
        return lst[i] if i < len(lst) else w
    a0, colour = -1, 0
    while a0 < w:
        a1 = after(cur, a0)
        i = bisect_right(rc, a0)                # b1: first change on the reference line right of a0, opposite colour
        if i < len(rc) and (i & 1) != colour:   # change k turns the line black when k is even
            i += 1
        b1 = rc[i] if i < len(rc) else w
        b2 = rc[i + 1] if i + 1 < len(rc) else w
        if b2 < a1:
            bw.puts(MODE_P)
            a0 = b2
        elif abs(a1 - b1) <= 3:
            bw.puts(MODE_V[a1 - b1])
            a0 = a1
            colour ^= 1
        else:
            a2 = after(cur, a1)
            bw.puts(MODE_H)
            put_run(bw, a1 - max(a0, 0), colour)
            put_run(bw, a2 - a1, colour ^ 1)
            a0 = a2


def ccitt_encode(rows, w, comp, opt):
    """compression 2: MH, each row from a byte boundary, no EOL. 3: EOL before every row (fill bits before it when
    opt fill, so it ends on a byte boundary), 1D or (opt 2d) a tag bit then 1D every k-th row and 2D in between, RTC
    when opt rtc. 4: T.6, no EOLs, EOFB unless opt eofb is False. opt eofb_after: EOFB after that many rows.
    opt corrupt_row: an invalid code word at the start of that row (the rest stays as it is)."""
    bw = BitWriter()
    fill = opt.get('fill', False)
    twod = opt.get('2d', False)
    k = opt.get('k', 4)

    def eol(tag=None):
        if fill:
            z = (-(bw.bitpos() + 12)) % 8
            if z:
                bw.put(0, z)
        bw.puts(EOL)
        if tag is not None:
            bw.put(tag, 1)
    ref = [0] * w
    for i, row in enumerate(rows):
        if comp == 4 and opt.get('eofb_after') == i:
            break
        if opt.get('corrupt_row') == i:
            bw.puts('000000001')
        if comp == 2:
            encode_1d(bw, row, w)
            bw.align()
        elif comp == 3:
            if twod:
                one = i % k == 0
                eol(1 if one else 0)
                if one:
                    encode_1d(bw, row, w)
                else:
                    encode_2d(bw, row, ref, w)
            else:
                eol()
                encode_1d(bw, row, w)
        else:
            encode_2d(bw, row, ref, w)
        ref = row
    if comp == 3 and opt.get('rtc'):
        for _ in range(6):
            eol(1 if twod else None)
    if comp == 4 and opt.get('eofb', True):
        bw.puts(EOL + EOL)
    return bw.getvalue()


# ------------------------------------------------------------------------------------------------ JPEG

def jpeg_frame(planes, w, h, sampling, quality):
    """A jpeg_enc frame from component planes (already in the colour space to be coded)."""
    fr = J.Frame(w, h, sampling)
    fr.qts = [J.quality_table(J.QT_LUMA, quality), J.quality_table(J.QT_CHROMA, quality)]
    for ci, c in enumerate(fr.comps):
        plane = J.downsample(planes[ci], w, h, c.cw, c.ch, fr.hmax, c.h, fr.vmax, c.v)
        qt = fr.qts[c.tq]
        blocks = []
        for by in range(c.gh):
            ys = [min(by * 8 + j, c.ch - 1) * c.cw for j in range(8)]
            for bx in range(c.gw):
                xs = [min(bx * 8 + i, c.cw - 1) for i in range(8)]
                blocks.append(J.fdct_quant([plane[y + x] - 128 for y in ys for x in xs], qt))
        c.blocks = blocks
    return fr


def jpeg_split(data):
    """(tables, image): SOI DQT DHT EOI, and the stream without its DQT and DHT segments (TN2 abbreviated form)."""
    tables = bytearray(b'\xFF\xD8')
    image = bytearray(b'\xFF\xD8')
    pos = 2
    while True:
        m = data[pos + 1]
        if m == 0xDA:
            image += data[pos:]
            break
        ln = struct.unpack_from('>H', data, pos + 2)[0]
        seg = data[pos:pos + 2 + ln]
        (tables if m in (0xDB, 0xC4) else image).extend(seg)
        pos += 2 + ln
    tables += b'\xFF\xD9'
    return bytes(tables), bytes(image)


_IDCT = [[(math.sqrt(0.5) if u == 0 else 1.0) * 0.5 * math.cos((2 * x + 1) * u * math.pi / 16) for x in range(8)]
         for u in range(8)]


def jpeg_ref_planes(fr):
    """Float inverse DCT of every block, +128, rounded, clamped: one plane per component (cw x ch)."""
    planes = []
    for c in fr.comps:
        qt = fr.qts[c.tq]
        plane = [0] * (c.cw * c.ch)
        for by in range(c.bh):
            for bx in range(c.bw):
                blk = c.blocks[by * c.gw + bx]
                f = [blk[n] * qt[n] for n in range(64)]
                g = [[sum(f[v * 8 + u] * _IDCT[u][x] for u in range(8)) for x in range(8)] for v in range(8)]
                for y in range(8):
                    yy = by * 8 + y
                    if yy >= c.ch:
                        break
                    for x in range(8):
                        xx = bx * 8 + x
                        if xx < c.cw:
                            s = sum(g[v][x] * _IDCT[v][y] for v in range(8))
                            plane[yy * c.cw + xx] = clamp(rnd(s + 128), 0, 255)
        planes.append(plane)
    return planes


def upsample(plane, cw, ch, w, h, fh, fv, bilinear=False):
    """Component plane (fh x fv times smaller) to w x h: repeated, or bilinear between sample centres."""
    if fh == 1 and fv == 1:
        return plane[:]
    out = [0] * (w * h)
    for y in range(h):
        for x in range(w):
            if not bilinear:
                out[y * w + x] = plane[min(y // fv, ch - 1) * cw + min(x // fh, cw - 1)]
                continue
            sx = clamp((x + 0.5) / fh - 0.5, 0, cw - 1)
            sy = clamp((y + 0.5) / fv - 0.5, 0, ch - 1)
            x0, y0 = int(sx), int(sy)
            x1, y1 = min(x0 + 1, cw - 1), min(y0 + 1, ch - 1)
            ax, ay = sx - x0, sy - y0
            top = plane[y0 * cw + x0] * (1 - ax) + plane[y0 * cw + x1] * ax
            bot = plane[y1 * cw + x0] * (1 - ax) + plane[y1 * cw + x1] * ax
            out[y * w + x] = top * (1 - ay) + bot * ay
    return out


# ------------------------------------------------------------------------------------------------ ICC profiles

def _s15(v):
    return struct.pack('>i', rnd(v * 65536))


def _xyz_tag(x, y, z):
    return b'XYZ ' + bytes(4) + _s15(x) + _s15(y) + _s15(z)


def _curv(gamma):
    return b'curv' + bytes(4) + struct.pack('>IH', 1, rnd(gamma * 256)) + bytes(2)


def _desc_v2(text):
    a = text.encode('ascii') + b'\x00'
    return b'desc' + bytes(4) + struct.pack('>I', len(a)) + a + struct.pack('>II', 0, 0) + struct.pack('>HB', 0, 0) \
        + bytes(67)


def _text_v2(text):
    return b'text' + bytes(4) + text.encode('ascii') + b'\x00'


def _mluc(text):
    u = text.encode('utf-16-be')
    return b'mluc' + bytes(4) + struct.pack('>II', 1, 12) + b'enUS' + struct.pack('>II', len(u), 28) + u


def icc_profile(kind='rgb'):
    """ICC.1: rgb = a v2.1 display profile (sRGB-like D50 colorants, gamma 2.2 curves, D65 media white);
    grey = a v4.3 display profile (gamma 2.2 kTRC, D50 white) with its MD5 profile ID."""
    if kind == 'rgb':
        version, space = 0x02100000, b'RGB '
        trc = _curv(2.2)
        tags = [(b'desc', _desc_v2('GVG test RGB')), (b'cprt', _text_v2('No copyright, test data')),
                (b'wtpt', _xyz_tag(*D65)), (b'rXYZ', _xyz_tag(0.4361, 0.2225, 0.0139)),
                (b'gXYZ', _xyz_tag(0.3851, 0.7169, 0.0971)), (b'bXYZ', _xyz_tag(0.1431, 0.0606, 0.7141)),
                (b'rTRC', trc), (b'gTRC', trc), (b'bTRC', trc)]
    else:
        version, space = 0x04300000, b'GRAY'
        tags = [(b'desc', _mluc('GVG test grey')), (b'cprt', _mluc('No copyright, test data')),
                (b'wtpt', _xyz_tag(*D50)), (b'kTRC', _curv(2.2))]
    table = bytearray(struct.pack('>I', len(tags)))
    body = bytearray()
    pos = 128 + 4 + 12 * len(tags)
    placed = {}
    for sig, data in tags:
        if id(data) in placed:                  # shared data (the three TRCs)
            off, ln = placed[id(data)]
        else:
            off, ln = pos + len(body), len(data)
            body += data
            while len(body) % 4:
                body.append(0)
            placed[id(data)] = (off, ln)
        table += sig + struct.pack('>II', off, ln)
    size = 128 + len(table) + len(body)
    head = bytearray(128)
    struct.pack_into('>I', head, 0, size)
    struct.pack_into('>I', head, 8, version)
    head[12:16] = b'mntr'
    head[16:20] = space
    head[20:24] = b'XYZ '
    struct.pack_into('>6H', head, 24, 2026, 11, 28, 12, 0, 0)
    head[36:40] = b'acsp'
    head[68:80] = _s15(D50[0]) + _s15(D50[1]) + _s15(D50[2])
    prof = bytearray(head + table + body)
    if version >= 0x04000000:
        tmp = bytearray(prof)
        tmp[44:48] = bytes(4)
        tmp[64:68] = bytes(4)
        tmp[84:100] = bytes(16)
        prof[84:100] = hashlib.md5(bytes(tmp)).digest()
    return bytes(prof)


# ------------------------------------------------------------------------------------------------ pages

class Page:
    """One image (IFD) as stored. samples: interleaved stored values (signed ints for SampleFormat 2 and for
    CIELab a*/b*, floats for SampleFormat 3). ycc: dict(sub, pos, coef, refbw, Y, Cb, Cr) for uncompressed/LZW
    YCbCr; jpeg: dict(sampling, quality, tables, restart, jfif, src) for compression 7."""
    def __init__(self, w, h, **kw):
        self.w, self.h = w, h
        self.photometric = 1
        self.spp = 1
        self.bps = 8
        self.sf = 1
        self.extras = []
        self.planar = 1
        self.compression = 1
        self.predictor = 1
        self.fillorder = 1
        self.layout = ('strips', None)          # ('strips', rps | None (about 8 KB) | 'one' (no tag)) / ('tiles', tw, th)
        self.samples = None
        self.colormap = None
        self.ycc = None
        self.jpeg = None
        self.ccitt = {}
        self.lzw = {}
        self.packbits = 'std'
        self.noop_every = 0
        self.zlevel = 6
        self.pad = 'junk'
        self.orientation = None
        self.icc = None
        self.inkset = None
        self.extra_tags = []
        self.omit = set()
        self.short = set()                      # tags written as SHORT instead of LONG
        self.res = True
        self.sub = []
        self.exif = False
        self.newsub = None
        self.pagenum = None
        self.ifd_opts = {}
        for k, v in kw.items():
            if not hasattr(self, k):
                raise TypeError('unknown page option ' + k)
            setattr(self, k, v)
        self.expected_override = None

    def rps(self):
        kind = self.layout[0]
        if kind != 'strips':
            return None
        r = self.layout[1]
        if r is None:
            spp = 1 if self.planar == 2 else self.spp
            row = cdiv(self.w * spp * self.bps, 8)
            r = max(1, 8192 // max(1, row))
            if self.ycc:
                r = max(self.ycc['sub'][1], r // self.ycc['sub'][1] * self.ycc['sub'][1])
            if self.jpeg:
                r = max(16, r // 16 * 16)
            return min(r, self.h)
        if r in ('one', 'big'):
            return self.h
        return r


def sample_at(p, x, y, c):
    if x < p.w and y < p.h:
        return p.samples[(y * p.w + x) * p.spp + c]
    if p.pad == 'edge' or p.sf == 3:
        return p.samples[(min(y, p.h - 1) * p.w + min(x, p.w - 1)) * p.spp + c]
    if p.bps == 1:
        return (x + y) & 1
    mx = (1 << p.bps) - 1
    v = (x * 37 + y * 11 + c * 101) % (mx + 1)
    if p.sf == 2 or (p.photometric == 8 and c > 0):
        v -= (mx + 1) >> 1
    return v


def row_vals(p, plane, y, x0, cw):
    spp = p.spp
    if y < p.h and x0 + cw <= p.w:
        base = (y * p.w + x0) * spp
        if plane is None:
            return p.samples[base:base + cw * spp]
        return p.samples[base + plane:base + cw * spp:spp]
    cs = range(spp) if plane is None else (plane,)
    return [sample_at(p, x, y, c) for x in range(x0, x0 + cw) for c in cs]


def chunk_geometry(p):
    """(plane, x0, y0, width, rows) per strip or tile, in TIFF order (planes outermost)."""
    planes = list(range(p.spp)) if p.planar == 2 else [None]
    out = []
    if p.layout[0] == 'tiles':
        tw, th = p.layout[1], p.layout[2]
        for pl in planes:
            for ty in range(cdiv(p.h, th)):
                for tx in range(cdiv(p.w, tw)):
                    out.append((pl, tx * tw, ty * th, tw, th))
    else:
        r = p.rps()
        for pl in planes:
            for s in range(cdiv(p.h, r)):
                out.append((pl, 0, s * r, p.w, min(r, p.h - s * r)))
    return out


def raw_chunk(p, plane, x0, y0, cw, nrows, e):
    stride = p.spp if plane is None else 1
    out = bytearray()
    for y in range(y0, y0 + nrows):
        vals = row_vals(p, plane, y, x0, cw)
        if p.predictor == 3:
            out += fpdiff(vals, stride, p.bps)
            continue
        if p.predictor == 2:
            vals = hdiff(vals, stride, p.bps)
        out += pack_row(vals, p.bps, p.sf, e)
    return bytes(out)


def ycc_raw_chunk(p, plane, x0, y0, cw, nrows):
    """Uncompressed YCbCr: chunky data units (sv rows of sh Y samples, Cb, Cr) or, planar, one plane (chroma planes
    subsampled, rps / sv chroma rows per strip). Outside the image the nearest sample repeats."""
    yc = p.ycc
    sh, sv = yc['sub']
    w, h = p.w, p.h
    cwid, chgt = cdiv(w, sh), cdiv(h, sv)
    Y, Cb, Cr = yc['Y'], yc['Cb'], yc['Cr']

    def ys(x, y):
        return Y[min(y, h - 1) * w + min(x, w - 1)]

    def cs(pl, x, y):
        return pl[min(y, chgt - 1) * cwid + min(x, cwid - 1)]
    out = bytearray()
    if plane is None:
        for gy in range(y0, y0 + nrows, sv):
            for gx in range(x0, x0 + cw, sh):
                for yy in range(gy, gy + sv):
                    for xx in range(gx, gx + sh):
                        out.append(ys(xx, yy))
                out.append(cs(Cb, gx // sh, gy // sv))
                out.append(cs(Cr, gx // sh, gy // sv))
        return bytes(out)
    if plane == 0:
        for yy in range(y0, y0 + nrows):
            out += bytes(ys(xx, yy) for xx in range(x0, x0 + cw))
        return bytes(out)
    pl = Cb if plane == 1 else Cr
    for yy in range(y0 // sv, cdiv(y0 + nrows, sv)):
        out += bytes(cs(pl, xx, yy) for xx in range(x0 // sh, cdiv(x0 + cw, sh)))
    return bytes(out)


def compress_chunk(p, raw, rows):
    c = p.compression
    if c == 1:
        return raw
    if c == 32773:
        return packbits(raw, len(raw) // rows if rows else len(raw), p.packbits, p.noop_every)
    if c == 5:
        return lzw_encode(raw, **p.lzw)
    if c in (8, 32946):
        return zlib.compress(raw, p.zlevel)
    raise ValueError('compression %d not handled here' % c)


def page_chunks(p, e):
    """Compressed chunks, extra tags (JPEGTables), and the JPEG sidecar (or None)."""
    chunks, tags = [], []
    if p.jpeg:
        return jpeg_chunks(p, e)
    for k, (pl, x0, y0, cw, nrows) in enumerate(chunk_geometry(p)):
        if p.compression in (2, 3, 4):
            rows = [row_vals(p, pl, y, x0, cw) for y in range(y0, y0 + nrows)]
            opt = dict(p.ccitt)
            if opt.get('corrupt') and opt['corrupt'][0] == k:
                opt['corrupt_row'] = opt['corrupt'][1]
            data = ccitt_encode(rows, cw, p.compression, opt)
        else:
            raw = ycc_raw_chunk(p, pl, x0, y0, cw, nrows) if p.ycc else raw_chunk(p, pl, x0, y0, cw, nrows, e)
            data = compress_chunk(p, raw, nrows)
        if p.fillorder == 2:
            data = reverse_bits(data)
        chunks.append(data)
    return chunks, tags, None


def jpeg_chunks(p, e):
    """TN2: one baseline JPEG per strip (SOF height = the strip's rows) or tile (TileWidth x TileLength, edges
    repeated); with tables, DQT and DHT go to JPEGTables and every segment is the abbreviated form."""
    jp = p.jpeg
    src = jp['src']                              # interleaved 8-bit samples in the photometric's own space (RGB for 6)
    nsrc = 1 if p.photometric == 1 else 4 if p.photometric == 5 else 3
    sampling = jp['sampling']
    w, h = p.w, p.h
    rgba = [0] * (w * h * 4)
    alt = [0] * (w * h * 4)
    chunks = []
    tables = None
    for pl, x0, y0, cw, nrows in chunk_geometry(p):
        px = []
        for y in range(y0, y0 + nrows):
            yy = min(y, h - 1)
            for x in range(x0, x0 + cw):
                xx = min(x, w - 1)
                b = (yy * w + xx) * nsrc
                px.append(src[b:b + nsrc])
        if p.photometric == 6:
            rgb = bytearray(v for t in px for v in t)
            planes = J.to_planes(rgb, 3)
        else:
            planes = [[t[c] for t in px] for c in range(nsrc)]
        fr = jpeg_frame(planes, cw, nrows, sampling, jp['quality'])
        data, _ = J.encode(fr, J.Opts(quality=jp['quality'], mode='base', huff='k', restart=jp.get('restart', 0),
                                      jfif=jp.get('jfif', False)))
        if jp.get('tables', True):
            t, data = jpeg_split(data)
            tables = tables or t
        chunks.append(data)
        dec = jpeg_ref_planes(fr)
        for mode, target in ((False, rgba), (True, alt)):
            full = [upsample(dec[i], fr.comps[i].cw, fr.comps[i].ch, cw, nrows, fr.hmax // fr.comps[i].h,
                             fr.vmax // fr.comps[i].v, mode) for i in range(len(dec))]
            for y in range(nrows):
                if y0 + y >= h:
                    break
                for x in range(cw):
                    if x0 + x >= w:
                        break
                    i = y * cw + x
                    if p.photometric == 6:
                        r, g, b = ycc_to_rgb(full[0][i], full[1][i], full[2][i], LUMA_601, RBW_FULL)
                    elif p.photometric == 2:
                        r, g, b = (clamp(rnd(full[c][i]), 0, 255) for c in range(3))
                    elif p.photometric == 1:
                        r = g = b = clamp(rnd(full[0][i]), 0, 255)
                    else:
                        cc, mm, yv, kk = (clamp(rnd(full[c][i]), 0, 255) for c in range(4))
                        r, g, b = (rnd((255 - v) * (255 - kk) / 255) for v in (cc, mm, yv))
                    o = ((y0 + y) * w + x0 + x) * 4
                    target[o:o + 4] = (r, g, b, 255)
    tol = 2 + max(abs(a - b) for a, b in zip(rgba, alt))
    tags = [(JPEGTABLES, 7, tables)] if tables else []
    return chunks, tags, (8, rgba, tol)


# ------------------------------------------------------------------------------------------------ sidecar

def side_depth(p):
    if p.jpeg or p.ycc or p.sf == 3:
        return 8
    return 16 if p.bps > 8 else 8


def expected(p):
    """(depth, RGBA list) a decoder should give for page p, by the rules in the docstring."""
    if p.expected_override:
        return p.expected_override
    d = side_depth(p)
    md = (1 << d) - 1
    w, h = p.w, p.h
    out = [0] * (w * h * 4)
    if p.ycc:
        yc = p.ycc
        sh, sv = yc['sub']
        cwid = cdiv(w, sh)
        for y in range(h):
            for x in range(w):
                ci = (y // sv) * cwid + x // sh
                r, g, b = ycc_to_rgb(yc['Y'][y * w + x], yc['Cb'][ci], yc['Cr'][ci], yc['coef'], yc['refbw'])
                out[(y * w + x) * 4:(y * w + x) * 4 + 4] = (r, g, b, 255)
        return d, out
    spp, n = p.spp, p.bps
    ncol = spp - len(p.extras)
    ai = next((ncol + i for i, t in enumerate(p.extras) if t in (1, 2)), None)
    assoc = ai is not None and p.extras[ai - ncol] == 1
    mx = (1 << n) - 1
    half = 1 << (n - 1)
    s = p.samples
    for i in range(w * h):
        px = s[i * spp:(i + 1) * spp]
        o = i * 4
        if p.sf == 3:
            if p.photometric == 2:
                col = [rnd(srgb_curve(v) * 255) for v in px[:3]]
            else:
                v = srgb_curve(px[0])
                col = [rnd(v * 255)] * 3
                if p.photometric == 0:
                    col = [rnd(srgb_curve(1 - clamp(px[0], 0, 1)) * 255)] * 3
            a = rnd(clamp(px[ai], 0.0, 1.0) * 255) if ai is not None else 255
            out[o:o + 4] = col + [a]
            continue
        u = [v + half for v in px] if p.sf == 2 else list(px)
        if p.photometric == 8:
            if n == 8:
                L, a_, b_ = px[0] * 100 / 255, (px[1] if ncol > 1 else 0), (px[2] if ncol > 1 else 0)
            else:
                L, a_, b_ = px[0] * 100 / 65535, (px[1] / 256 if ncol > 1 else 0), (px[2] / 256 if ncol > 1 else 0)
            col = [rnd(c * md) for c in lab_to_unit_rgb(L, a_, b_)]
            alpha = md
        elif p.photometric == 3:
            cm = p.colormap
            k = 1 << n
            col = [cm[u[0]], cm[k + u[0]], cm[2 * k + u[0]]]
            col = [scale_int(c, 16, d) for c in col]
            alpha = md
        else:
            if p.photometric in (0, 1):
                g = u[0] if p.photometric == 1 else mx - u[0]
                src = [g, g, g]
            elif p.photometric == 2:
                src = u[:3]
            elif p.photometric == 5:
                c_, m_, y_, k_ = u[:4]
                src = [(mx - c_) * (mx - k_) / mx, (mx - m_) * (mx - k_) / mx, (mx - y_) * (mx - k_) / mx]
            else:
                raise ValueError('photometric %d' % p.photometric)
            if ai is not None:
                a_src = u[ai]
                alpha = scale_int(a_src, n, d)
            else:
                a_src, alpha = None, md
            if assoc:
                col = [0 if a_src == 0 else min(md, rnd(c * md / a_src)) for c in src]
            elif p.photometric == 5:
                col = [rnd(c * md / mx) for c in src]
            else:
                col = [scale_int(c, n, d) for c in src]
        out[o:o + 4] = col + [alpha]
    return d, out


def sidecar_bytes(w, h, d, rgba):
    head = struct.pack('<II', w, h)
    if d == 8:
        return head + bytes(rgba)
    return head + struct.pack('<%dH' % len(rgba), *rgba)


def clear_rows(rgba, w, y0, y1):
    for i in range(y0 * w * 4, y1 * w * 4):
        rgba[i] = 0


# ------------------------------------------------------------------------------------------------ IFD and file

class Ifd:
    def __init__(self):
        self.entries = {}                       # tag -> [type, values, count override, raw 4/8-byte field]
        self.chunks = []
        self.chunk_tags = None
        self.off_type = 4
        self.cnt_type = 4
        self.subifds = []
        self.sub_type = 13
        self.exif = None
        self.omit_counts = False
        self.order = None
        self.gap = 0
        self.unsorted = False
        self.off_patch = {}
        self.cnt_patch = {}
        self.next_patch = None
        self.ifd_first = False

    def set(self, tag, typ, values):
        self.entries[tag] = [typ, values, None, None]

    def raw(self, tag, typ, count, field):
        self.entries[tag] = [typ, None, count, field]


def pack_values(typ, values, e):
    if isinstance(values, (bytes, bytearray)):
        return bytes(values)
    if typ in (5, 10):
        f = 'I' if typ == 5 else 'i'
        return b''.join(struct.pack(e + f + f, a, b) for a, b in values)
    return struct.pack(e + TYPE_FMT[typ] * len(values), *values)


def page_ifd(p, e, big):
    """The IFD for page p: entries, compressed chunks, sub-IFDs."""
    ifd = Ifd()
    chunks, ctags, jexp = page_chunks(p, e)
    if jexp:
        p.expected_override = (jexp[0], jexp[1])
        p.jpeg_tolerance = jexp[2]
    ifd.chunks = chunks

    def put(tag, typ, values):
        if tag not in p.omit:
            ifd.set(tag, typ, values)
    if p.newsub is not None:
        put(NEWSUBFILE, 4, [p.newsub])
    dim_t = 3 if WIDTH in p.short else 4
    put(WIDTH, dim_t, [p.w])
    put(LENGTH, dim_t, [p.h])
    put(BPS, 3, [p.bps] * p.spp)
    put(COMPRESSION, 3, [p.compression])
    put(PHOTOMETRIC, 3, [p.photometric])
    if p.fillorder != 1 or p.compression in (2, 3, 4):
        put(FILLORDER, 3, [p.fillorder])
    put(DESCRIPTION, 2, b'GVG TIFF decoder test\x00')
    if p.orientation is not None:
        put(ORIENTATION, 3, [p.orientation])
    put(SPP, 3, [p.spp])
    if p.res:
        put(XRES, 5, [(72, 1)])
        put(YRES, 5, [(72, 1)])
    if p.planar != 1 or p.spp > 1:
        put(PLANAR, 3, [p.planar])
    if p.compression == 3:
        put(T4OPTIONS, 4, [p.ccitt.get('t4', (1 if p.ccitt.get('2d') else 0) | (4 if p.ccitt.get('fill') else 0))])
    if p.compression == 4 and p.ccitt.get('t6tag'):
        put(T6OPTIONS, 4, [0])
    if p.res:
        put(RESUNIT, 3, [2])
    if p.pagenum is not None:
        put(PAGENUMBER, 3, list(p.pagenum))
    put(SOFTWARE, 2, b'tests/tiff_enc.py\x00')
    if p.predictor != 1:
        put(PREDICTOR, 3, [p.predictor])
    if p.colormap is not None:
        put(COLORMAP, 3, p.colormap)
    if p.layout[0] == 'tiles':
        tt = 3 if TILEWIDTH in p.short else 4
        put(TILEWIDTH, tt, [p.layout[1]])
        put(TILELENGTH, tt, [p.layout[2]])
        ifd.chunk_tags = (TILEOFFSETS, TILEBYTECOUNTS)
    else:
        if p.layout[1] == 'big':
            put(ROWSPERSTRIP, 4, [0xFFFFFFFF])
        elif p.layout[1] != 'one':
            put(ROWSPERSTRIP, 3 if ROWSPERSTRIP in p.short else 4, [p.rps()])
        ifd.chunk_tags = (STRIPOFFSETS, STRIPBYTECOUNTS)
    if p.inkset is not None:
        put(INKSET, 3, [p.inkset])
    if p.extras:
        put(EXTRASAMPLES, 3, list(p.extras))
    if p.sf != 1:
        put(SAMPLEFORMAT, 3, [p.sf] * p.spp)
    for tag, typ, values in ctags:
        put(tag, typ, values)
    yc = p.ycc
    if p.photometric == 6:
        info = yc or p.jpeg
        if info.get('coef') and info['coef'] != LUMA_601 or info.get('coef_tag'):
            put(YCBCRCOEFFICIENTS, 5, list(info.get('coef') or LUMA_601))
        sub = yc['sub'] if yc else (p.jpeg['sampling'][0][0], p.jpeg['sampling'][0][1])
        if not info.get('no_sub_tag'):
            put(YCBCRSUBSAMPLING, 3, list(sub))
        if info.get('pos'):
            put(YCBCRPOSITIONING, 3, [info['pos']])
        if not info.get('no_refbw'):
            put(REFBLACKWHITE, 5, list(info.get('refbw') or RBW_FULL))
    if p.icc:
        put(ICCPROFILE, 7, p.icc)
    for tag, typ, values in p.extra_tags:
        ifd.set(tag, typ, values)
    if big:
        ifd.off_type = ifd.cnt_type = 16
        ifd.sub_type = 18
    for k, v in p.ifd_opts.items():
        setattr(ifd, k, v)
    for s in p.sub:
        ifd.subifds.append(page_ifd(s, e, big))
    if p.exif:
        ex = Ifd()
        ex.set(0x9000, 7, b'0231')
        ex.set(0xA002, 4, [p.w])
        ex.set(0xA003, 4, [p.h])
        ifd.exif = ex
    return ifd


def build_file(chain, order='II', big=False, header=None):
    """Lay out header, chunks and IFDs (each IFD after its chunks, or before them with ifd_first), fill in offsets,
    serialise. chain: main IFDs in order. Values start on word (BigTIFF: 8-byte) boundaries."""
    e = '<' if order == 'II' else '>'
    al = 8 if big else 2
    inline = 8 if big else 4
    offt = 'Q' if big else 'I'
    items = []

    def visit(ifd):
        n = len(ifd.chunks)
        if ifd.chunk_tags:
            ifd.set(ifd.chunk_tags[0], ifd.off_type, [0] * n)
            if not ifd.omit_counts:
                ifd.set(ifd.chunk_tags[1], ifd.cnt_type, [len(c) for c in ifd.chunks])
            elif ifd.chunk_tags[1] in ifd.entries:
                del ifd.entries[ifd.chunk_tags[1]]
        if ifd.subifds:
            ifd.set(SUBIFDS, ifd.sub_type, [0] * len(ifd.subifds))
        if ifd.exif:
            ifd.set(EXIFIFD, 4, [0])
        for tag, (typ, cnt, field) in getattr(ifd, 'post_raw', {}).items():
            ifd.raw(tag, typ, cnt, field)
        order_ = ifd.order or list(range(n))
        if ifd.ifd_first:
            items.append(('ifd', ifd, None))
        for i in order_:
            items.append(('chunk', ifd, i))
        if not ifd.ifd_first:
            items.append(('ifd', ifd, None))
        for s in ifd.subifds:
            visit(s)
        if ifd.exif:
            visit(ifd.exif)
    for ifd in chain:
        visit(ifd)

    def serialise(ifd, base, nxt):
        tags = sorted(ifd.entries, reverse=bool(ifd.unsorted))
        n = len(tags)
        hdr = (8 + 20 * n + 8) if big else (2 + 12 * n + 4)
        head = bytearray(struct.pack(e + ('Q' if big else 'H'), n))
        ext = bytearray()
        while (hdr + len(ext)) % al:
            ext.append(0)
        for tag in tags:
            typ, vals, cnt, raw = ifd.entries[tag]
            if raw is not None:
                field = bytes(raw)[:inline].ljust(inline, b'\x00')
            else:
                data = pack_values(typ, vals, e)
                cnt = cnt if cnt is not None else len(vals)
                if len(data) <= inline:
                    field = data.ljust(inline, b'\x00')
                else:
                    field = struct.pack(e + offt, base + hdr + len(ext))
                    ext += data
                    while (hdr + len(ext)) % al:
                        ext.append(0)
            head += struct.pack(e + 'HH', tag, typ) + struct.pack(e + offt, cnt) + field
        head += struct.pack(e + offt, nxt)
        return bytes(head + ext)

    pos = 16 if big else 8
    where = {}
    for kind, ifd, i in items:
        pos += -pos % al
        if kind == 'chunk':
            where[(id(ifd), i)] = pos
            pos += len(ifd.chunks[i]) + ifd.gap
        else:
            where[id(ifd)] = pos
            pos += len(serialise(ifd, 0, 0))
    total = pos

    def fill(ifd):
        if ifd.chunk_tags:
            offs = [where[(id(ifd), i)] for i in range(len(ifd.chunks))]
            for i, v in ifd.off_patch.items():
                offs[i] = total + 4096 + 512 * i if v == 'past_end' else v
            ifd.entries[ifd.chunk_tags[0]][1] = offs
            if not ifd.omit_counts:
                cnts = [len(c) for c in ifd.chunks]
                for i, v in ifd.cnt_patch.items():
                    cnts[i] = v
                ifd.entries[ifd.chunk_tags[1]][1] = cnts
        if ifd.subifds:
            ifd.entries[SUBIFDS][1] = [where[id(s)] for s in ifd.subifds]
            for s in ifd.subifds:
                fill(s)
        if ifd.exif:
            ifd.entries[EXIFIFD][1] = [where[id(ifd.exif)]]
    for ifd in chain:
        fill(ifd)
    buf = bytearray(total)
    if header is None:
        if big:
            header = (b'II' if order == 'II' else b'MM') + struct.pack(e + 'HHHQ', 43, 8, 0, where[id(chain[0])])
        else:
            header = (b'II' if order == 'II' else b'MM') + struct.pack(e + 'HI', 42, where[id(chain[0])])
    buf[:len(header)] = header

    def nxt_of(ifd, k, lst):
        if ifd.next_patch == 'self':
            return where[id(ifd)]
        if ifd.next_patch == 'first':
            return where[id(chain[0])]
        if isinstance(ifd.next_patch, int):
            return ifd.next_patch
        return where[id(lst[k + 1])] if lst is not None and k + 1 < len(lst) else 0

    def place(ifd, k, lst):
        blob = serialise(ifd, where[id(ifd)], nxt_of(ifd, k, lst))
        buf[where[id(ifd)]:where[id(ifd)] + len(blob)] = blob
        for i, c in enumerate(ifd.chunks):
            p0 = where[(id(ifd), i)]
            buf[p0:p0 + len(c)] = c
            if ifd.gap:
                buf[p0 + len(c):p0 + len(c) + ifd.gap] = bytes((0xA5 ^ (j & 0xFF)) for j in range(ifd.gap))
        for s in ifd.subifds:
            place(s, 0, None)
        if ifd.exif:
            place(ifd.exif, 0, None)
    for k, ifd in enumerate(chain):
        place(ifd, k, chain)
    return bytes(buf), where


# ------------------------------------------------------------------------------------------------ page builders

def premultiply(s, n, ncol, ai, bits):
    mx = (1 << bits) - 1
    for i in range(0, len(s), n):
        a = s[i + ai]
        for c in range(ncol):
            s[i + c] = rnd(s[i + c] * a / mx)
    return s


def grey(w, h, bps=8, seed=1, kind='mix', photometric=1, **kw):
    return Page(w, h, photometric=photometric, spp=1, bps=bps, samples=gen_int(w, h, 1, bps, seed, kind), **kw)


def bilevel(w, h, seed=1, kind='doc', photometric=0, **kw):
    return Page(w, h, photometric=photometric, spp=1, bps=1, samples=gen_bw(w, h, seed, kind), **kw)


def colour(w, h, bps=8, seed=1, extras=(), kind='mix', photometric=2, ncol=None, **kw):
    ncol = ncol or (4 if photometric == 5 else 1 if photometric in (0, 1) else 3)
    n = ncol + len(extras)
    s = gen_int(w, h, n, bps, seed, kind)
    alpha = [i for i, t in enumerate(extras) if t in (1, 2)]
    if alpha and extras[alpha[0]] == 1:
        premultiply(s, n, ncol, ncol + alpha[0], bps)
    return Page(w, h, photometric=photometric, spp=n, bps=bps, extras=list(extras), samples=s, **kw)


def palette(w, h, bps, seed=1, mult257=True, **kw):
    rng = _rng(seed + 99)
    k = 1 << bps
    cm = [rng.randrange(256) * 257 if mult257 else rng.randrange(65536) for _ in range(3 * k)]
    return Page(w, h, photometric=3, spp=1, bps=bps, samples=gen_int(w, h, 1, bps, seed), colormap=cm, **kw)


def lab(w, h, bps=8, seed=1, lonly=False, **kw):
    u = gen_unit(w, h, 3, seed)
    out = []
    for i in range(w * h):
        L, a, b = unit_rgb_to_lab(*u[3 * i:3 * i + 3])
        if bps == 8:
            q = [clamp(rnd(L * 255 / 100), 0, 255), clamp(rnd(a), -127, 127), clamp(rnd(b), -127, 127)]
        else:
            q = [clamp(rnd(L * 65535 / 100), 0, 65535), clamp(rnd(a * 256), -32768, 32767),
                 clamp(rnd(b * 256), -32768, 32767)]
        out += q[:1] if lonly else q
    return Page(w, h, photometric=8, spp=1 if lonly else 3, bps=bps, samples=out, **kw)


def flt(w, h, nch, bits, seed=1, extras=(), **kw):
    n = nch + len(extras)
    s = [float_stored(v, bits) for v in gen_float(w, h, n, seed)]
    return Page(w, h, photometric=2 if nch == 3 else 1, spp=n, bps=bits, sf=3, extras=list(extras), samples=s, **kw)


def sint(w, h, nch, bits, seed=1, **kw):
    s = [v - (1 << (bits - 1)) for v in gen_int(w, h, nch, bits, seed)]
    return Page(w, h, photometric=2 if nch == 3 else 1, spp=nch, bps=bits, sf=2, samples=s, **kw)


def ycc(w, h, sub, seed=1, coef=LUMA_601, refbw=RBW_FULL, pos=None, **kw):
    yopt = {k: kw.pop(k) for k in ('no_sub_tag', 'no_refbw', 'coef_tag') if k in kw}
    src = gen_int(w, h, 3, 8, seed)
    sh, sv = sub
    cwid, chgt = cdiv(w, sh), cdiv(h, sv)
    full = [rgb_to_ycc(src[3 * i], src[3 * i + 1], src[3 * i + 2], coef, refbw) for i in range(w * h)]
    Y = [clamp(rnd(f[0]), 0, 255) for f in full]
    Cb, Cr = [], []
    for cy in range(chgt):
        for cx in range(cwid):
            pts = [full[y * w + x] for y in range(cy * sv, min(h, cy * sv + sv)) for x in range(cx * sh, min(w, cx * sh + sh))]
            Cb.append(clamp(rnd(sum(f[1] for f in pts) / len(pts)), 0, 255))
            Cr.append(clamp(rnd(sum(f[2] for f in pts) / len(pts)), 0, 255))
    d = dict(sub=tuple(sub), pos=pos, coef=coef, refbw=refbw, Y=Y, Cb=Cb, Cr=Cr, **yopt)
    return Page(w, h, photometric=6, spp=3, bps=8, ycc=d, **kw)


def jpg(w, h, photometric=6, sampling=((2, 2), (1, 1), (1, 1)), seed=1, quality=75, kind=None, **kw):
    jopt = {k: kw.pop(k) for k in ('tables', 'restart', 'jfif', 'no_sub_tag', 'pos') if k in kw}
    nsrc = 1 if photometric == 1 else 4 if photometric == 5 else 3
    if photometric != 6:
        sampling = ((1, 1),) * nsrc
    sub = any(f != (1, 1) for f in sampling)
    src = gen_int(w, h, nsrc, 8, seed, kind or ('smooth' if sub else 'mix'))
    jd = dict(sampling=[tuple(s) for s in sampling], quality=quality, src=src, **jopt)
    return Page(w, h, photometric=photometric, spp=nsrc, bps=8, compression=7, jpeg=jd, samples=src, **kw)


# ------------------------------------------------------------------------------------------------ suite

def page_features(p, order, big, npages):
    f = [order] + (['bigtiff'] if big else [])
    if p.layout[0] == 'tiles':
        tw, th = p.layout[1], p.layout[2]
        f.append('tiles:%dx%d' % (tw, th))
        if p.w % tw or p.h % th:
            f.append('tiles-padded')
    else:
        r = p.rps()
        f.append('strips:%d' % cdiv(p.h, r))
        if p.h % r:
            f.append('last-strip-short')
        if p.layout[1] == 'one':
            f.append('no-rowsperstrip')
        if p.layout[1] == 'big':
            f.append('rowsperstrip-2^32-1')
    if p.ifd_opts.get('omit_counts'):
        f.append('no-bytecounts')
    if p.planar == 2:
        f.append('planar:2')
    f += ['compression:%d' % p.compression, 'photometric:%d' % p.photometric, 'bps:%d' % p.bps, 'spp:%d' % p.spp]
    if p.sf != 1:
        f.append('sampleformat:%d' % p.sf)
    if p.predictor != 1:
        f.append('predictor:%d' % p.predictor)
    if p.fillorder != 1:
        f.append('fillorder:2')
    if p.extras:
        f.append('extrasamples:' + ','.join(str(x) for x in p.extras))
    if p.orientation:
        f.append('orientation:%d' % p.orientation)
    if npages > 1:
        f.append('pages:%d' % npages)
    if p.icc:
        f.append('icc')
    if p.sub:
        f.append('subifds')
    if p.exif:
        f.append('exif-ifd')
    if p.colormap is not None and any(v % 257 for v in p.colormap):
        f.append('colormap-not-x257')
    if p.photometric == 5:
        f.append('inkset-tag' if p.inkset else 'no-inkset-tag')
    info = p.ycc or (p.jpeg if p.photometric == 6 else None)
    if info:
        sub = info['sub'] if p.ycc else info['sampling'][0]
        f.append('ycbcr-subsampling:%d,%d' % tuple(sub) + (' (default, no tag)' if info.get('no_sub_tag') else ''))
        if info.get('pos'):
            f.append('ycbcr-positioning:%d' % info['pos'])
        if info.get('coef') and info['coef'] != LUMA_601:
            f.append('ycbcr-coefficients:bt709')
        if info.get('refbw') == RBW_601:
            f.append('refbw:16-235/128-240')
        if info.get('no_refbw'):
            f.append('no-referenceblackwhite')
    if p.jpeg:
        f.append('jpegtables' if p.jpeg.get('tables', True) else 'jpeg-full-streams')
        if p.jpeg.get('restart'):
            f.append('jpeg-restart:%d' % p.jpeg['restart'])
        if p.jpeg.get('jfif'):
            f.append('jpeg-jfif-app0')
        f.append('jpeg-quality:%d' % p.jpeg['quality'])
    if p.compression == 3:
        c = p.ccitt
        f.append('t4options:%d' % ((1 if c.get('2d') else 0) | (4 if c.get('fill') else 0)))
        if c.get('2d'):
            f.append('g3-2d-k:%d' % c.get('k', 4))
        if c.get('rtc'):
            f.append('rtc')
    if p.compression == 4:
        if not p.ccitt.get('eofb', True):
            f.append('no-eofb')
        if p.ccitt.get('eofb_after') is not None:
            f.append('eofb-early')
    for k, v in p.lzw.items():
        if k != 'cut_codes' and v:
            f.append('lzw-%s%s' % (k.replace('_', '-'), '' if v is True else ':%s' % v))
    if p.compression == 32773:
        if p.packbits != 'std':
            f.append('packbits-' + p.packbits)
        if p.noop_every:
            f.append('packbits-noop')
    if p.compression in (8, 32946) and p.zlevel != 6:
        f.append('zlib-level:%d' % p.zlevel)
    if p.layout[0] == 'tiles' and p.pad == 'edge':
        f.append('tile-padding-repeated')
    return f


def auto_tolerance(p):
    t = 0
    if p.jpeg:
        t = max(t, p.jpeg_tolerance)
    if p.ycc or p.photometric == 8 or p.sf == 3:
        t = max(t, 1)
    alpha = [x for x in p.extras if x in (1, 2)]
    if alpha and alpha[0] == 1:
        t = max(t, 1)
    if p.colormap is not None and p.bps <= 8 and any(v % 257 for v in p.colormap):
        t = max(t, 1)
    return t


class Suite:
    def __init__(self, outdir, log=print):
        self.outdir = outdir
        self.cases = []
        self.names = set()
        self.log = log

    def add(self, name, pages, why, order='II', big=False, feats=(), expect='pixels', tol=None, mutate=None,
            exp_fn=None, npages=None, header=None, dims=None):
        if name in self.names:
            raise ValueError('duplicate case ' + name)
        self.names.add(name)
        pages = pages if isinstance(pages, list) else [pages]
        e = '<' if order == 'II' else '>'
        ifds = [page_ifd(p, e, big) for p in pages]
        data, where = build_file(ifds, order, big, header)
        if mutate:
            data = mutate(data, ifds, where)
        with open(os.path.join(self.outdir, name + '.tif'), 'wb') as fh:
            fh.write(data)
        p0 = pages[0]
        w, h = dims or (p0.w, p0.h)
        rec = dict(file=name + '.tif', features=page_features(p0, order, big, npages or len(pages)) + list(feats),
                   width=w, height=h, pages=npages or len(pages), orientation=p0.orientation or 1, expected=expect,
                   tolerance=0, why=why, icc=bool(p0.icc), bytes=len(data))
        if expect == 'pixels':
            d, rgba = expected(p0)
            rgba = list(rgba)
            if exp_fn:
                exp_fn(rgba, p0)
            side = name + ('.rgba' if d == 8 else '.rgba16')
            with open(os.path.join(self.outdir, side), 'wb') as fh:
                fh.write(sidecar_bytes(p0.w, p0.h, d, rgba))
            rec['sidecar'] = side
            rec['depth'] = d
            rec['tolerance'] = auto_tolerance(p0) if tol is None else tol
        else:
            rec['sidecar'] = None
        self.cases.append(rec)
        return rec


def _cut(n_keep):
    def m(data, ifds, where):
        return data[:n_keep(data, ifds, where)]
    return m


def build_suite(outdir, seed=1, log=print):
    os.makedirs(outdir, exist_ok=True)
    for f in os.listdir(outdir):
        if f.endswith(('.tif', '.rgba', '.rgba16')) or f == 'cases.json':
            os.remove(os.path.join(outdir, f))
    st = Suite(outdir, log)
    add = st.add
    S = seed * 1000

    # ---- bilevel, uncompressed
    add('bw_wiz_ii', bilevel(61, 45, S + 1), 'Bilevel, WhiteIsZero (1 bits black), rows padded to a byte.')
    add('bw_biz_mm', bilevel(61, 45, S + 2, photometric=1), 'Bilevel BlackIsZero (1 bits white).', order='MM')
    add('bw_w1', bilevel(1, 37, S + 3, 'noise'), 'Width 1: one bit per row, padded to a byte.')
    add('bw_w7', bilevel(7, 3, S + 4, 'noise', photometric=1), 'Width 7, three rows.')
    add('bw_w8', bilevel(8, 16, S + 5, 'checker'), 'Width 8: rows exactly one byte.')
    add('bw_w9', bilevel(9, 9, S + 6, 'noise'), 'Width 9: two bytes per row, 7 padding bits.')
    add('bw_w333_rps7', bilevel(333, 40, S + 7, layout=('strips', 7)), 'Width 333, 7 rows per strip.')
    add('bw_fillorder2_ii', bilevel(61, 45, S + 8, fillorder=2),
        'FillOrder 2: pixel 0 in the low-order bit of each byte (TIFF 6.0, FillOrder).')
    add('bw_fillorder2_mm', bilevel(61, 45, S + 9, photometric=1, fillorder=2), 'FillOrder 2, BlackIsZero.',
        order='MM')

    # ---- greyscale, uncompressed
    for bps in (2, 4, 8, 16):
        for order in ('II', 'MM'):
            add('grey%d_%s' % (bps, order.lower()), grey(61, 45, bps, S + 10 + bps + (order == 'MM')),
                'BlackIsZero, %d bits per sample.' % bps, order=order)
    add('grey4_wiz', grey(61, 45, 4, S + 20, photometric=0), 'WhiteIsZero, 4 bits: 0 is white.')
    add('grey8_wiz', grey(61, 45, 8, S + 21, photometric=0), 'WhiteIsZero, 8 bits.')
    add('grey16_wiz_mm', grey(61, 45, 16, S + 22, photometric=0), 'WhiteIsZero, 16 bits.', order='MM')
    for bps, order in ((3, 'II'), (5, 'II'), (6, 'MM'), (7, 'II'), (10, 'II'), (10, 'MM'), (12, 'II'), (12, 'MM'),
                       (14, 'II')):
        add('grey%d_%s' % (bps, order.lower()), grey(61, 45, bps, S + 30 + bps),
            '%d bits per sample: an MSB-first bit stream per row, padded to a byte, in either byte order; '
            'sidecar scaled to %d bits.' % (bps, 8 if bps < 8 else 16), order=order)
    add('grey32_ii', grey(61, 45, 32, S + 50), '32-bit unsigned: sidecar 16 bits = round(v / 65537).')
    add('grey32_mm', grey(61, 45, 32, S + 51), '32-bit unsigned, big-endian.', order='MM')
    add('grey24_mm', grey(61, 45, 24, S + 52), '24-bit unsigned (3 bytes big-endian; only in MM, where the byte '
        'and bit-stream readings agree).', order='MM')

    # ---- palette
    for bps in (1, 2, 4, 8):
        add('pal%d_ii' % bps, palette(61, 45, bps, S + 60 + bps), 'Palette, %d-bit indices; ColorMap entries are '
            'multiples of 257.' % bps)
    add('pal4_mm', palette(61, 45, 4, S + 66), 'Palette, 4-bit, big-endian ColorMap.', order='MM')
    add('pal8_mm', palette(61, 45, 8, S + 67), 'Palette, 8-bit, big-endian.', order='MM')
    add('pal8_any16', palette(61, 45, 8, S + 68, mult257=False), 'ColorMap entries that are not multiples of 257: '
        'sidecar round(v * 255 / 65535); v >> 8 is within the tolerance.')
    add('pal16_ii', palette(40, 30, 16, S + 69), '16-bit palette indices (65536-entry ColorMap); sidecar .rgba16 '
        'with the ColorMap values as they are.')

    # ---- RGB
    for bps in (8, 16):
        for order in ('II', 'MM'):
            for planar in (1, 2):
                add('rgb%d_%s%s' % (bps, order.lower(), '_planar' if planar == 2 else ''),
                    colour(61, 45, bps, S + 70 + bps + planar * 3 + (order == 'MM'), planar=planar),
                    'RGB, %d bits, %s.' % (bps, 'chunky' if planar == 1 else 'PlanarConfiguration 2 (strips of the R '
                                           'plane, then G, then B)'), order=order)
    add('rgb4_ii', colour(61, 45, 4, S + 80), 'RGB, 4 bits per sample, packed across sample boundaries.')
    add('rgb2_ii', colour(61, 45, 2, S + 81), 'RGB, 2 bits per sample.')
    add('rgb1_ii', colour(61, 45, 1, S + 82), 'RGB, 1 bit per sample (8 colours).')
    add('rgb4_planar_mm', colour(61, 45, 4, S + 83, planar=2), 'RGB 4-bit planar: each plane row padded to a byte.',
        order='MM')
    add('rgb12_ii', colour(61, 45, 12, S + 84), 'RGB 12-bit chunky (bit stream), sidecar 16-bit.')
    add('rgb10_planar_mm', colour(61, 45, 10, S + 85, planar=2), 'RGB 10-bit planar.', order='MM')
    add('rgb32_ii', colour(61, 45, 32, S + 86), 'RGB 32-bit unsigned.')

    # ---- extra samples
    add('rgba8_unassoc', colour(61, 45, 8, S + 90, extras=[2]), 'ExtraSamples 2: unassociated alpha, as is.')
    add('rgba8_assoc_mm', colour(61, 45, 8, S + 91, extras=[1]), 'ExtraSamples 1: associated (premultiplied) '
        'alpha; colours divided back, colour 0 where alpha is 0.', order='MM')
    add('rgba8_unspec', colour(61, 45, 8, S + 92, extras=[0]), 'ExtraSamples 0: unspecified, ignored (opaque).')
    add('rgba16_unassoc_mm', colour(61, 45, 16, S + 93, extras=[2]), 'RGBA 16-bit unassociated.', order='MM')
    add('rgba16_assoc', colour(61, 45, 16, S + 94, extras=[1]), 'RGBA 16-bit associated alpha.')
    add('ga8_unassoc', colour(61, 45, 8, S + 95, extras=[2], photometric=1), 'Grey + unassociated alpha.')
    add('ga16_assoc_mm', colour(61, 45, 16, S + 96, extras=[1], photometric=1), 'Grey 16-bit + associated alpha.',
        order='MM')
    add('ga4_unassoc', colour(61, 45, 4, S + 97, extras=[2], photometric=1), 'Grey + alpha, 4 bits each.')
    add('rgb_extra_2_0', colour(61, 45, 8, S + 98, extras=[2, 0]), 'Two extra samples: alpha, then unspecified '
        '(skipped).')
    add('rgb_extra_0_2', colour(61, 45, 8, S + 99, extras=[0, 2]), 'Two extra samples: unspecified, then alpha; the '
        'first extra sample that is alpha is used.')
    add('rgb_extra_0_0', colour(61, 45, 8, S + 100, extras=[0, 0]), 'Two unspecified extra samples: opaque.')
    add('rgba8_unassoc_planar', colour(61, 45, 8, S + 101, extras=[2], planar=2), 'RGBA planar, unassociated.')
    add('rgba8_assoc_planar_mm', colour(61, 45, 8, S + 102, extras=[1], planar=2), 'RGBA planar, associated.',
        order='MM')

    # ---- CMYK
    add('cmyk8_ii', colour(61, 45, 8, S + 110, photometric=5, inkset=1), 'Separated CMYK, InkSet 1; sidecar '
        'R = round((255 - C)(255 - K) / 255) etc.')
    add('cmyk8_planar_mm', colour(61, 45, 8, S + 111, photometric=5, planar=2), 'CMYK planar, no InkSet tag '
        '(default 1).', order='MM')
    add('cmyk16_ii', colour(61, 45, 16, S + 112, photometric=5, inkset=1), 'CMYK 16-bit.')
    add('cmyk16_mm', colour(61, 45, 16, S + 113, photometric=5), 'CMYK 16-bit big-endian.', order='MM')
    add('cmyka8_ii', colour(61, 45, 8, S + 114, photometric=5, extras=[2], inkset=1), 'CMYK + unassociated alpha.')

    # ---- YCbCr, uncompressed
    add('ycc11', ycc(64, 48, (1, 1), S + 120, pos=1), 'YCbCr, no subsampling.')
    add('ycc21_pos2', ycc(64, 48, (2, 1), S + 121, pos=2), 'YCbCr 2x1 subsampling, cosited (sidecar repeats chroma '
        'either way).')
    add('ycc22', ycc(64, 48, (2, 2), S + 122, pos=1), 'YCbCr 2x2: data units of 4 Y, Cb, Cr.')
    add('ycc41_pos2', ycc(64, 48, (4, 1), S + 123, pos=2), 'YCbCr 4x1.')
    add('ycc42', ycc(64, 46, (4, 2), S + 124, pos=1, layout=('strips', 8)), 'YCbCr 4x2, 8 rows per strip.')
    add('ycc22_ccir', ycc(64, 48, (2, 2), S + 125, refbw=RBW_601), 'ReferenceBlackWhite 16/235, 128/240 (CCIR 601 '
        'footroom and headroom).')
    add('ycc21_bt709', ycc(64, 48, (2, 1), S + 126, coef=LUMA_709), 'YCbCrCoefficients of BT.709.')
    add('ycc22_default_sub', ycc(64, 48, (2, 2), S + 127, no_sub_tag=True), 'No YCbCrSubSampling tag: the default is '
        '(2,2) (TIFF 6.0 section 21).')
    add('ycc22_planar', ycc(64, 48, (2, 2), S + 128, planar=2, layout=('strips', 16)),
        'YCbCr 2x2 planar: chroma planes 32x24, each strip holding RowsPerStrip / 2 chroma rows (our reading; TIFF 6.0 '
        'says only that the chroma image is half as wide and high).')
    add('ycc11_planar_mm', ycc(64, 48, (1, 1), S + 129, planar=2), 'YCbCr planar, no subsampling.', order='MM')
    add('ycc22_tiles32', ycc(80, 48, (2, 2), S + 130, layout=('tiles', 32, 32)), 'YCbCr 2x2 in 32x32 tiles '
        '(edge tiles padded).')
    add('ycc42_mm', ycc(60, 44, (4, 2), S + 131, layout=('strips', 4)), 'YCbCr 4x2, MM, 4 rows per strip.',
        order='MM')
    add('ycc22_lzw', ycc(64, 48, (2, 2), S + 132, compression=5), 'YCbCr 2x2 data units, LZW.')
    add('ycc22_no_refbw', ycc(64, 48, (2, 2), S + 133, no_refbw=True), 'No ReferenceBlackWhite, which YCbCr '
        'requires: read as [0,255,128,255,128,255] (the spec default [0,255,0,255,0,255] is called inappropriate).')

    # ---- CIELab
    add('lab8_ii', lab(61, 45, 8, S + 140), 'CIELab 8-bit: L* 0..255 = 0..100, a* b* signed bytes; D50 white, '
        'Bradford to D65, sRGB.')
    add('lab8_mm', lab(61, 45, 8, S + 141), 'CIELab 8-bit, MM.', order='MM')
    add('lab8_planar', lab(61, 45, 8, S + 142, planar=2), 'CIELab 8-bit planar.')
    add('lab16_ii', lab(61, 45, 16, S + 143), 'CIELab 16-bit (our encoding: L* = v * 100 / 65535, a* b* = signed / '
        '256); sidecar 16-bit.')
    add('lab16_mm', lab(61, 45, 16, S + 144), 'CIELab 16-bit, MM.', order='MM')
    add('lab8_lonly', lab(61, 45, 8, S + 145, lonly=True), 'CIELab with one sample: L* only (TIFF 6.0 section 23).')

    # ---- floating point
    for nch, bits, order in ((1, 32, 'II'), (1, 32, 'MM'), (3, 32, 'II'), (3, 32, 'MM'), (1, 16, 'II'),
                             (3, 16, 'MM'), (1, 24, 'II'), (3, 24, 'MM'), (1, 64, 'MM'), (3, 64, 'II')):
        add('float%d_%s_%s' % (bits, 'rgb' if nch == 3 else 'grey', order.lower()),
            flt(61, 45, nch, bits, S + 150 + bits + nch + (order == 'MM')),
            'SampleFormat 3, %d-bit floats%s, linear light: clamped, sRGB curve.' %
            (bits, ' (TN3 24-bit: 1/7/16 bits, bias 63)' if bits == 24 else ' (IEEE half)' if bits == 16 else ''),
            order=order)
    add('float32_rgba_ii', flt(61, 45, 3, 32, S + 160, extras=[2]), 'Float RGBA: alpha clamped, no curve.')
    add('float32_rgb_planar_mm', flt(61, 45, 3, 32, S + 161, planar=2), 'Float RGB planar.', order='MM')
    for nch, bits, order, comp in ((1, 16, 'II', 8), (3, 16, 'MM', 8), (3, 24, 'II', 8), (1, 24, 'MM', 8),
                                   (3, 32, 'II', 8), (3, 32, 'MM', 8), (1, 32, 'II', 5), (3, 64, 'MM', 8)):
        add('float%d_%s_p3_%s_%s' % (bits, 'rgb' if nch == 3 else 'grey', 'lzw' if comp == 5 else 'zip',
                                     order.lower()),
            flt(61, 45, nch, bits, S + 170 + bits + nch + (order == 'MM'), predictor=3, compression=comp),
            'Predictor 3 (TN3): bytes regrouped most significant first (in either byte order), byte differences '
            'with stride SamplesPerPixel; %s.' % ('LZW' if comp == 5 else 'Deflate'), order=order)
    add('float32_rgb_p3_planar', flt(61, 45, 3, 32, S + 180, predictor=3, compression=8, planar=2),
        'Predictor 3 on planar data (stride 1).')
    add('float32_rgba_p3_tiles_mm', flt(61, 45, 3, 32, S + 181, extras=[2], predictor=3, compression=8,
                                        layout=('tiles', 32, 16)), 'Predictor 3 in tiles, RGBA.', order='MM')

    # ---- signed integers
    add('int8_grey', sint(61, 45, 1, 8, S + 190), 'SampleFormat 2, 8-bit: -128..127 to 0..255 (our mapping).')
    add('int16_grey_ii', sint(61, 45, 1, 16, S + 191), 'SampleFormat 2, 16-bit.')
    add('int16_grey_mm', sint(61, 45, 1, 16, S + 192), 'SampleFormat 2, 16-bit, MM.', order='MM')
    add('int16_rgb', sint(61, 45, 3, 16, S + 193), 'SampleFormat 2 RGB 16-bit.')
    add('int32_grey_mm', sint(61, 45, 1, 32, S + 194), 'SampleFormat 2, 32-bit.', order='MM')
    add('int16_grey_lzw_p2', sint(61, 45, 1, 16, S + 195, compression=5, predictor=2), 'Signed 16-bit with predictor '
        '2 (differences modulo 2^16) and LZW.')

    # ---- strips
    add('strips_one_no_rps', colour(61, 45, 8, S + 200, layout=('strips', 'one')), 'No RowsPerStrip tag: one strip '
        '(default 2^32 - 1).')
    add('strips_rps_max', grey(61, 45, 8, S + 201, layout=('strips', 'big')), 'RowsPerStrip 2^32 - 1 written out.')
    add('strips_rps1', grey(61, 45, 8, S + 202, layout=('strips', 1)), 'One row per strip (45 strips).')
    add('strips_rps8_short_last', colour(61, 45, 8, S + 203, layout=('strips', 8)), 'RowsPerStrip 8 does not divide '
        '45: the last strip has 5 rows.')
    add('strips_rps_eq_h', colour(61, 45, 8, S + 204, layout=('strips', 45)), 'RowsPerStrip equal to the height.')
    add('strips_rps_gt_h', grey(61, 45, 8, S + 205, layout=('strips', 1000)), 'RowsPerStrip larger than the height.')
    add('strips_reversed', colour(61, 45, 8, S + 206, layout=('strips', 6), ifd_opts=dict(order=list(range(8))[::-1]))
        , 'Strips stored in the file last first (offsets in any order are valid).')
    add('strips_no_bytecounts', colour(61, 45, 8, S + 207, layout=('strips', 10), ifd_opts=dict(omit_counts=True)),
        'No StripByteCounts (required, but for uncompressed data computable from the geometry): decode anyway.')
    add('strips_short_types', grey(61, 45, 8, S + 208, layout=('strips', 10), short={WIDTH, ROWSPERSTRIP},
                                    ifd_opts=dict(off_type=3, cnt_type=3)),
        'ImageWidth, ImageLength, RowsPerStrip, StripOffsets, StripByteCounts as SHORT.')
    add('strips_planar_many', colour(61, 45, 8, S + 209, planar=2, layout=('strips', 7)), 'Planar, 7 strips per plane.')
    add('strips_gaps', colour(61, 45, 8, S + 210, layout=('strips', 9), ifd_opts=dict(gap=37)),
        'Unused bytes between strips.')
    add('strips_ifd_first', colour(61, 45, 8, S + 211, layout=('strips', 9), ifd_opts=dict(ifd_first=True)),
        'IFD before the image data.')

    # ---- tiles
    add('tiles16_rgb8', colour(61, 45, 8, S + 220, layout=('tiles', 16, 16)), '16x16 tiles; edge tiles padded with '
        'junk the decoder must not show.')
    add('tiles32x16_grey8', grey(61, 45, 8, S + 221, layout=('tiles', 32, 16)), '32x16 tiles.')
    add('tiles16x48_rgb16_mm', colour(61, 45, 16, S + 222, layout=('tiles', 16, 48)), '16x48 tiles, 16-bit MM.',
        order='MM')
    add('tiles64_rgb8', colour(100, 75, 8, S + 223, layout=('tiles', 64, 64)), '64x64 tiles.')
    add('tiles128x32_grey8', grey(300, 100, 8, S + 224, layout=('tiles', 128, 32)), '128x32 tiles.')
    add('tiles256_grey8', grey(300, 260, 8, S + 225, layout=('tiles', 256, 256)), '256x256 tiles.')
    add('tiles48x80_rgb8', colour(100, 90, 8, S + 226, layout=('tiles', 48, 80)), 'Tiles 48x80 (not square).')
    add('tiles_bigger_than_image', colour(20, 10, 8, S + 227, layout=('tiles', 32, 32)), 'One 32x32 tile for a '
        '20x10 image.')
    add('tiles_exact', grey(64, 32, 8, S + 228, layout=('tiles', 32, 16)), 'Image an exact multiple of the tile.')
    add('tiles_planar_rgb8', colour(61, 45, 8, S + 229, planar=2, layout=('tiles', 32, 32)), 'Planar tiles: all R '
        'tiles, then G, then B.')
    add('tiles_bilevel', bilevel(61, 45, S + 230, layout=('tiles', 32, 16)), 'Bilevel tiles (rows of 4 bytes).')
    add('tiles_pal4', palette(61, 45, 4, S + 231, layout=('tiles', 16, 16)), '4-bit palette tiles.')
    add('tiles_short_edge', colour(61, 45, 8, S + 232, layout=('tiles', 16, 32), short={TILEWIDTH}, pad='edge'),
        'TileWidth/TileLength as SHORT; padding repeats the last row and column.')

    # ---- PackBits
    add('packbits_bw', bilevel(61, 45, S + 240, compression=32773), 'PackBits bilevel.')
    add('packbits_grey8', grey(61, 45, 8, S + 241, compression=32773), 'PackBits greyscale (runs and literals).')
    add('packbits_rgb8', colour(200, 60, 8, S + 242, compression=32773), 'PackBits RGB, rows wide enough for runs '
        'and literals of 128.')
    add('packbits_pal4', palette(61, 45, 4, S + 243, compression=32773), 'PackBits on 4-bit palette rows.')
    add('packbits_grey16_mm', grey(61, 45, 16, S + 244, compression=32773), 'PackBits on 16-bit big-endian bytes.',
        order='MM')
    add('packbits_noop', grey(61, 45, 8, S + 245, compression=32773, noop_every=3), 'PackBits with -128 no-op bytes '
        'between codes (TIFF 6.0: noop).')
    add('packbits_literal_only', colour(61, 45, 8, S + 246, compression=32773, packbits='literal'),
        'PackBits with literal runs only.')
    add('packbits_rep2', grey(61, 45, 8, S + 247, compression=32773, packbits='rep2'), 'PackBits with every 2-byte '
        'repeat as a replicate run.')
    add('packbits_tiles', colour(61, 45, 8, S + 248, compression=32773, layout=('tiles', 32, 32)), 'PackBits tiles.')
    add('packbits_planar', colour(61, 45, 8, S + 249, compression=32773, planar=2), 'PackBits planar RGB.')

    # ---- LZW
    add('lzw_grey8', grey(61, 45, 8, S + 250, compression=5), 'LZW greyscale.')
    add('lzw_grey8_p2', grey(61, 45, 8, S + 251, compression=5, predictor=2), 'LZW with predictor 2.')
    add('lzw_rgb8', colour(61, 45, 8, S + 252, compression=5), 'LZW RGB.')
    add('lzw_rgb8_p2', colour(61, 45, 8, S + 253, compression=5, predictor=2), 'LZW RGB, predictor 2 (stride 3).')
    add('lzw_rgb8_planar', colour(61, 45, 8, S + 254, compression=5, planar=2), 'LZW planar.')
    add('lzw_rgb8_planar_p2', colour(61, 45, 8, S + 255, compression=5, planar=2, predictor=2), 'LZW planar, '
        'predictor 2 (stride 1).')
    add('lzw_rgb16_p2_ii', colour(61, 45, 16, S + 256, compression=5, predictor=2), 'Predictor 2 on 16-bit samples.')
    add('lzw_rgb16_p2_mm', colour(61, 45, 16, S + 257, compression=5, predictor=2), 'Predictor 2 on 16-bit samples, '
        'MM.', order='MM')
    add('lzw_grey32_p2', grey(61, 45, 32, S + 258, compression=5, predictor=2), 'Predictor 2 on 32-bit samples.')
    add('lzw_noise_resets', colour(256, 256, 8, S + 259, kind='noise', compression=5, layout=('strips', 'one')),
        'Noise, one 196 KB strip: the table fills and ClearCode follows entry 4094 many times; 12-bit codes.')
    add('lzw_early_flush', colour(160, 120, 8, S + 260, kind='noise', compression=5, layout=('strips', 'one'),
                                  lzw=dict(early_flush=True)),
        'LZW writing the pending string as a 12-bit code right after entry 4093, then ClearCode (the other way '
        'TIFF 6.0 allows).')
    add('lzw_clear_every', grey(200, 100, 8, S + 261, compression=5, layout=('strips', 'one'),
                                lzw=dict(clear_every=600)), 'ClearCode every 600 entries (before the table is full).')
    add('lzw_bw', bilevel(61, 45, S + 262, compression=5), 'LZW bilevel.')
    add('lzw_pal8', palette(61, 45, 8, S + 263, compression=5), 'LZW palette.')
    add('lzw_grey4', grey(61, 45, 4, S + 264, compression=5), 'LZW 4-bit.')
    add('lzw_tiles_p2', colour(100, 75, 8, S + 265, compression=5, predictor=2, layout=('tiles', 64, 64)),
        'LZW tiles with predictor 2 (each tile row differenced from its own start).')
    add('lzw_cmyk8_p2', colour(61, 45, 8, S + 266, photometric=5, compression=5, predictor=2), 'LZW CMYK, '
        'predictor 2 (stride 4).')
    add('lzw_rgba8_p2', colour(61, 45, 8, S + 267, extras=[2], compression=5, predictor=2), 'LZW RGBA, predictor 2.')
    add('lzw_rgba16_p2_planar_mm', colour(61, 45, 16, S + 268, extras=[2], compression=5, predictor=2, planar=2),
        'LZW RGBA 16-bit planar, predictor 2, MM.', order='MM')

    # ---- Deflate
    add('zip_grey8', grey(61, 45, 8, S + 270, compression=8), 'Deflate (8).')
    add('zip_rgb8_p2', colour(61, 45, 8, S + 271, compression=8, predictor=2), 'Deflate, predictor 2.')
    add('zip_rgb16_p2_ii', colour(61, 45, 16, S + 272, compression=8, predictor=2), 'Deflate 16-bit, predictor 2.')
    add('zip_rgb16_p2_mm', colour(61, 45, 16, S + 273, compression=8, predictor=2), 'Deflate 16-bit, predictor 2, '
        'MM.', order='MM')
    add('zip_bw', bilevel(61, 45, S + 274, compression=8), 'Deflate bilevel.')
    add('zip_pal8', palette(61, 45, 8, S + 275, compression=8), 'Deflate palette.')
    add('zip_tiles_grey8', grey(100, 75, 8, S + 276, compression=8, layout=('tiles', 32, 32)), 'Deflate tiles.')
    add('zip_rgb8_planar_p2', colour(61, 45, 8, S + 277, compression=8, predictor=2, planar=2), 'Deflate planar, '
        'predictor 2.')
    add('zip_grey32_p2', grey(61, 45, 32, S + 278, compression=8, predictor=2), 'Deflate, predictor 2 on 32 bits.')
    add('zip_level0', colour(61, 45, 8, S + 279, compression=8, zlevel=0), 'Deflate with stored blocks only.')
    add('zip_level9', colour(61, 45, 8, S + 280, compression=8, zlevel=9), 'Deflate, level 9.')
    add('zip32946_grey8', grey(61, 45, 8, S + 281, compression=32946), 'The older Deflate code, 32946.')
    add('zip32946_rgb8_p2', colour(61, 45, 8, S + 282, compression=32946, predictor=2), '32946 with predictor 2.')

    # ---- CCITT
    def ccitt(name, w, h, comp, seedk, kind='doc', why='', opts=None, exp_fn=None, **kw):
        add(name, bilevel(w, h, S + seedk, kind, compression=comp, ccitt=opts or {}, **kw), why, exp_fn=exp_fn)

    def eofb_white(rgba, p):
        for i in range(30 * p.w * 4, p.w * p.h * 4):
            rgba[i] = 255
    ccitt('mh_doc', 61, 45, 2, 300, why='Modified Huffman (2): rows from byte boundaries, no EOLs.')
    ccitt('mh_w1', 1, 20, 2, 301, 'noise', 'MH, width 1.')
    ccitt('mh_w8', 8, 8, 2, 302, 'checker', 'MH, width 8.')
    ccitt('mh_doc_333', 333, 200, 2, 303, why='MH, 333 wide, 4 strips of 50 rows.', layout=('strips', 50))
    ccitt('mh_fax', 1728, 200, 2, 304, why='MH at fax width 1728 (make-up codes up to 1728).')
    ccitt('mh_wide', 5000, 16, 2, 305, 'wide', 'MH, 5000 wide: runs of 2624 and more use repeated 2560 make-up '
          'codes (T.4 4.1.1).')
    ccitt('mh_fillorder2', 61, 45, 2, 306, why='MH with FillOrder 2 (bits of each byte reversed).', fillorder=2)
    ccitt('mh_biz', 61, 45, 2, 307, why='MH with BlackIsZero: shows reversed (TIFF 6.0 section 10).', photometric=1)
    ccitt('mh_noise', 61, 45, 2, 308, 'noise', 'MH on noise (short runs).')
    ccitt('mh_black', 40, 10, 2, 309, 'black', 'MH, all black: each row a white run of 0 then a black run.')
    ccitt('g3_1d', 61, 45, 3, 310, why='Group 3 1D (T4Options 0): EOL before every row.')
    ccitt('g3_1d_rtc', 61, 45, 3, 311, why='Group 3 1D ending with RTC (6 EOLs).', opts=dict(rtc=True))
    ccitt('g3_1d_fill', 61, 45, 3, 312, why='T4Options 4: fill bits so every EOL ends on a byte boundary.',
          opts=dict(fill=True))
    ccitt('g3_1d_fill_rtc_fo2', 61, 45, 3, 313, why='Fill bits, RTC, FillOrder 2.', opts=dict(fill=True, rtc=True),
          fillorder=2)
    ccitt('g3_1d_strips', 333, 100, 3, 314, why='Group 3 1D, 10 rows per strip, each strip its own encoding.',
          layout=('strips', 10))
    ccitt('g3_1d_wide', 5000, 16, 3, 315, 'wide', 'Group 3 1D, 5000 wide.')
    ccitt('g3_2d_k2', 61, 45, 3, 316, why='Group 3 2D (T4Options 1), K = 2: tag bit after each EOL, 1D and 2D rows '
          'alternate.', opts={'2d': True, 'k': 2})
    ccitt('g3_2d_k4_rtc', 200, 100, 3, 317, why='Group 3 2D, K = 4, RTC (EOL+1 six times).',
          opts={'2d': True, 'k': 4, 'rtc': True})
    ccitt('g3_2d_fill', 200, 100, 3, 318, why='T4Options 5: 2D with fill bits.', opts={'2d': True, 'fill': True})
    ccitt('g3_2d_fill_rtc_strips', 333, 100, 3, 319, why='2D, fill bits, RTC, 16-row strips each starting 1D.',
          opts={'2d': True, 'fill': True, 'rtc': True, 'k': 4}, layout=('strips', 16))
    ccitt('g3_2d_fo2', 61, 45, 3, 320, why='2D with FillOrder 2.', opts={'2d': True}, fillorder=2)
    ccitt('g3_2d_noise', 61, 45, 3, 321, 'noise', '2D on noise (many horizontal modes).', opts={'2d': True, 'k': 3})
    ccitt('g3_2d_k1000', 200, 100, 3, 322, why='2D, only the first row 1D.', opts={'2d': True, 'k': 1000})
    ccitt('g4_doc', 61, 45, 4, 330, why='Group 4 (T.6): first row against an imaginary white row, EOFB.')
    ccitt('g4_w1', 1, 20, 4, 331, 'noise', 'Group 4, width 1.')
    ccitt('g4_w8', 8, 8, 4, 332, 'checker', 'Group 4, width 8.')
    ccitt('g4_noise', 61, 45, 4, 333, 'noise', 'Group 4 on noise.')
    ccitt('g4_checker', 64, 40, 4, 334, 'checker', 'Group 4 checkerboard (pass and vertical modes).')
    ccitt('g4_vlines', 61, 45, 4, 335, 'vlines', 'Group 4, vertical lines (V0 throughout).')
    ccitt('g4_white', 100, 30, 4, 336, 'white', 'Group 4, all white.')
    ccitt('g4_black', 100, 30, 4, 337, 'black', 'Group 4, all black.')
    ccitt('g4_fax', 1728, 1100, 4, 338, why='Group 4, a 1728 x 1100 page in strips of 128 rows.',
          layout=('strips', 128))
    ccitt('g4_wide', 5000, 16, 4, 339, 'wide', 'Group 4, 5000 wide (long horizontal-mode runs).')
    ccitt('g4_fo2', 61, 45, 4, 340, why='Group 4, FillOrder 2.', fillorder=2)
    ccitt('g4_biz', 61, 45, 4, 341, why='Group 4, BlackIsZero (reversed).', photometric=1)
    ccitt('g4_strips', 200, 100, 4, 342, why='Group 4, 16-row strips, each a separate encoding.',
          layout=('strips', 16))
    ccitt('g4_tiles', 150, 100, 4, 343, why='Group 4 in 64x64 tiles.', layout=('tiles', 64, 64))
    ccitt('g4_no_eofb', 61, 45, 4, 344, why='Group 4 without EOFB: readers stop after the rows they need.',
          opts=dict(eofb=False))
    ccitt('g4_eofb_early', 61, 45, 4, 345, why='EOFB after 30 of 45 rows: the missing rows are white (TIFF 6.0 '
          'section 11).', opts=dict(eofb_after=30), layout=('strips', 'one'), exp_fn=eofb_white)
    ccitt('g4_t6options', 61, 45, 4, 346, why='Group 4 with T6Options 0 written out.', opts=dict(t6tag=True))

    # ---- JPEG
    add('jpeg_grey_strips', jpg(61, 45, 1, seed=S + 350, layout=('strips', 16)), 'JPEG greyscale, 16-row strips, '
        'JPEGTables (abbreviated strips).')
    add('jpeg_grey_tiles', jpg(100, 75, 1, seed=S + 351, layout=('tiles', 32, 32)), 'JPEG greyscale in 32x32 tiles.')
    add('jpeg_ycc22_strips', jpg(61, 45, 6, seed=S + 352, layout=('strips', 16), pos=1), 'JPEG YCbCr 2x2, 16-row '
        'strips (last 13 rows: its SOF says 13).')
    add('jpeg_ycc21_strips', jpg(61, 45, 6, ((2, 1), (1, 1), (1, 1)), seed=S + 353, layout=('strips', 8)),
        'JPEG YCbCr 2x1, 8-row strips.')
    add('jpeg_ycc11', jpg(61, 45, 6, ((1, 1), (1, 1), (1, 1)), seed=S + 354, layout=('strips', 8)),
        'JPEG YCbCr without subsampling.')
    add('jpeg_rgb', jpg(61, 45, 2, seed=S + 355, layout=('strips', 16)), 'JPEG with Photometric RGB: the components '
        'are R, G, B (no colour conversion).')
    add('jpeg_ycc22_tiles', jpg(100, 75, 6, seed=S + 356, layout=('tiles', 32, 32)), 'JPEG YCbCr 2x2 in 32x32 tiles '
        '(edge tiles padded).')
    add('jpeg_ycc22_full_streams', jpg(61, 45, 6, seed=S + 357, layout=('strips', 16), tables=False),
        'No JPEGTables: every strip a complete interchange stream.')
    add('jpeg_ycc22_restart', jpg(61, 45, 6, seed=S + 358, layout=('strips', 16), restart=2), 'Restart interval 2 '
        'MCUs (DRI and RSTn in each strip).')
    add('jpeg_ycc22_jfif', jpg(61, 45, 6, seed=S + 359, layout=('strips', 16), jfif=True), 'A JFIF APP0 segment in '
        'every strip (TN2: readers ignore APPn).')
    add('jpeg_ycc22_mm', jpg(61, 45, 6, seed=S + 360, layout=('strips', 32)), 'JPEG in an MM file.', order='MM')
    add('jpeg_cmyk', jpg(61, 45, 5, seed=S + 361, layout=('strips', 16)), 'JPEG with four components, Photometric '
        'Separated (no Adobe marker, no inversion).')
    add('jpeg_grey_q95', jpg(61, 45, 1, seed=S + 362, quality=95, layout=('strips', 16)), 'JPEG grey, quality 95.')
    add('jpeg_ycc22_q30', jpg(61, 45, 6, seed=S + 363, quality=30, layout=('strips', 16)), 'JPEG YCbCr, quality 30.')
    add('jpeg_ycc22_one_strip', jpg(64, 48, 6, seed=S + 364, layout=('strips', 'one')), 'One strip, no RowsPerStrip.')

    # ---- orientation (sidecars as stored)
    for o in range(1, 9):
        add('orient%d' % o, colour(48, 32, 8, S + 370 + o, orientation=o), 'Orientation %d; the sidecar is the image '
            'as stored (not rotated).' % o)

    # ---- pages
    add('pages2', [colour(61, 45, 8, S + 380, newsub=2, pagenum=(0, 2)),
                   grey(30, 20, 8, S + 381, newsub=2, pagenum=(1, 2))], 'Two pages; the first is compared.')
    add('pages3_mixed_mm', [grey(61, 45, 8, S + 382, compression=5),
                            bilevel(200, 100, S + 383, compression=4),
                            colour(40, 30, 16, S + 384)], 'Three pages of different kinds.', order='MM')
    add('pages4_fax', [bilevel(1728, 300, S + 385 + i, compression=4, newsub=2, pagenum=(i, 4)) for i in range(4)],
        'Four Group 4 fax pages with PageNumber.')
    add('pages_reduced', [colour(61, 45, 8, S + 389), colour(30, 22, 8, S + 390, newsub=1)], 'A full image and a '
        'reduced-resolution one (NewSubfileType 1) after it.')

    # ---- ICC
    add('icc_rgb8', colour(61, 45, 8, S + 391, icc=icc_profile('rgb')), 'RGB with an ICC v2 matrix/TRC profile '
        '(tag 34675); sidecar without colour management.')
    add('icc_grey8_v4', grey(61, 45, 8, S + 392, icc=icc_profile('grey')), 'Grey with an ICC v4 grey TRC profile '
        '(MD5 profile ID).')
    add('icc_rgb16_mm', colour(61, 45, 16, S + 393, icc=icc_profile('rgb')), 'RGB 16-bit MM with a profile.',
        order='MM')
    add('icc_rgb8_lzw_tiles', colour(100, 75, 8, S + 394, icc=icc_profile('rgb'), compression=5, predictor=2,
                                     layout=('tiles', 32, 32)), 'Profile with LZW tiles.')

    # ---- SubIFDs
    add('subifds2', colour(61, 45, 8, S + 395, sub=[colour(30, 22, 8, S + 396, newsub=1),
                                                     grey(15, 11, 8, S + 397, newsub=1)]),
        'SubIFDs (type IFD) with two reduced images: ignored.')
    add('subifds_long', grey(61, 45, 8, S + 398, sub=[bilevel(30, 22, S + 399, newsub=1, compression=4)],
                             ifd_opts=dict(sub_type=4)), 'SubIFDs as LONG.')
    add('exif_ifd', colour(61, 45, 8, S + 400, exif=True, sub=[grey(20, 15, 8, S + 401, newsub=1)]),
        'An Exif IFD pointer (34665) and a SubIFD.')

    # ---- BigTIFF
    add('big_rgb8_ii', colour(61, 45, 8, S + 410, layout=('strips', 8)), 'BigTIFF: 16-byte header, 20-byte entries, '
        'LONG8 offsets.', big=True)
    add('big_grey16_mm', grey(61, 45, 16, S + 411, layout=('strips', 8)), 'BigTIFF MM.', order='MM', big=True)
    add('big_rgb8_tiles', colour(100, 75, 8, S + 412, layout=('tiles', 32, 32)), 'BigTIFF tiles.', big=True)
    add('big_lzw_p2', colour(61, 45, 8, S + 413, compression=5, predictor=2, layout=('strips', 5)), 'BigTIFF LZW.',
        big=True)
    add('big_zip_tiles_mm', colour(100, 75, 16, S + 414, compression=8, predictor=2, layout=('tiles', 64, 32)),
        'BigTIFF Deflate tiles MM.', order='MM', big=True)
    add('big_pages2', [colour(61, 45, 8, S + 415), grey(30, 20, 8, S + 416)], 'BigTIFF, two pages.', big=True)
    add('big_long_offsets', colour(61, 45, 8, S + 417, layout=('strips', 8), ifd_opts=dict(off_type=4, cnt_type=3)),
        'BigTIFF with StripOffsets as LONG and StripByteCounts as SHORT (both allowed).', big=True)
    add('big_subifds', colour(61, 45, 8, S + 418, sub=[grey(30, 22, 8, S + 419, newsub=1)]), 'BigTIFF SubIFDs (IFD8).',
        big=True)
    add('big_jpeg', jpg(61, 45, 6, seed=S + 420, layout=('strips', 16)), 'BigTIFF with JPEG strips.', big=True)
    add('big_g4_mm', bilevel(200, 100, S + 421, compression=4), 'BigTIFF Group 4.', order='MM', big=True)

    # ---- odd sizes and tags
    add('misc_1x1', colour(1, 1, 8, S + 430), '1x1 RGB.')
    add('misc_tall', grey(1, 2000, 8, S + 431), '1x2000.')
    add('misc_wide', grey(3000, 1, 8, S + 432), '3000x1.')
    add('misc_tag_types', grey(61, 45, 8, S + 433, extra_tags=[
        (65000, 6, [-1, 2, -3]), (65001, 8, [-30000, 30000]), (65002, 9, [-7, 123456789]),
        (65003, 10, [(-1, 3), (5, -7)]), (65004, 11, [1.5, -2.25]), (65005, 12, [math.pi]), (65006, 7, b'\x00\x01\x02'),
        (65007, 2, b'ascii text\x00'), (65008, 1, b'\x09\x08\x07\x06\x05')]),
        'Private tags of every TIFF 6.0 type (SBYTE, SSHORT, SLONG, SRATIONAL, FLOAT, DOUBLE, UNDEFINED): skipped.')

    # ---- broken files
    def clr(y0, y1):
        def f(rgba, p):
            clear_rows(rgba, p.w, y0, min(y1, p.h))
        return f
    add('broken_strip_past_end', colour(61, 45, 8, S + 440, layout=('strips', 8), ifd_opts=dict(off_patch={2: 'past_end'})),
        'Strip 2 (rows 16-23) starts past the end of the file: decode the other strips, rows 16-23 transparent black.',
        exp_fn=clr(16, 24), feats=['broken:strip-offset-past-end'])
    add('broken_all_strips_past_end', grey(61, 45, 8, S + 441, layout=('strips', 15),
                                           ifd_opts=dict(off_patch={0: 'past_end', 1: 'past_end', 2: 'past_end'})),
        'Every strip starts past the end of the file: nothing to show, refuse.', expect='refuse',
        feats=['broken:all-strips-past-end'])

    def keep_rows(rows, row_bytes):
        def n(data, ifds, where):
            return where[(id(ifds[0]), 0)] + rows * row_bytes
        return n
    add('broken_truncated_raw', grey(61, 45, 8, S + 442, layout=('strips', 'one'), ifd_opts=dict(ifd_first=True)),
        'The file ends after 30 of 45 rows of the only strip (StripByteCounts runs past the end): show rows 0-29, '
        'the rest transparent black.', mutate=_cut(keep_rows(30, 61)), exp_fn=clr(30, 45),
        feats=['broken:truncated'])
    pb = colour(61, 45, 8, S + 443, layout=('strips', 'one'), compression=32773, ifd_opts=dict(ifd_first=True))

    def pb_cut(data, ifds, where):
        k = 0
        for y in range(20):
            k += len(packbits_row(bytes(pb.samples[y * 183:(y + 1) * 183])))
        return data[:where[(id(ifds[0]), 0)] + k]
    add('broken_truncated_packbits', pb, 'PackBits strip cut after the codes of row 19: rows 0-19, the rest '
        'transparent black.', mutate=pb_cut, exp_fn=clr(20, 45), feats=['broken:truncated'])
    cuts = []
    lz = colour(61, 45, 8, S + 444, layout=('strips', 'one'), compression=5, lzw=dict(cut_codes=cuts),
                ifd_opts=dict(ifd_first=True))
    lz_rows = [0]

    def lz_cut(data, ifds, where):
        for bitpos, n in cuts:
            if n % 183 == 0 and 15 <= n // 183 <= 35:
                lz_rows[0] = n // 183
                return data[:where[(id(ifds[0]), 0)] + cdiv(bitpos, 8)]
        raise ValueError('no LZW code ends on a row boundary')
    rec = add('broken_truncated_lzw', lz, 'LZW strip cut right after the code that completes a row (no EOI): show the '
              'rows decoded, the rest transparent black.', mutate=lz_cut, feats=['broken:truncated'],
              exp_fn=lambda rgba, p: clear_rows(rgba, p.w, lz_rows[0], p.h))
    rec['why'] += ' (rows 0-%d)' % (lz_rows[0] - 1)
    add('broken_ifd_loop_self', grey(61, 45, 8, S + 445, ifd_opts=dict(next_patch='self')), 'IFD 0 names itself as '
        'the next IFD: one page; stop at the loop.', feats=['broken:ifd-loop'], npages=1)
    add('broken_ifd_loop_two', [colour(61, 45, 8, S + 446), grey(30, 20, 8, S + 447, ifd_opts=dict(next_patch='first'))],
        'IFD 1 points back to IFD 0: two pages, then stop.', feats=['broken:ifd-loop'])
    add('broken_unknown_compression', grey(61, 45, 8, S + 448, extra_tags=[(COMPRESSION, 3, [12345])]),
        'Compression 12345 (unknown): refuse.', expect='refuse', feats=['broken:unknown-compression'])
    add('broken_unknown_photometric', grey(61, 45, 8, S + 449, extra_tags=[(PHOTOMETRIC, 3, [99])]),
        'PhotometricInterpretation 99 (unknown): refuse.', expect='refuse', feats=['broken:unknown-photometric'])

    ov = grey(61, 45, 8, S + 450, layout=('strips', 'one'))
    ov.ifd_opts = dict(post_raw={STRIPOFFSETS: (4, 0x40000001, b'\x08\x00\x00\x00')})
    add('broken_count_overflow', ov, 'StripOffsets claims 0x40000001 LONGs (4 bytes when multiplied in 32 bits): the '
        'field cannot be in the file; refuse (do not wrap the size).', expect='refuse',
        feats=['broken:count-overflow'])
    ovb = grey(61, 45, 8, S + 451, layout=('strips', 'one'))
    ovb.ifd_opts = dict(post_raw={STRIPOFFSETS: (16, 0x2000000000000001, struct.pack('<Q', 16))})
    add('broken_count_overflow_big', ovb, 'BigTIFF StripOffsets claims 2^61 + 1 LONG8s (8 bytes when multiplied in '
        '64 bits): refuse.', expect='refuse', big=True, feats=['broken:count-overflow'])
    add('broken_huge_dims', grey(4, 4, 16, S + 452, extra_tags=[(WIDTH, 4, [65536]), (LENGTH, 4, [65536]),
                                                               (BPS, 3, [16, 16, 16, 16]), (SPP, 3, [4]),
                                                               (PHOTOMETRIC, 3, [2]), (EXTRASAMPLES, 3, [2])]),
        '65536 x 65536 RGBA 16-bit (32 GiB) with 32 bytes of data: refuse rather than allocate.', expect='refuse',
        dims=(65536, 65536), feats=['broken:huge-dimensions'])
    add('broken_zero_width', grey(61, 45, 8, S + 453, extra_tags=[(WIDTH, 4, [0])]), 'ImageWidth 0: refuse.',
        expect='refuse', dims=(0, 45), feats=['broken:zero-width'])
    add('broken_bytecount_huge', grey(61, 45, 8, S + 454, layout=('strips', 'one'),
                                      ifd_opts=dict(ifd_first=True, cnt_patch={0: 0xFFFFFFFF})),
        'StripByteCounts 0xFFFFFFFF for a strip that ends at the end of the file: use what is there (all rows).',
        feats=['broken:bytecount-past-end'])

    def ifd_past_end(data, ifds, where):
        return data[:4] + struct.pack('<I', len(data) + 64) + data[8:]
    add('broken_ifd_past_end', grey(61, 45, 8, S + 455), 'The header points past the end of the file: refuse.',
        expect='refuse', mutate=ifd_past_end, feats=['broken:ifd-offset-past-end'])

    def bad_magic(data, ifds, where):
        return data[:2] + struct.pack('<H', 41) + data[4:]
    add('broken_bad_magic', grey(61, 45, 8, S + 456), 'Version 41 instead of 42: not a TIFF, refuse.',
        expect='refuse', mutate=bad_magic, feats=['broken:bad-magic'])
    add('broken_tags_unsorted', colour(61, 45, 8, S + 457, ifd_opts=dict(unsorted=True)), 'IFD entries in '
        'descending order (TIFF requires ascending): read them anyway.', feats=['broken:tags-unsorted'])
    add('broken_g4_corrupt', bilevel(61, 45, S + 458, compression=4, layout=('strips', 15), ccitt=dict(corrupt=(1, 5))),
        'An invalid code word at the start of row 5 of strip 1 (rows 15-29): rows 15-19 decode, the rest of that strip '
        'transparent black ("abandon the segment", TIFF 6.0 section 11); strips 0 and 2 decode.',
        exp_fn=clr(20, 30), feats=['broken:ccitt-bad-code'])
    add('broken_no_width', grey(61, 45, 8, S + 459, omit={WIDTH}), 'No ImageWidth tag: refuse.', expect='refuse',
        feats=['broken:missing-imagewidth'])
    add('broken_palette_no_colormap', palette(61, 45, 8, S + 460, omit={COLORMAP}), 'Palette without ColorMap: '
        'refuse.', expect='refuse', feats=['broken:missing-colormap'])
    add('broken_bps_one_value', colour(61, 45, 8, S + 461, extra_tags=[(BPS, 3, [8])]), 'RGB with one BitsPerSample '
        'value instead of three: take it for every sample.', feats=['broken:bitspersample-count'])
    add('broken_extra_no_extrasamples', colour(61, 45, 8, S + 462, ncol=4, photometric=2), 'RGB with 4 samples and '
        'no ExtraSamples tag (which must be present): treat the fourth as unspecified, opaque.',
        feats=['broken:missing-extrasamples'])
    add('broken_ycc_odd_size', ycc(61, 45, (2, 2), S + 463, layout=('strips', 8)), 'YCbCr 2x2 with width and height '
        'not multiples of 2 (TIFF 6.0 requires them): the last data units in each row and the last row of units '
        'cover pixels outside the image; ignore those.', feats=['broken:ycbcr-size-not-multiple'])
    add('broken_subifd_loop', grey(61, 45, 8, S + 464, ifd_opts=dict(ifd_first=True, post_raw={
        SUBIFDS: (13, 1, b'\x08\x00\x00\x00')})), 'SubIFDs points back at IFD 0: ignore it.',
        feats=['broken:subifd-loop'])
    add('broken_lzw_no_eoi', colour(61, 45, 8, S + 465, compression=5, lzw=dict(no_eoi=True)),
        'LZW strips without EndOfInformation: stop at the end of the data.', feats=['broken:lzw-no-eoi'])
    odd = grey(61, 45, 8, S + 466, layout=('strips', 'one'), res=False, omit={DESCRIPTION, SOFTWARE})

    def odd_ifd(data, ifds, where):
        pos = where[id(ifds[0])]
        out = bytearray(data[:pos] + b'\x00' + data[pos:])
        struct.pack_into('<I', out, 4, pos + 1)
        return bytes(out)
    add('broken_ifd_odd_offset', odd, 'The IFD starts at an odd offset (TIFF wants a word boundary): read it anyway.',
        mutate=odd_ifd, feats=['broken:ifd-odd-offset'])
    log('%d files written' % len(st.cases))
    return st


# ------------------------------------------------------------------------------------------------ checking reader
# A separate, forgiving reader: it shares only the CCITT code tables and jpeg_enc's entropy decoder with the
# writer above. Missing data gives transparent black; what it cannot read at all raises Refuse.

class Refuse(Exception):
    pass


V_SIZE = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 6: 1, 7: 1, 8: 2, 9: 4, 10: 8, 11: 4, 12: 8, 13: 4, 16: 8, 17: 8, 18: 8}
V_FMT = {1: 'B', 3: 'H', 4: 'I', 6: 'b', 8: 'h', 9: 'i', 11: 'f', 12: 'd', 13: 'I', 16: 'Q', 17: 'q', 18: 'Q'}
MAX_PIXEL_BYTES = 1 << 30


class VTiff:
    def __init__(self, data):
        self.d = d = data
        if len(d) < 8 or d[:2] not in (b'II', b'MM'):
            raise Refuse('not a TIFF header')
        self.e = '<' if d[:2] == b'II' else '>'
        ver = self.u(2, 2)
        if ver == 42:
            self.big = False
            off = self.u(4, 4)
        elif ver == 43:
            if len(d) < 16 or self.u(4, 2) != 8 or self.u(6, 2) != 0:
                raise Refuse('bad BigTIFF header')
            self.big = True
            off = self.u(8, 8)
        else:
            raise Refuse('version %d' % ver)
        self.ifds = []
        seen = set()
        while off and off not in seen:
            seen.add(off)
            try:
                ifd, off = self.read_ifd(off)
            except Refuse:
                if not self.ifds:
                    raise
                break
            self.ifds.append(ifd)
        if not self.ifds:
            raise Refuse('no IFD')

    def u(self, pos, n):
        if pos + n > len(self.d):
            raise Refuse('read past the end')
        return int.from_bytes(self.d[pos:pos + n], 'little' if self.e == '<' else 'big')

    def read_ifd(self, off):
        if self.big:
            n, base, esz, osz = self.u(off, 8), off + 8, 20, 8
        else:
            n, base, esz, osz = self.u(off, 2), off + 2, 12, 4
        if base + n * esz + osz > len(self.d):
            raise Refuse('IFD runs past the end')
        ent = {}
        for i in range(n):
            p = base + i * esz
            tag, typ = self.u(p, 2), self.u(p + 2, 2)
            cnt = self.u(p + 4, osz)
            if tag not in ent:
                ent[tag] = (typ, cnt, p + 4 + osz)
        return ent, self.u(base + n * esz, osz)

    def get(self, ifd, tag, default=None):
        if tag not in ifd:
            return default
        typ, cnt, fpos = ifd[tag]
        if typ not in V_SIZE:
            raise Refuse('tag %d has unknown type %d' % (tag, typ))
        nbytes = V_SIZE[typ] * cnt
        inline = 8 if self.big else 4
        start = fpos if nbytes <= inline else self.u(fpos, inline)
        if start + nbytes > len(self.d):
            raise Refuse('tag %d: %d values do not fit in the file' % (tag, cnt))
        raw = self.d[start:start + nbytes]
        if typ in (2, 7):
            return raw
        if typ in (5, 10):
            f = self.e + ('I' if typ == 5 else 'i') * (2 * cnt)
            v = struct.unpack(f, raw)
            return [v[i] / v[i + 1] if v[i + 1] else 0.0 for i in range(0, len(v), 2)]
        return list(struct.unpack(self.e + V_FMT[typ] * cnt, raw))


def _vtable(*tabs):
    out = {}
    for t in tabs:
        for run, code in t.items():
            out[(len(code), int(code, 2))] = run
    return out


V_WHITE = _vtable(WHITE_TERM, WHITE_MAKE, EXT_MAKE)
V_BLACK = _vtable(BLACK_TERM, BLACK_MAKE, EXT_MAKE)
V_MODE = {(1, 1): 0, (3, 3): 1, (6, 3): 2, (7, 3): 3, (3, 2): -1, (6, 2): -2, (7, 2): -3, (3, 1): 'H', (4, 1): 'P'}


class VBits:
    def __init__(self, data):
        self.d, self.p, self.n = data, 0, len(data) * 8

    def bit(self):
        if self.p >= self.n:
            raise EOFError
        b = (self.d[self.p >> 3] >> (7 - (self.p & 7))) & 1
        self.p += 1
        return b

    def code(self, table, maxlen):
        v = 0
        for ln in range(1, maxlen + 1):
            v = (v << 1) | self.bit()
            r = table.get((ln, v))
            if r is not None:
                return r
        raise ValueError('invalid code word')

    def eol(self):
        """Consume fill bits and an EOL if they come next."""
        p, zeros = self.p, 0
        try:
            while self.bit() == 0:
                zeros += 1
        except EOFError:
            self.p = p
            return False
        if zeros >= 11:
            return True
        self.p = p
        return False

    def peek_eol(self):
        p = self.p
        try:
            v = 0
            for _ in range(12):
                v = (v << 1) | self.bit()
        except EOFError:
            v = -1
        self.p = p
        return v == 1

    def align(self):
        self.p = (self.p + 7) & ~7


def v_run(br, colour):
    total = 0
    while True:
        r = br.code(V_BLACK if colour else V_WHITE, 13)
        total += r
        if r < 64:
            return total


def v_row1d(br, w):
    row = bytearray(w)
    x, colour = 0, 0
    while x < w:
        r = v_run(br, colour)
        if x + r > w:
            raise ValueError('row longer than the width')
        if colour:
            row[x:x + r] = b'\x01' * r
        x += r
        colour ^= 1
    return row


def v_row2d(br, ref, w):
    rc = [i for i in range(w) if ref[i] != (ref[i - 1] if i else 0)]
    row = bytearray(w)
    a0, colour = -1, 0
    guard = 0
    while a0 < w:
        guard += 1
        if guard > 4 * w + 16:
            raise ValueError('no progress')
        i = bisect_right(rc, a0)
        if i < len(rc) and ref[rc[i]] == colour:
            i += 1
        b1 = rc[i] if i < len(rc) else w
        b2 = rc[i + 1] if i + 1 < len(rc) else w
        m = br.code(V_MODE, 7)
        s = max(a0, 0)
        if m == 'P':
            if colour:
                row[s:b2] = b'\x01' * (b2 - s)
            a0 = b2
        elif m == 'H':
            r1 = v_run(br, colour)
            r2 = v_run(br, colour ^ 1)
            e1, e2 = s + r1, s + r1 + r2
            if e2 > w:
                raise ValueError('horizontal mode past the end of the row')
            row[s:e1] = (b'\x01' if colour else b'\x00') * r1
            row[e1:e2] = (b'\x00' if colour else b'\x01') * r2
            a0 = e2
        else:
            a1 = b1 + m
            if a1 < s or a1 > w:
                raise ValueError('vertical mode out of the row')
            if colour:
                row[s:a1] = b'\x01' * (a1 - s)
            a0 = a1
            colour ^= 1
    return row


def v_ccitt(data, w, nrows, comp, t4):
    """Rows of 0/1 bytes as far as they decode; white rows after an early EOFB (Group 4)."""
    br = VBits(data)
    rows = []
    ref = bytearray(w)
    try:
        for _ in range(nrows):
            if comp == 2:
                br.align()
                row = v_row1d(br, w)
            elif comp == 3:
                had = br.eol()
                twod = (br.bit() == 0) if (had and t4 & 1) else False
                row = v_row2d(br, ref, w) if twod else v_row1d(br, w)
            else:
                if br.peek_eol():
                    rows += [bytearray(w) for _ in range(nrows - len(rows))]
                    break
                row = v_row2d(br, ref, w)
            rows.append(row)
            ref = row
    except (ValueError, EOFError):
        pass
    return rows


def v_lzw(data, limit):
    out = bytearray()
    table = [bytes((i,)) for i in range(256)] + [b'', b'']
    pos, nbits = 0, len(data) * 8
    old = None
    while len(out) < limit:
        width = min(12, (len(table) + 1).bit_length())
        if pos + width > nbits:
            break
        c = (int.from_bytes(data[pos >> 3:(pos >> 3) + 3].ljust(3, b'\x00'), 'big') >> (24 - (pos & 7) - width)) \
            & ((1 << width) - 1)
        pos += width
        if c == 257:
            break
        if c == 256:
            del table[258:]
            old = None
            continue
        if old is None:
            if c > 255:
                raise ValueError('bad first LZW code')
            out += table[c]
            old = c
            continue
        if c < len(table):
            s = table[c]
            if len(table) < 4096:
                table.append(table[old] + s[:1])
        elif c == len(table):
            s = table[old] + table[old][:1]
            table.append(s)
        else:
            raise ValueError('LZW code %d out of the table' % c)
        out += s
        old = c
    return bytes(out[:limit])


def v_unpackbits(data, limit):
    out = bytearray()
    i = 0
    while i < len(data) and len(out) < limit:
        n = data[i]
        i += 1
        if n < 128:
            out += data[i:i + n + 1]
            i += n + 1
        elif n > 128:
            if i >= len(data):
                break
            out += bytes((data[i],)) * (257 - n)
            i += 1
    return bytes(out[:limit])


def v_inflate(data, limit):
    z = zlib.decompressobj()
    try:
        out = z.decompress(data, limit)
    except zlib.error:
        out = b''
    return out[:limit]


def v_float(raw, bits, e):
    if bits == 16:
        return struct.unpack(e + 'e', raw)[0]
    if bits == 32:
        return struct.unpack(e + 'f', raw)[0]
    if bits == 64:
        return struct.unpack(e + 'd', raw)[0]
    v = int.from_bytes(raw, 'little' if e == '<' else 'big')
    sign = -1.0 if v >> 23 else 1.0
    ex, m = (v >> 16) & 127, v & 0xFFFF
    if ex == 0:
        return sign * m / 2.0 ** 78
    if ex == 127:
        return sign * float('inf')
    return sign * (65536 + m) / 65536 * 2.0 ** (ex - 63)


def v_row_values(raw, n, bits, sf, e, pred, stride):
    """n samples from one row's bytes, predictor undone."""
    if pred == 3:
        nb = bits // 8
        buf = bytearray(raw[:n * nb])
        for j in range(stride, len(buf)):
            buf[j] = (buf[j] + buf[j - stride]) & 255
        return [v_float(bytes(buf[b * n + i] for b in range(nb)), bits, '>') for i in range(n)]
    if sf == 3:
        nb = bits // 8
        return [v_float(raw[i * nb:(i + 1) * nb], bits, e) for i in range(n)]
    if bits % 8 == 0:
        nb = bits // 8
        order = 'little' if e == '<' else 'big'
        vals = [int.from_bytes(raw[i * nb:(i + 1) * nb], order) for i in range(n)]
    else:
        big_int = int.from_bytes(raw, 'big')
        total = len(raw) * 8
        mask = (1 << bits) - 1
        vals = [(big_int >> (total - (i + 1) * bits)) & mask for i in range(n)]
    if pred == 2:
        mask = (1 << bits) - 1
        for i in range(stride, n):
            vals[i] = (vals[i] + vals[i - stride]) & mask
    return vals


def v_idct_planes(fr, qts):
    basis = [[_basis_val(k, pix) for pix in range(64)] for k in range(64)]
    planes = []
    for c in fr.comps:
        qz = qts[c.tq]
        qn = [0] * 64
        for k in range(64):
            qn[J.ZZ[k]] = qz[k]
        pl = [0] * (c.cw * c.ch)
        for by in range(c.bh):
            for bx in range(c.bw):
                blk = c.blocks[by * c.gw + bx]
                vals = [0.0] * 64
                for k in range(64):
                    if blk[k]:
                        f = blk[k] * qn[k]
                        bk = basis[k]
                        for pix in range(64):
                            vals[pix] += f * bk[pix]
                for pix in range(64):
                    y, x = by * 8 + (pix >> 3), bx * 8 + (pix & 7)
                    if y < c.ch and x < c.cw:
                        t = int(math.floor(vals[pix] + 128.5))
                        pl[y * c.cw + x] = 0 if t < 0 else 255 if t > 255 else t
        planes.append(pl)
    return planes


def _basis_val(k, pix):
    v, u = k >> 3, k & 7
    y, x = pix >> 3, pix & 7
    cu = math.sqrt(0.5) if u == 0 else 1.0
    cv = math.sqrt(0.5) if v == 0 else 1.0
    return 0.25 * cu * cv * math.cos((2 * x + 1) * u * math.pi / 16) * math.cos((2 * y + 1) * v * math.pi / 16)


def v_decode(data):
    """(depth, width, height, rgba, info) for IFD 0, or raises Refuse."""
    tf = VTiff(data)
    ifd = tf.ifds[0]

    def g(tag, default=None):
        return tf.get(ifd, tag, default)

    def one(tag, default=None):
        v = g(tag)
        return v[0] if v else default
    w, h = one(WIDTH), one(LENGTH)
    if w is None or h is None:
        raise Refuse('ImageWidth or ImageLength missing')
    if w <= 0 or h <= 0:
        raise Refuse('empty image')
    spp = one(SPP, 1)
    bl = g(BPS, [1])
    if len(bl) == 1:
        bl = bl * spp
    if len(bl) != spp or len(set(bl)) != 1:
        raise Refuse('BitsPerSample differ per sample')
    bits = bl[0]
    comp, photo = one(COMPRESSION, 1), one(PHOTOMETRIC)
    planar, pred, fo = one(PLANAR, 1), one(PREDICTOR, 1), one(FILLORDER, 1)
    sf = one(SAMPLEFORMAT, 1)
    if sf == 4:
        sf = 1
    extras = g(EXTRASAMPLES, [])
    if photo not in (0, 1, 2, 3, 5, 6, 8):
        raise Refuse('photometric %r' % photo)
    if comp not in (1, 2, 3, 4, 5, 7, 8, 32773, 32946):
        raise Refuse('compression %d' % comp)
    if w * h * spp * max(bits, 8) // 8 > MAX_PIXEL_BYTES:
        raise Refuse('image too large')
    cmap = g(COLORMAP) if photo == 3 else None
    if photo == 3 and (cmap is None or len(cmap) < 3 << bits):
        raise Refuse('no ColorMap')
    tiled = TILEWIDTH in ifd
    if tiled:
        tw, th = one(TILEWIDTH), one(TILELENGTH)
        if not tw or not th:
            raise Refuse('bad tile size')
        offs, cnts = g(TILEOFFSETS), g(TILEBYTECOUNTS)
        geo = [(tx * tw, ty * th, tw, th) for ty in range(cdiv(h, th)) for tx in range(cdiv(w, tw))]
    else:
        rps = one(ROWSPERSTRIP, 0xFFFFFFFF) or h
        rps = min(rps, h)
        offs, cnts = g(STRIPOFFSETS), g(STRIPBYTECOUNTS)
        geo = [(0, y, w, min(rps, h - y)) for y in range(0, h, rps)]
    if offs is None:
        raise Refuse('no strip or tile offsets')
    nplanes = spp if planar == 2 else 1
    sub = tuple(g(YCBCRSUBSAMPLING, [2, 2])) if photo == 6 else (1, 1)
    ycc_sub = photo == 6 and comp != 7 and sub != (1, 1)
    info = dict(pages=len(tf.ifds), orientation=one(ORIENTATION, 1), icc=ICCPROFILE in ifd, compression=comp,
                photometric=photo, bps=bits, spp=spp, planar=planar, predictor=pred, extras=list(extras),
                order='II' if tf.e == '<' else 'MM', big=tf.big, tiled=tiled, chunks=len(offs), fillorder=fo,
                t4=one(T4OPTIONS, 0), sf=sf)
    chunks = []
    for k in range(len(geo) * nplanes):
        if k >= len(offs) or offs[k] >= len(data):
            chunks.append(None)
            continue
        if cnts is not None and k < len(cnts):
            n = cnts[k]
        else:
            x0, y0, cw, nr = geo[k % len(geo)]
            n = cdiv(cw * (1 if planar == 2 else spp) * bits, 8) * nr if comp == 1 else len(data)
        c = data[offs[k]:offs[k] + n]
        chunks.append(reverse_bits(c) if fo == 2 else c)
    if all(c is None for c in chunks):
        raise Refuse('no image data in the file')
    if comp == 7:
        return v_jpeg(tf, ifd, g, one, w, h, photo, spp, chunks, geo, info)
    if ycc_sub:
        return v_ycc(tf, g, one, w, h, sub, planar, comp, chunks, geo, info)
    vals = [None] * (w * h * spp)
    e = tf.e
    for k, c in enumerate(chunks):
        if c is None:
            continue
        x0, y0, cw, nr = geo[k % len(geo)]
        plane = k // len(geo) if planar == 2 else None
        spc = 1 if planar == 2 else spp
        rb = cdiv(cw * spc * bits, 8)
        limit = rb * nr
        if comp == 1:
            raw = c[:limit]
        elif comp == 32773:
            raw = v_unpackbits(c, limit)
        elif comp == 5:
            try:
                raw = v_lzw(c, limit)
            except ValueError:
                raw = b''
        elif comp in (8, 32946):
            raw = v_inflate(c, limit)
        else:
            rows = v_ccitt(c, cw, nr, comp, info['t4'])
            tr = bytes.maketrans(b'\x00\x01', b'01')
            raw = b''.join(int(bytes(r).translate(tr).ljust(rb * 8, b'0'), 2).to_bytes(rb, 'big') for r in rows)
        for r in range(nr):
            y = y0 + r
            if y >= h or (r + 1) * rb > len(raw):
                continue
            rv = v_row_values(raw[r * rb:(r + 1) * rb], cw * spc, bits, sf, e, pred, spc)
            for x in range(cw):
                xx = x0 + x
                if xx >= w:
                    break
                if plane is None:
                    vals[(y * w + xx) * spp:(y * w + xx + 1) * spp] = rv[x * spp:(x + 1) * spp]
                else:
                    vals[(y * w + xx) * spp + plane] = rv[x]
    return v_colour(tf, g, one, w, h, photo, bits, sf, spp, extras, vals, cmap, info)


def v_colour(tf, g, one, w, h, photo, bits, sf, spp, extras, vals, cmap, info):
    D = 8 if sf == 3 else 16 if bits > 8 else 8
    MD = (1 << D) - 1
    M = (1 << bits) - 1
    ncol = spp - len(extras)
    alpha = None
    for i, t in enumerate(extras):
        if t in (1, 2):
            alpha = (ncol + i, t == 1)
            break
    if photo == 6 and ncol >= 3:
        coef = g(YCBCRCOEFFICIENTS, [0.299, 0.587, 0.114])
        rbw = g(REFBLACKWHITE, [0, 255, 128, 255, 128, 255])
    out = [0] * (w * h * 4)

    def sc(v):
        return (v * MD * 2 + M) // (2 * M) if bits != D else v
    for i in range(w * h):
        px = vals[i * spp:(i + 1) * spp]
        if any(v is None for v in px):
            continue
        if sf == 3:
            def enc(v):
                v = 0.0 if not v > 0 else 1.0 if v > 1 else v
                return int(math.floor((1.055 * v ** (1 / 2.4) - 0.055 if v > 0.0031308 else 12.92 * v) * 255 + 0.5))
            if photo == 2:
                rgb = [enc(v) for v in px[:3]]
            else:
                rgb = [enc(1 - px[0] if photo == 0 else px[0])] * 3
            a = 255
            if alpha:
                av = px[alpha[0]]
                a = int(math.floor((0.0 if not av > 0 else 1.0 if av > 1 else av) * 255 + 0.5))
            out[i * 4:i * 4 + 4] = rgb + [a]
            continue
        if sf == 2:
            px = [v + (M + 1) // 2 if v < (M + 1) // 2 else v - (M + 1) // 2 for v in px]
        a = MD
        if photo == 8:
            def s16(v, n):
                return v - (1 << n) if v >= 1 << (n - 1) else v
            L = px[0] * 100.0 / M
            if ncol >= 3:
                aa, bb = s16(px[1], bits), s16(px[2], bits)
                if bits == 16:
                    aa, bb = aa / 256.0, bb / 256.0
            else:
                aa = bb = 0.0
            rgb = [int(math.floor(v * MD + 0.5)) for v in v_lab(L, aa, bb)]
        elif photo == 3:
            k = 1 << bits
            rgb = [cmap[px[0]], cmap[k + px[0]], cmap[2 * k + px[0]]]
            if D == 8:
                rgb = [(v * 255 * 2 + 65535) // (2 * 65535) for v in rgb]
        elif photo == 6:
            yv, cb, cr = px[:3]
            yy = (yv - rbw[0]) * 255 / (rbw[1] - rbw[0])
            u = (cb - rbw[2]) * 127 / (rbw[3] - rbw[2])
            v = (cr - rbw[4]) * 127 / (rbw[5] - rbw[4])
            r = v * (2 - 2 * coef[0]) + yy
            b = u * (2 - 2 * coef[2]) + yy
            gg = (yy - coef[2] * b - coef[0] * r) / coef[1]
            rgb = [min(255, max(0, int(math.floor(t + 0.5)))) for t in (r, gg, b)]
        else:
            if photo in (0, 1):
                gv = px[0] if photo == 1 else M - px[0]
                src = [gv] * 3
            elif photo == 2:
                src = px[:3]
            else:
                k_ = px[3]
                src = [(M - px[j]) * (M - k_) / M for j in range(3)]
            if alpha:
                av = px[alpha[0]]
                a = sc(av)
            if alpha and alpha[1]:
                rgb = [0 if av == 0 else min(MD, int(math.floor(c * MD / av + 0.5))) for c in src]
            elif photo == 5:
                rgb = [int(math.floor(c * MD / M + 0.5)) for c in src]
            else:
                rgb = [sc(c) for c in src]
        out[i * 4:i * 4 + 4] = rgb + [a]
    return D, w, h, out, info


def v_lab(L, a, b):
    fy = (L + 16.0) / 116.0
    t = [fy + a / 500.0, fy, fy - b / 200.0]
    wp = (0.9642, 1.0, 0.8249)
    xyz = [wp[i] * (t[i] ** 3 if t[i] > 6.0 / 29 else (t[i] - 4.0 / 29) * 3 * 36.0 / 841) for i in range(3)]
    m = XYZ50_TO_LINEAR
    lin = [m[i][0] * xyz[0] + m[i][1] * xyz[1] + m[i][2] * xyz[2] for i in range(3)]
    out = []
    for v in lin:
        v = min(1.0, max(0.0, v))
        out.append(12.92 * v if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055)
    return out


def v_ycc(tf, g, one, w, h, sub, planar, comp, chunks, geo, info):
    """Subsampled YCbCr without JPEG: rebuild the Y and chroma planes, then convert."""
    sh, sv = sub
    cwid, chgt = cdiv(w, sh), cdiv(h, sv)
    Y = [None] * (w * h)
    C = [[None] * (cwid * chgt), [None] * (cwid * chgt)]
    for k, c in enumerate(chunks):
        if c is None:
            continue
        x0, y0, cw, nr = geo[k % len(geo)]
        plane = k // len(geo) if planar == 2 else None
        if plane is None:
            limit = cdiv(nr, sv) * cdiv(cw, sh) * (sh * sv + 2)
        elif plane == 0:
            limit = cw * nr
        else:
            limit = cdiv(cw, sh) * cdiv(nr, sv)
        raw = c[:limit] if comp == 1 else v_lzw(c, limit) if comp == 5 else v_inflate(c, limit) \
            if comp in (8, 32946) else v_unpackbits(c, limit)
        p = 0
        if plane is None:
            for gy in range(y0, y0 + nr, sv):
                for gx in range(x0, x0 + cw, sh):
                    if p + sh * sv + 2 > len(raw):
                        break
                    for yy in range(gy, gy + sv):
                        for xx in range(gx, gx + sh):
                            if yy < h and xx < w:
                                Y[yy * w + xx] = raw[p]
                            p += 1
                    if gy // sv < chgt and gx // sh < cwid:
                        C[0][(gy // sv) * cwid + gx // sh] = raw[p]
                        C[1][(gy // sv) * cwid + gx // sh] = raw[p + 1]
                    p += 2
        elif plane == 0:
            for yy in range(y0, y0 + nr):
                for xx in range(x0, x0 + cw):
                    if p < len(raw) and yy < h and xx < w:
                        Y[yy * w + xx] = raw[p]
                    p += 1
        else:
            for yy in range(y0 // sv, cdiv(y0 + nr, sv)):
                for xx in range(x0 // sh, cdiv(x0 + cw, sh)):
                    if p < len(raw) and yy < chgt and xx < cwid:
                        C[plane - 1][yy * cwid + xx] = raw[p]
                    p += 1
    vals = [None] * (w * h * 3)
    for y in range(h):
        for x in range(w):
            ci = (y // sv) * cwid + x // sh
            if Y[y * w + x] is not None and C[0][ci] is not None:
                vals[(y * w + x) * 3:(y * w + x) * 3 + 3] = [Y[y * w + x], C[0][ci], C[1][ci]]
    return v_colour(tf, g, one, w, h, 6, 8, 1, 3, [], vals, None, info)


def v_jpeg(tf, ifd, g, one, w, h, photo, spp, chunks, geo, info):
    tables = g(JPEGTABLES)
    vals = [None] * (w * h * spp)
    for k, c in enumerate(chunks):
        if c is None:
            continue
        x0, y0, cw, nr = geo[k]
        stream = bytes(tables[:-2]) + bytes(c[2:]) if tables else bytes(c)
        try:
            fr, jinfo = J.decode_coefficients(stream)
        except (J.JpegError, ValueError, IndexError, struct.error):
            continue
        if len(fr.comps) != spp:
            raise Refuse('JPEG has %d components, the TIFF %d' % (len(fr.comps), spp))
        planes = v_idct_planes(fr, jinfo['qts'])
        for y in range(min(nr, fr.h)):
            if y0 + y >= h:
                break
            for x in range(min(cw, fr.w)):
                if x0 + x >= w:
                    break
                o = ((y0 + y) * w + x0 + x) * spp
                for ci, cpt in enumerate(fr.comps):
                    fx, fy = fr.hmax // cpt.h, fr.vmax // cpt.v
                    vals[o + ci] = planes[ci][(y // fy) * cpt.cw + x // fx]
    return v_colour(tf, g, one, w, h, photo, 8, 1, spp, [], vals, None, info)


def verify_dir(folder):
    with open(os.path.join(folder, 'cases.json')) as fh:
        cases = json.load(fh)
    bad = 0
    for c in cases:
        path = os.path.join(folder, c['file'])
        with open(path, 'rb') as fh:
            data = fh.read()
        msg = None
        try:
            d, w, h, rgba, info = v_decode(data)
        except Refuse as ex:
            if c['expected'] != 'refuse':
                msg = 'refused: %s' % ex
            else:
                continue
        else:
            if c['expected'] == 'refuse':
                msg = 'decoded a file it should refuse'
            else:
                with open(os.path.join(folder, c['sidecar']), 'rb') as fh:
                    side = fh.read()
                sw, sh_ = struct.unpack_from('<II', side)
                want = list(side[8:]) if c['depth'] == 8 else list(struct.unpack('<%dH' % ((len(side) - 8) // 2),
                                                                                    side[8:]))
                if (sw, sh_) != (w, h) or d != c['depth']:
                    msg = 'size/depth %dx%d/%d, sidecar %dx%d/%d' % (w, h, d, sw, sh_, c['depth'])
                elif len(want) != len(rgba):
                    msg = 'sidecar length'
                else:
                    diff = max((abs(a - b) for a, b in zip(rgba, want)), default=0)
                    if diff > c['tolerance']:
                        i = next(i for i in range(len(want)) if abs(rgba[i] - want[i]) > c['tolerance'])
                        msg = 'max difference %d > tolerance %d (first at pixel %d,%d: %r vs %r)' % (
                            diff, c['tolerance'], (i // 4) % w, (i // 4) // w, rgba[i - i % 4:i - i % 4 + 4],
                            want[i - i % 4:i - i % 4 + 4])
                if not msg and info['pages'] != c['pages']:
                    msg = '%d pages, cases.json says %d' % (info['pages'], c['pages'])
                if not msg and info['orientation'] != c['orientation']:
                    msg = 'orientation %d, cases.json says %d' % (info['orientation'], c['orientation'])
                if not msg and info['icc'] != c['icc']:
                    msg = 'ICC presence differs'
        if msg:
            bad += 1
            print('FAIL %s: %s' % (c['file'], msg))
    print('%d files checked, %d failed' % (len(cases), bad))
    return 1 if bad else 0


# ------------------------------------------------------------------------------------------------ Windows

PS_ENCODE = r'''param([string]$jobs)
Add-Type -AssemblyName PresentationCore, WindowsBase
$M = [System.Windows.Media.PixelFormats]
foreach ($line in [System.IO.File]::ReadAllLines($jobs)) {
  if ($line -eq '') { continue }
  $f = $line.Split("`t")
  try {
    $bytes = [System.IO.File]::ReadAllBytes($f[0])
    $w = [int]$f[2]; $h = [int]$f[3]
    $fmt = $M::($f[4])
    $pal = $null
    if ($f[6] -ne '-') {
      $pb = [System.IO.File]::ReadAllBytes($f[6])
      $cols = New-Object 'System.Collections.Generic.List[System.Windows.Media.Color]'
      for ($i = 0; $i -lt $pb.Length; $i += 3) { $cols.Add([System.Windows.Media.Color]::FromRgb($pb[$i], $pb[$i+1], $pb[$i+2])) }
      $pal = New-Object System.Windows.Media.Imaging.BitmapPalette -ArgumentList (,$cols)
    }
    $stride = [int][Math]::Floor(($w * $fmt.BitsPerPixel + 7) / 8)
    $bs = [System.Windows.Media.Imaging.BitmapSource]::Create($w, $h, 96, 96, $fmt, $pal, $bytes, $stride)
    $enc = New-Object System.Windows.Media.Imaging.TiffBitmapEncoder
    $enc.Compression = [System.Windows.Media.Imaging.TiffCompressOption]::($f[5])
    $enc.Frames.Add([System.Windows.Media.Imaging.BitmapFrame]::Create($bs))
    $fs = [System.IO.File]::Create($f[1])
    try { $enc.Save($fs) } finally { $fs.Close() }
    "OK`t" + $f[1]
  } catch {
    "ERR`t" + $f[1] + "`t" + ($_.Exception.Message -replace "[`r`n`t]", ' ')
  }
}
'''

PS_DECODE = r'''param([string]$list, [string]$outdir, [int]$start)
Add-Type -AssemblyName PresentationCore, WindowsBase
$M = [System.Windows.Media.PixelFormats]
$opts = [System.Windows.Media.Imaging.BitmapCreateOptions]::PreservePixelFormat -bor [System.Windows.Media.Imaging.BitmapCreateOptions]::IgnoreColorProfile
$files = [System.IO.File]::ReadAllLines($list)
for ($i = $start; $i -lt $files.Length; $i++) {
  $f = $files[$i]
  [Console]::Out.WriteLine("BEGIN`t$i"); [Console]::Out.Flush()
  try {
    $fs = [System.IO.File]::OpenRead($f)
    try {
      $dec = [System.Windows.Media.Imaging.BitmapDecoder]::Create($fs, $opts, [System.Windows.Media.Imaging.BitmapCacheOption]::OnLoad)
      $fr = $dec.Frames[0]
      $src = $fr.Format.ToString()
      if ($src -match 'Float|Fixed|128') { $tf = $M::Bgra32; $bpp = 4 } else { $tf = $M::Rgba64; $bpp = 8 }
      $cv = New-Object System.Windows.Media.Imaging.FormatConvertedBitmap -ArgumentList $fr, $tf, $null, 0
      $w = $cv.PixelWidth; $h = $cv.PixelHeight
      $buf = New-Object byte[] ($w * $h * $bpp)
      $cv.CopyPixels($buf, $w * $bpp, 0)
      [System.IO.File]::WriteAllBytes((Join-Path $outdir ("$i.raw")), $buf)
      [Console]::Out.WriteLine("OK`t$i`t$w`t$h`t$bpp`t$src`t" + $dec.Frames.Count)
    } finally { $fs.Close() }
  } catch {
    [Console]::Out.WriteLine("ERR`t$i`t" + ($_.Exception.Message -replace "[`r`n`t]", ' '))
  }
  [Console]::Out.Flush()
}
'''


def run_ps(script, args, timeout):
    tmp = tempfile.mkdtemp(prefix='gvg_tiff_ps_')
    try:
        ps1 = os.path.join(tmp, 'run.ps1')
        with open(ps1, 'w', encoding='utf-8-sig') as fh:
            fh.write(script)
        try:
            r = subprocess.run(['powershell', '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass',
                                '-File', ps1] + args, capture_output=True, text=True, errors='replace',
                               timeout=timeout)
            return r.stdout, r.returncode
        except subprocess.TimeoutExpired as ex:
            out = ex.stdout or b''
            return (out.decode('utf-8', 'replace') if isinstance(out, bytes) else out), -1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def _pack_bits_rows(vals, w, h, bits):
    out = bytearray()
    for y in range(h):
        out += pack_row(vals[y * w:(y + 1) * w], bits, 1, '<')
    return bytes(out)


def windows_jobs(seed):
    """(name, WPF format, TiffCompressOption, w, h, pixel bytes, palette bytes or None, depth, rgba, why)."""
    S = seed * 1000 + 600
    jobs = []

    def bw(w, h, k, kind='doc'):
        b = gen_bw(w, h, S + k, kind)
        px = _pack_bits_rows([1 - v for v in b], w, h, 1)      # WPF BlackWhite: 1 is white
        rgba = []
        for v in b:
            c = 0 if v else 255
            rgba += [c, c, c, 255]
        return px, None, 8, rgba

    def grey(w, h, k, bits):
        v = gen_int(w, h, 1, bits, S + k)
        px = struct.pack('<%dH' % len(v), *v) if bits == 16 else _pack_bits_rows(v, w, h, bits)
        rgba = []
        for x in v:
            c = scale_int(x, bits, 16 if bits == 16 else 8)
            rgba += [c, c, c, 65535 if bits == 16 else 255]
        return px, None, 16 if bits == 16 else 8, rgba

    def indexed(w, h, k, bits):
        rng = _rng(S + k + 50)
        pal = [(rng.randrange(256), rng.randrange(256), rng.randrange(256)) for _ in range(1 << bits)]
        v = gen_int(w, h, 1, bits, S + k)
        px = _pack_bits_rows(v, w, h, bits)
        rgba = []
        for x in v:
            rgba += list(pal[x]) + [255]
        return px, bytes(c for t in pal for c in t), 8, rgba

    def bgr(w, h, k, alpha=None, kind='mix'):
        n = 4 if alpha else 3
        v = gen_int(w, h, n, 8, S + k, kind)
        px = bytearray()
        rgba = []
        for i in range(w * h):
            r, g_, b = v[i * n:i * n + 3]
            a = v[i * n + 3] if alpha else 255
            if alpha == 'p':
                pr, pg, pb = (rnd(c * a / 255) for c in (r, g_, b))
                px += bytes((pb, pg, pr, a))
                rgba += [0, 0, 0, 0] if a == 0 else [min(255, rnd(c * 255 / a)) for c in (pr, pg, pb)] + [a]
            else:
                px += bytes((b, g_, r) + ((a,) if alpha else ()))
                rgba += [r, g_, b, a]
        return bytes(px), None, 8, rgba

    def rgb16(w, h, k, alpha=False):
        n = 4 if alpha else 3
        v = gen_int(w, h, n, 16, S + k)
        rgba = []
        for i in range(w * h):
            rgba += v[i * n:i * n + 3] + [v[i * n + 3] if alpha else 65535]
        return struct.pack('<%dH' % len(v), *v), None, 16, rgba

    def cmyk(w, h, k):
        v = gen_int(w, h, 4, 8, S + k)
        rgba = []
        for i in range(w * h):
            c, m, y, kk = v[i * 4:i * 4 + 4]
            rgba += [rnd((255 - c) * (255 - kk) / 255), rnd((255 - m) * (255 - kk) / 255),
                     rnd((255 - y) * (255 - kk) / 255), 255]
        return bytes(v), None, 8, rgba

    def job(comp, fmt, w, h, made, why, k=[0]):
        k[0] += 1
        px, pal, d, rgba = made
        jobs.append(('win_%s_%s_%dx%d' % (comp.lower(), fmt.lower(), w, h), fmt, comp, w, h, px, pal, d, rgba, why))

    for comp in ('None', 'Lzw', 'Zip', 'Rle'):
        job(comp, 'BlackWhite', 61, 45, bw(61, 45, 1), 'Bilevel')
        job(comp, 'Gray8', 61, 45, grey(61, 45, 2, 8), 'Grey 8-bit')
        job(comp, 'Bgr24', 61, 45, bgr(61, 45, 3), 'BGR 24-bit')
        job(comp, 'Bgra32', 61, 45, bgr(61, 45, 4, 'u'), 'BGRA 32-bit, straight alpha')
        if comp != 'Rle':
            job(comp, 'Indexed8', 61, 45, indexed(61, 45, 5, 8), '8-bit palette')
        job(comp, 'Indexed4', 61, 45, indexed(61, 45, 6, 4), '4-bit palette')
        if comp != 'Rle':
            job(comp, 'Rgb48', 33, 21, rgb16(33, 21, 7), 'RGB 48-bit')
        if comp in ('None', 'Lzw'):
            job(comp, 'Gray16', 33, 21, grey(33, 21, 8, 16), 'Grey 16-bit')
    job('None', 'Pbgra32', 61, 45, bgr(61, 45, 9, 'p'), 'Premultiplied BGRA (sidecar divided back, tolerance 1)')
    job('None', 'Rgba64', 33, 21, rgb16(33, 21, 10, True), 'RGBA 64-bit')
    job('None', 'Cmyk32', 61, 45, cmyk(61, 45, 11), 'CMYK 32-bit (sidecar: our naive conversion)')
    job('Lzw', 'Gray4', 61, 45, grey(61, 45, 12, 4), 'Grey 4-bit')
    job('Lzw', 'Bgr24', 200, 150, bgr(200, 150, 13, kind='noise'), 'BGR noise (LZW table resets)')
    for comp in ('Ccitt3', 'Ccitt4'):
        for w, h, kind in ((1, 1, 'white'), (7, 5, 'noise'), (61, 45, 'doc'), (333, 50, 'doc'), (1728, 100, 'doc'),
                           (100, 100, 'noise')):
            job(comp, 'BlackWhite', w, h, bw(w, h, 20 + w, kind), 'Bilevel %s' % kind)
    job('Ccitt4', 'BlackWhite', 64, 40, bw(64, 40, 30, 'black'), 'Bilevel, all black')
    job('Ccitt4', 'BlackWhite', 5000, 8, bw(5000, 8, 31, 'wide'), 'Bilevel, 5000 wide')
    job('Ccitt3', 'BlackWhite', 64, 40, bw(64, 40, 32, 'checker'), 'Bilevel checkerboard')
    return jobs


def windows_encode(outdir, st, seed, log=print):
    jobs = windows_jobs(seed)
    tmp = tempfile.mkdtemp(prefix='gvg_tiff_win_')
    try:
        lines = []
        for i, (name, fmt, comp, w, h, px, pal, d, rgba, why) in enumerate(jobs):
            rp = os.path.join(tmp, '%d.px' % i)
            with open(rp, 'wb') as fh:
                fh.write(px)
            pp = '-'
            if pal:
                pp = os.path.join(tmp, '%d.pal' % i)
                with open(pp, 'wb') as fh:
                    fh.write(pal)
            lines.append('\t'.join((rp, os.path.abspath(os.path.join(outdir, name + '.tif')), str(w), str(h), fmt,
                                    comp, pp)))
        jl = os.path.join(tmp, 'jobs.txt')
        with open(jl, 'w', encoding='utf-8') as fh:
            fh.write('\n'.join(lines) + '\n')
        out, rc = run_ps(PS_ENCODE, [jl], 600)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    status = {}
    for line in out.splitlines():
        parts = line.split('\t')
        if parts[0] in ('OK', 'ERR') and len(parts) >= 2:
            status[os.path.basename(parts[1])] = parts
    made = 0
    for name, fmt, comp, w, h, px, pal, d, rgba, why in jobs:
        s = status.get(name + '.tif')
        if not s or s[0] != 'OK':
            log('Windows could not write %s: %s' % (name, s[2] if s and len(s) > 2 else 'no result'))
            continue
        with open(os.path.join(outdir, name + '.tif'), 'rb') as fh:
            data = fh.read()
        try:
            tf = VTiff(data)
            ifd = tf.ifds[0]
            one = lambda tag, default=None: (tf.get(ifd, tag) or [default])[0]  # noqa: E731
            feats = ['windows-encoded', 'II' if tf.e == '<' else 'MM'] + (['bigtiff'] if tf.big else [])
            feats += ['compression:%d' % one(COMPRESSION, 1), 'photometric:%s' % one(PHOTOMETRIC),
                      'bps:%d' % one(BPS, 1), 'spp:%d' % one(SPP, 1)]
            if TILEWIDTH in ifd:
                feats.append('tiles:%dx%d' % (one(TILEWIDTH), one(TILELENGTH)))
            else:
                feats.append('strips:%d' % len(tf.get(ifd, STRIPOFFSETS, [])))
            for tag, label in ((PREDICTOR, 'predictor'), (PLANAR, 'planar'), (FILLORDER, 'fillorder'),
                               (T4OPTIONS, 't4options'), (T6OPTIONS, 't6options'), (SAMPLEFORMAT, 'sampleformat')):
                v = tf.get(ifd, tag)
                if v and v[0] != (1 if tag in (PREDICTOR, PLANAR, FILLORDER, SAMPLEFORMAT) else -1):
                    feats.append('%s:%d' % (label, v[0]))
            ex = tf.get(ifd, EXTRASAMPLES)
            if ex:
                feats.append('extrasamples:' + ','.join(str(x) for x in ex))
            icc = ICCPROFILE in ifd
            pages = len(tf.ifds)
        except Refuse as exn:
            log('cannot parse Windows file %s: %s' % (name, exn))
            continue
        side = name + ('.rgba' if d == 8 else '.rgba16')
        with open(os.path.join(outdir, side), 'wb') as fh:
            fh.write(sidecar_bytes(w, h, d, rgba))
        tol = 1 if fmt in ('Pbgra32', 'Prgba64') else 0
        st.cases.append(dict(file=name + '.tif', features=feats, width=w, height=h, pages=pages, orientation=1,
                             expected='pixels', tolerance=tol,
                             why='Written by Windows (WPF TiffBitmapEncoder, Compression=%s) from a %s bitmap (%s); '
                                 'the sidecar is the bitmap it was given.' % (comp, fmt, why),
                             icc=icc, bytes=len(data), sidecar=side, depth=d))
        made += 1
    log('%d of %d Windows-encoded files written' % (made, len(jobs)))


def windows_cause(c):
    """A short reason for a difference between Windows' decoder and the sidecar, from what we saw it do (the
    behaviour was found by looking at its output; this only labels it)."""
    f = set(c['features'])
    name = c['file']
    dec = c['windows']['decodes']
    bps = next((int(x[4:]) for x in f if x.startswith('bps:')), 0)

    def has(prefix):
        return any(x.startswith(prefix) for x in f)
    if 'bigtiff' in f:
        return 'has no BigTIFF support'
    if c['expected'] == 'refuse':
        return 'reads compression 12345 as uncompressed' if 'compression' in name else ''
    if has('broken:'):
        if not dec and 'photometric:6' in f:
            return 'does not decode YCbCr without JPEG'
        if not dec:
            return 'refuses the damaged file instead of decoding what it can'
        if 'extrasamples' in name:
            return 'takes the undeclared fourth sample as alpha'
        return 'shows the rows it cannot decode as opaque black (or all of them)'
    if not dec:
        if 'photometric:6' in f:
            return 'does not decode YCbCr without JPEG'
        if 'photometric:8' in f:
            return 'decodes only 8-bit three-sample CIELab'
        if 'sampleformat:3' in f:
            return 'does not decode %d-bit floats' % bps
        if 'photometric:3' in f and bps == 16:
            return 'does not decode 16-bit palettes'
        if 'predictor:2' in f and bps == 32:
            return 'does not undo predictor 2 on 32-bit samples'
        return 'does not decode %d-bit samples%s' % (bps, ' with alpha' if has('extrasamples') else
                                                     ', signed RGB' if 'sampleformat:2' in f else '')
    if 'sampleformat:2' in f:
        return 'ignores SampleFormat 2 (signed samples read as unsigned%s)' % (', 32-bit as float' if bps == 32 else '')
    if 'sampleformat:3' in f and bps == 16:
        return 'reads 16-bit floats as 16-bit integers'
    if bps == 32:
        return 'reads 32-bit unsigned integers as floats'
    if bps in (3, 5, 6, 7):
        return 'misreads %d-bit samples' % bps
    if bps in (10, 12, 14):
        return 'scales %d-bit samples by shifting left (v << %d), not to the full range' % (bps, 16 - bps)
    if has('extrasamples:0'):
        return 'takes an unspecified extra sample (ExtraSamples 0) as alpha'
    if 'photometric:5' in f:
        return 'converts CMYK to RGB with its own formula, not the naive one'
    if 'eofb-early' in f:
        return 'fills the rows after an early EOFB with black, not white'
    if 'compression:2' in f and 'photometric:1' in f:
        return 'does not reverse BlackIsZero for compression 2 (it does for Group 4)'
    if bps == 16 and c['windows']['max_diff'] == 1:
        return 'its 16-bit grey conversion is off by 1 in places (also on files it wrote itself)'
    return ''


def windows_decode(outdir, cases, log=print):
    """Windows' own decoder (WPF / WIC TIFF codec, colour profiles ignored) on every file; fills case['windows']."""
    tmp = tempfile.mkdtemp(prefix='gvg_tiff_wic_')
    try:
        lst = os.path.join(tmp, 'files.txt')
        with open(lst, 'w', encoding='utf-8') as fh:
            fh.write('\n'.join(os.path.abspath(os.path.join(outdir, c['file'])) for c in cases) + '\n')
        results = {}
        start = 0
        while start < len(cases):
            out, rc = run_ps(PS_DECODE, [lst, tmp, str(start)], 1200)
            last_begin = None
            for line in out.splitlines():
                parts = line.split('\t')
                if parts[0] == 'BEGIN':
                    last_begin = int(parts[1])
                elif parts[0] in ('OK', 'ERR'):
                    results[int(parts[1])] = parts
            done = [i for i in results if i >= start]
            if len(results) >= len(cases) or (last_begin is None and not done):
                break
            nxt = max(done) + 1 if done else start
            if last_begin is not None and last_begin not in results:      # the process died on this file
                results[last_begin] = ['ERR', str(last_begin), 'decoder process ended (exit %s)' % rc]
                nxt = last_begin + 1
            if nxt <= start:
                break
            start = nxt
        for i, c in enumerate(cases):
            r = results.get(i)
            if r is None or r[0] == 'ERR':
                c['windows'] = dict(decodes=False, max_diff=None,
                                    note=(r[2] if r and len(r) > 2 else 'no result')[:200])
                continue
            w, h, bpp, fmt, frames = int(r[2]), int(r[3]), int(r[4]), r[5], int(r[6])
            note = 'WIC %s' % fmt
            if frames != c['pages']:
                note += ', %d frames' % frames
            if c['expected'] != 'pixels':
                c['windows'] = dict(decodes=True, max_diff=None, note=note + '; decodes a file this suite expects '
                                    'to be refused')
                continue
            if (w, h) != (c['width'], c['height']):
                c['windows'] = dict(decodes=True, max_diff=None, note=note + '; size %dx%d' % (w, h))
                continue
            with open(os.path.join(tmp, '%d.raw' % i), 'rb') as fh:
                raw = fh.read()
            with open(os.path.join(outdir, c['sidecar']), 'rb') as fh:
                side = fh.read()[8:]
            d = c['depth']
            if bpp == 8:
                v16 = struct.unpack('<%dH' % (len(raw) // 2), raw)
                got = list(v16) if d == 16 else [(v * 255 + 32767) // 65535 for v in v16]
            else:
                got = []
                for k in range(0, len(raw), 4):
                    b, g_, r_, a = raw[k:k + 4]
                    got += [r_, g_, b, a]
                if d == 16:
                    got = [v * 257 for v in got]
            want = list(side) if d == 8 else list(struct.unpack('<%dH' % (len(side) // 2), side))
            diff = max((abs(a - b) for a, b in zip(got, want)), default=0)
            if d == 16:
                note += ' (16-bit units)'
            c['windows'] = dict(decodes=True, max_diff=diff, note=note)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    for c in cases:
        wv = c['windows']
        bad = not wv['decodes'] or (c['expected'] == 'refuse') or (wv['max_diff'] is not None and
                                                                     wv['max_diff'] > c['tolerance'])
        if bad and c['expected'] != 'refuse' or (c['expected'] == 'refuse' and wv['decodes']):
            why = windows_cause(c)
            if why:
                wv['note'] = 'WIC ' + why + ' | ' + wv['note'] if not wv['decodes'] else wv['note'] + '; ' + why
    ok = sum(1 for c in cases if c['windows']['decodes'])
    log('Windows decodes %d of %d files' % (ok, len(cases)))


def write_cases(outdir, cases):
    with open(os.path.join(outdir, 'cases.json'), 'w') as fh:
        json.dump(cases, fh, indent=1)


# ------------------------------------------------------------------------------------------------ CLI

def cmd_suite(a):
    st = build_suite(a.outdir, a.seed)
    if not a.no_windows:
        windows_encode(a.outdir, st, a.seed)
    write_cases(a.outdir, st.cases)
    if not a.no_windows:
        windows_decode(a.outdir, st.cases)
        write_cases(a.outdir, st.cases)
    total = sum(os.path.getsize(os.path.join(a.outdir, f)) for f in os.listdir(a.outdir))
    print('%d TIFFs in %s (%.1f MB with sidecars), listed in cases.json' % (len(st.cases), a.outdir, total / 1e6))


def cmd_verify(a):
    return verify_dir(a.dir)


def cmd_windows(a):
    with open(os.path.join(a.dir, 'cases.json')) as fh:
        cases = json.load(fh)
    windows_decode(a.dir, cases)
    write_cases(a.dir, cases)


def main(argv=None):
    ap = argparse.ArgumentParser(description='TIFF test files for GVG, with sidecars, and a checking reader.')
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('suite', help='write the test files')
    p.add_argument('outdir')
    p.add_argument('--seed', type=int, default=1)
    p.add_argument('--no-windows', action='store_true', help='skip the Windows encoder and decoder')
    p.set_defaults(fn=cmd_suite)
    p = sub.add_parser('verify', help='read every file back with the checking reader')
    p.add_argument('dir')
    p.set_defaults(fn=cmd_verify)
    p = sub.add_parser('windows', help='run Windows\' decoder again and update cases.json')
    p.add_argument('dir')
    p.set_defaults(fn=cmd_windows)
    a = ap.parse_args(argv)
    return a.fn(a) or 0


if __name__ == '__main__':
    sys.exit(main())
