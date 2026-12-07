# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""BMP, ICO and CUR test files for GVG's own decoders, each with the picture it should decode to.

Written only from Microsoft's published documentation on learn.microsoft.com: BITMAPFILEHEADER, BITMAPCOREHEADER,
BITMAPCOREINFO, BITMAPINFOHEADER (the GDI page and the Windows CE 3.0 / 5.0 pages), BITMAPV4HEADER, BITMAPV5HEADER,
CIEXYZ, "Bitmap Storage", "Bitmap Compression", [MS-WMF] (Compression, LogicalColorSpace, LogicalColorSpaceV5,
BitmapV4Header, BitmapV5Header, 3.1.6 RLE compression), the "Icons" technical article (John Hornick, 1995), ICONRESDIR,
CURSORDIR, RESDIR and NEWHEADER, and "Icons (Design basics)"; the ICC profile from the ICC specification (ICC.1:2001-04);
the PNG payloads from the PNG specification; BI_JPEG payloads through tests\\jpeg_enc.py. No other decoder's source was
read. Standard library only. The OS/2 2.x 64-byte header is not included (no IBM publication of it could be found).

Commands
  suite OUTDIR [--no-windows]  write every file, its NAME.rgba sidecar and OUTDIR\\cases.json, then decode every file
                               with Windows' own decoder (WIC, through PowerShell and System.Windows.Media.Imaging) and
                               record per file in cases.json where Windows and these rules part
  windows OUTDIR               only the Windows comparison (updates cases.json)
  verify OUTDIR                read every file back with the separate parser at the end of this script (it shares no
                               code with the generator) and check it against its sidecar and cases.json

Sidecar NAME.rgba: u32 width, u32 height (little-endian), then width*height*4 bytes R, G, B, A, 8 bits, straight
(not premultiplied) alpha, top row first: what the decoder should give before any colour management. A file the
decoder should refuse has a sidecar of width 0 and height 0 and no pixels.

cases.json: a list of {file, features, width, height, expected ("pixels" | "refuse"), why, tolerance, colour_space,
alpha0_rgb_any, entry (ICO/CUR: which directory entry the sidecar shows), windows {decodes, max_diff, note}}.
colour_space is what the header says, null for headers without colour-space fields: {"type": "sRGB" (cs_type "sRGB"
or "Win "), "calibrated" (endpoints, gammas), "embedded" (profile_data = offset from the start of the BITMAPV5HEADER,
file_offset, size, valid), "linked" (path, never to be opened) or "unknown"}. alpha0_rgb_any: the colour of pixels
whose alpha is 0 is not defined by the file; compare only their alpha. tolerance: largest allowed difference per
channel (0 except BI_JPEG, whose inverse DCT and colour conversion T.81 leaves open: 3). max_diff in "windows" is the
largest difference from the sidecar (alpha only where alpha0_rgb_any and the sidecar's alpha is 0); for ICO/CUR it is
against the closest of Windows' frames of the sidecar's size (WIC decodes every entry as a frame, in its own order).

Rules the sidecars follow. [doc: page] = the documentation says so; [ours] = the documentation is silent or unclear and
this is our choice (most follow what browsers do).
  File layout   BITMAPFILEHEADER then the info header, its masks and colour table [doc: Bitmap Storage]; the pixels
                start at bfOffBits [doc: BITMAPFILEHEADER], wherever that is (gaps are skipped); bfSize, bfReserved*,
                biSizeImage of BI_RGB/BI_BITFIELDS, biPlanes, the resolution and biClrImportant are ignored [ours].
                bfOffBits that points inside the headers (0, say) is taken as "the pixels follow the colour table"
                [ours]; bfOffBits at or past the end of the file: refuse.
  Headers       biSize 12: BITMAPCOREHEADER, WORD width and height, bottom-up, RGBTRIPLE colour table, 1/4/8/24 bpp
                [doc: BITMAPCOREHEADER, BITMAPCOREINFO]. 40: BITMAPINFOHEADER. 52 and 56 (no Microsoft page; laid
                out as the first 52/56 bytes of BITMAPV4HEADER: the RGB masks, then the alpha mask) [ours]. 108:
                BITMAPV4HEADER, 124: BITMAPV5HEADER [doc]. Longer than 40: the fields that fit are read, the rest
                skipped (so 140 = V5 plus 16 unknown bytes) [ours]. 13..39, or a header past the end: refuse.
  Size          width <= 0, height 0, height -2^31: refuse. Negative height = top-down [doc: BITMAPINFOHEADER].
                Refuse when the stride times |height| or 4*width*|height| does not fit in 32 bits [ours].
  Rows          each row padded to a multiple of 4 bytes, stride = ((width*bpp + 31) & ~31) / 8 [doc: BITMAPINFOHEADER
                (DirectShow page), BITMAPCOREINFO]; padding and unused low bits of a row's last byte are ignored even
                when not zero [ours]. Bottom-up unless the height is negative.
  Palettes      1, 2, 4, 8 bpp; pixels packed from the most significant bits [doc for 1 and 4 bpp; 2 bpp (Windows CE,
                "four possible color values") read the same way, ours]. Entries = biClrUsed, or 2^bpp when 0 [doc:
                biClrUsed]; RGBQUAD blue, green, red, reserved (reserved ignored even when not 0) [doc/ours]. The
                colour table ends at bfOffBits at the latest [ours]; a core header's table has 2^bpp entries unless
                bfOffBits leaves room for fewer [ours: BITMAPCOREINFO says only "up to"]. Only the first 2^bpp entries
                can be indexed; an index at or past the table's end is opaque black [ours]. 16/24/32 bpp: a colour
                table of biClrUsed entries may follow (after the masks) and is not used for the pixels [doc: biClrUsed].
  16 bpp        BI_RGB: 5-5-5, blue in the low bits, the top bit unused [doc]. 24 bpp: blue, green, red [doc].
  32 bpp        BI_RGB: blue, green, red, then a byte the documentation calls unused. It is alpha when any pixel's is
                not 0, else every pixel is opaque [ours, as browsers]; also with a V3-V5 header whose alpha mask is set.
  Bitfields     BI_BITFIELDS, 16 and 32 bpp [doc]: with a 40-byte header three DWORD masks (red, green, blue) follow it
                [doc]; with a 52+ byte header the masks are its fields, the alpha mask from 56 bytes on [doc for V4/V5].
                BI_ALPHABITFIELDS (Windows CE .NET 4.0; value 6, which the page does not give - the Windows SDK value):
                four DWORD masks red, green, blue, alpha follow a 40-byte header [doc: CE 5.0 page]. A channel of n
                bits becomes round(v * 255 / (2^n - 1)) (never exactly .5, so no tolerance) [ours], also for n > 8.
                An alpha mask (BI_ALPHABITFIELDS, or a 56+ byte header with BI_BITFIELDS) always gives alpha, even
                when every pixel's is 0; without one, opaque [ours]. A 40-byte BI_BITFIELDS header has no alpha mask
                even if the bytes after its three masks look like one [ours]. Bits outside the masks are ignored.
                A red, green or blue mask of 0 gives 0 for that channel [ours]; all three 0, a mask that is not
                contiguous [doc: "must be contiguous"], or BI_BITFIELDS at another depth [doc: 16 and 32 only]: refuse.
                Overlapping masks ("should not overlap") are each read on their own [ours].
  RLE           BI_RLE8 (8 bpp) and BI_RLE4 (4 bpp) [doc: Bitmap Compression, MS-WMF 3.1.6]: encoded runs (RLE4
                alternating the high and low nibble), absolute runs of 3..255 indices padded to a 16-bit boundary,
                00 00 end of line, 00 01 end of bitmap, 00 02 dx dy delta: right and "up", i.e. on to later rows of
                the data [doc]. The data runs from bfOffBits to the end of the file; biSizeImage is not trusted [ours].
                Pixels the data never sets (after a delta, an early end of line or end of bitmap, data that stops)
                are transparent black (0,0,0,0) [ours, as browsers; MS-WMF's example assumes index 0], and their
                colour is left open (alpha0_rgb_any). Runs past the right edge are clipped, nothing wraps to the next
                row; data past the last row is ignored; a stream that just stops (no end of bitmap, cut inside a run)
                keeps what it drew, including the indices of a cut absolute run that are there [ours]. RLE with a
                negative height ("cannot be compressed" [doc]) is decoded top-down [ours, forgiving].
  JPEG/PNG      BI_JPEG / BI_PNG: biBitCount 0, biWidth/biHeight the image's, biSizeImage the size of the JPEG or PNG
                data at bfOffBits [doc]; the image is the JPEG's or PNG's (biBitCount is not trusted) [ours]. JPEG
                tolerance 3 (4:4:4, T.81 float IDCT and T.871 colour conversion in the sidecar).
  Colour space  LCS_CALIBRATED_RGB 0, LCS_sRGB 'sRGB', LCS_WINDOWS_COLOR_SPACE 'Win ', PROFILE_LINKED 'LINK',
                PROFILE_EMBEDDED 'MBED' [doc: MS-WMF]; endpoints FXPT2DOT30 [doc: CIEXYZ]; gammas: "16.16" on the
                GDI pages but "8.8 shifted left 8" in MS-WMF; the files use values valid in both. ProfileData is the
                offset from the start of the BITMAPV5HEADER, the profile normally after the pixels [doc]; a linked
                profile is a code page 1252 file name that the decoder must never open. The sidecar holds the pixels
                as stored; cases.json records the colour space.
  Truncation    Pixel data cut short: every pixel whose bits are all in the file is decoded, the rest is transparent
                black (alpha0_rgb_any) [ours]; nothing at all, or a header or colour table cut short: refuse.
  ICO / CUR     ICONDIR (idType 1 icon, 2 cursor), ICONDIRENTRY, ICONIMAGE = BITMAPINFOHEADER (height doubled),
                colour table, XOR bits, then the 1-bpp AND mask, rows padded to 4 bytes [doc: Icons]; 0 in the
                directory means 256 [doc: ICONRESDIR, CURSORDIR]. An entry may be a PNG file instead [ours: the design
                guide only says the 256x256 image should be "compressed"]. A cursor's directory has the hotspot where
                an icon has wPlanes and wBitCount [ours: the resource format puts it in a LOCALHEADER], so the bit
                depth comes from the image itself (biBitCount; PNG: bits per sample x samples). AND bit set =
                transparent (alpha 0, colour left open), clear = the XOR colour, opaque; 32-bit entries use their own
                alpha unless every pixel's is 0, then the AND mask [ours]. The sidecar is the entry a viewer should
                show: the largest (directory width x height), at equal size the deepest; if it cannot be decoded, the
                next one in that order [ours; the article's "Which Image?" picks by display size and depth].
"""
import argparse
import base64
import json
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))

BI_RGB, BI_RLE8, BI_RLE4, BI_BITFIELDS, BI_JPEG, BI_PNG, BI_ALPHABITFIELDS = range(7)
BI_CMYK = 11
LCS_CALIBRATED_RGB = 0
LCS_sRGB = 0x73524742
LCS_WINDOWS_COLOR_SPACE = 0x57696E20
PROFILE_LINKED = 0x4C494E4B
PROFILE_EMBEDDED = 0x4D424544
LCS_GM_BUSINESS, LCS_GM_GRAPHICS, LCS_GM_IMAGES, LCS_GM_ABS_COLORIMETRIC = 1, 2, 4, 8
PNG_SIG = b'\x89PNG\r\n\x1a\n'


# ================================================================================================ generator side

class Rng:
    """xorshift32: the files depend only on the seeds."""
    def __init__(self, seed):
        self.s = ((seed * 0x9E3779B1) + 0x6D2B79F5) & 0xFFFFFFFF or 1

    def next(self):
        x = self.s
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        self.s = x
        return x

    def below(self, n):
        return self.next() % n


def row_stride(w, bpp):
    return (w * bpp + 31) // 32 * 4


def make_palette(n, seed):
    """n random colours, none close to the black that indices past the table's end give."""
    rng = Rng(seed)
    pal = []
    for _ in range(n):
        c = (rng.below(256), rng.below(256), rng.below(256))
        if max(c) < 40:
            c = (c[0] + 60, c[1] + 60, c[2] + 60)
        pal.append(c)
    return pal


def quad(pal, reserved=None):
    return b''.join(bytes((b, g, r, reserved[i] if reserved else 0)) for i, (r, g, b) in enumerate(pal))


def triple(pal):
    return b''.join(bytes((b, g, r)) for r, g, b in pal)


def rgba_indexed(rows, pal, usable=None):
    n = len(pal) if usable is None else usable
    out = bytearray()
    for row in rows:
        for i in row:
            if i < n:
                r, g, b = pal[i]
                out += bytes((r, g, b, 255))
            else:
                out += b'\x00\x00\x00\xff'
    return out


def index_rows(w, h, vmax, seed):
    """Index picture top row first: diagonal bands (so a flip shows) with random indices sprinkled in."""
    rng = Rng(seed)
    rows = []
    for y in range(h):
        row = []
        for x in range(w):
            v = (x + 3 * y) % vmax
            if rng.below(4) == 0:
                v = (rng.next() >> 8) % vmax
            row.append(v)
        rows.append(row)
    return rows


def run_rows(w, h, vmax, seed, maxrun=None):
    """Index picture for RLE: runs of one index (some long) and stretches of differing ones."""
    rng = Rng(seed)
    maxrun = maxrun or max(2, w // 2)
    rows = []
    for _ in range(h):
        row = []
        while len(row) < w:
            if rng.below(5) < 3:
                row += [rng.below(vmax)] * (1 + rng.below(maxrun))
            else:
                for _ in range(1 + rng.below(7)):
                    row.append(rng.below(vmax))
        rows.append(row[:w])
    return rows


def pack_indexed(rows, bpp, top_down, junk=False):
    """1/2/4/8-bit rows, most significant bits first; junk sets the unused low bits of the last byte and the padding."""
    w = len(rows[0])
    st = row_stride(w, bpp)
    out = []
    per = 8 // bpp
    for row in rows:
        b = bytearray(st)
        if bpp == 8:
            b[:w] = bytes(row)
        else:
            for x, v in enumerate(row):
                b[x // per] |= v << (8 - bpp * (x % per + 1))
        if junk:
            used = w * bpp
            if used % 8:
                b[used // 8] |= (1 << (8 - used % 8)) - 1
            for i in range((used + 7) // 8, st):
                b[i] = 0xA5
        out.append(bytes(b))
    if not top_down:
        out.reverse()
    return b''.join(out)


def design_rgb(w, h, seed):
    """RGB picture (bytes, top row first): a bilinear gradient between four random corners, a flat rectangle,
    speckles, and black, white, red, green, blue in the top-left pixels."""
    rng = Rng(seed)
    c = [[rng.below(256) for _ in range(3)] for _ in range(4)]
    rx0, ry0 = rng.below(w), rng.below(h)
    rx1, ry1 = min(w, rx0 + 1 + w // 3), min(h, ry0 + 1 + h // 3)
    rc = bytes(rng.below(256) for _ in range(3))
    out = bytearray(w * h * 3)
    den = (w - 1) if w > 1 else 1
    for y in range(h):
        fy = y / (h - 1) if h > 1 else 0.0
        row = bytearray(w * 3)
        for i in range(3):
            lft = c[0][i] + (c[2][i] - c[0][i]) * fy
            rgt = c[1][i] + (c[3][i] - c[1][i]) * fy
            d = (rgt - lft) / den
            row[i::3] = bytes(int(lft + d * x + 0.5) for x in range(w))
        if ry0 <= y < ry1:
            row[rx0 * 3:rx1 * 3] = rc * (rx1 - rx0)
        for x in range((11 - y % 11) % 11, w, 11):
            row[x * 3:x * 3 + 3] = bytes(rng.below(256) for _ in range(3))
        out[y * w * 3:(y + 1) * w * 3] = row
    for i, s in enumerate(((0, 0, 0), (255, 255, 255), (255, 0, 0), (0, 255, 0), (0, 0, 255))[:w]):
        out[i * 3:i * 3 + 3] = bytes(s)
    return out


def design_alpha(w, h, seed):
    """Alpha plane: patches of 0 and 255 and a ramp with noise between them."""
    rng = Rng(seed)
    out = bytearray(w * h)
    for y in range(h):
        for x in range(w):
            k = (x // 3 + y // 3) % 6
            if k == 0:
                a = 0
            elif k == 1:
                a = 255
            else:
                a = (x * 255 // max(1, w - 1) + rng.below(40)) % 256
            out[y * w + x] = a
    return out


def rgba_from_rgb(rgb, alpha=None):
    n = len(rgb) // 3
    out = bytearray(n * 4)
    out[0::4] = rgb[0::3]
    out[1::4] = rgb[1::3]
    out[2::4] = rgb[2::3]
    out[3::4] = alpha if alpha is not None else b'\xff' * n
    return out


def pack24(rgb, w, h, top_down, junk=False):
    st = row_stride(w, 24)
    pad = bytes([0x5A if junk else 0]) * (st - 3 * w)
    rows = []
    for y in range(h):
        src = rgb[y * w * 3:(y + 1) * w * 3]
        row = bytearray(src)
        row[0::3] = src[2::3]
        row[2::3] = src[0::3]
        rows.append(bytes(row) + pad)
    if not top_down:
        rows.reverse()
    return b''.join(rows)


def pack_words(vals, w, h, bpp, top_down, junk=False):
    st = row_stride(w, bpp)
    sz = bpp // 8
    fmt = '<H' if bpp == 16 else '<I'
    rows = []
    for y in range(h):
        row = bytearray(st)
        for x in range(w):
            struct.pack_into(fmt, row, x * sz, vals[y * w + x])
        if junk:
            for i in range(w * sz, st):
                row[i] = 0xC3
        rows.append(bytes(row))
    if not top_down:
        rows.reverse()
    return b''.join(rows)


def scale_to_8(v, n):
    """round(v * 255 / (2^n - 1)), exactly, in integers."""
    m = (1 << n) - 1
    return (2 * v * 255 + m) // (2 * m)


def gen_channel(raw, mask):
    if not mask:
        return None
    low = mask & -mask
    return scale_to_8((raw & mask) // low, (mask // low).bit_length())


def bitfield_values(w, h, bpp, masks, seed, junk=True):
    """Raw pixels: each masked field cycles through 0, its maximum, half of it and random values (out of step with
    the other fields); bits outside every mask are random when junk."""
    rng = Rng(seed)
    union = 0
    for m in masks:
        union |= m
    full = (1 << bpp) - 1
    vals = []
    for i in range(w * h):
        raw = 0
        for ci, m in enumerate(masks):
            if not m:
                continue
            low = m & -m
            top = m // low
            k = (i + 3 * ci) % 9
            v = 0 if k == 0 else top if k == 1 else top // 2 if k == 2 else rng.below(top + 1)
            raw |= v * low
        if junk:
            raw |= rng.next() & full & ~union
        vals.append(raw)
    return vals


def rgba_bitfields(vals, masks, alpha_used):
    out = bytearray()
    for raw in vals:
        px = []
        for m in masks[:3]:
            v = gen_channel(raw, m)
            px.append(0 if v is None else v)
        a = gen_channel(raw, masks[3]) if alpha_used and masks[3] else None
        px.append(255 if a is None else a)
        out += bytes(px)
    return out


def fx30(v):
    return int(round(v * (1 << 30)))


def hdr(size, w, h, bpp, comp=BI_RGB, size_image=0, clr_used=0, clr_important=0, planes=1, masks=(0, 0, 0, 0),
        cs=None, xppm=2835, yppm=2835):
    """BITMAPCOREHEADER (12), BITMAPINFOHEADER (40), the 52/56-byte ones, BITMAPV4HEADER (108), BITMAPV5HEADER (124),
    or longer with zeros after the V5 fields."""
    if size == 12:
        return struct.pack('<IHHHH', 12, w, h, planes, bpp)
    b = struct.pack('<IiiHHIIiiII', size, w, h, planes, bpp, comp, size_image, xppm, yppm, clr_used, clr_important)
    cs = cs or {}
    if size >= 52:
        b += struct.pack('<III', *masks[:3])
    if size >= 56:
        b += struct.pack('<I', masks[3])
    if size >= 108:
        b += struct.pack('<I', cs.get('cstype', LCS_sRGB))
        b += struct.pack('<9i', *cs.get('endpoints_raw', [0] * 9))
        b += struct.pack('<III', *cs.get('gamma_raw', (0, 0, 0)))
    if size >= 124:
        b += struct.pack('<IIII', cs.get('intent', LCS_GM_IMAGES), cs.get('pdata', 0), cs.get('psize', 0), 0)
    return b + bytes(max(0, size - len(b)))


def bmp(header, bits, pre=b'', gap=b'', tail=b'', off=None, size=None, res=(0, 0), magic=b'BM'):
    """File header + info header + pre (masks, colour table) + gap + bits + tail."""
    o = 14 + len(header) + len(pre) + len(gap) if off is None else off
    body = header + pre + gap + bits + tail
    s = 14 + len(body) if size is None else size
    return magic + struct.pack('<IHHI', s, res[0], res[1], o) + body


def cs_json(cs, hdrsize):
    if hdrsize < 108:
        return None
    t = cs.get('cstype', LCS_sRGB)
    rec = {}
    if t == LCS_sRGB:
        rec = {'type': 'sRGB', 'cs_type': 'sRGB'}
    elif t == LCS_WINDOWS_COLOR_SPACE:
        rec = {'type': 'sRGB', 'cs_type': 'Win '}
    elif t == LCS_CALIBRATED_RGB:
        e = list(cs.get('endpoints_raw', [0] * 9))
        g = list(cs.get('gamma_raw', (0, 0, 0)))
        rec = {'type': 'calibrated', 'endpoints': [[round(e[3 * i + j] / 2.0 ** 30, 6) for j in range(3)]
                                                   for i in range(3)],
               'endpoints_fxpt2dot30': e, 'gamma': [round(v / 65536.0, 6) for v in g],
               'gamma_raw': ['0x%08X' % v for v in g]}
        if cs.get('note'):
            rec['note'] = cs['note']
    elif t == PROFILE_EMBEDDED:
        rec = {'type': 'embedded', 'profile_data': cs.get('pdata', 0), 'file_offset': 14 + cs.get('pdata', 0),
               'size': cs.get('psize', 0), 'valid': cs.get('valid', True)}
    elif t == PROFILE_LINKED:
        rec = {'type': 'linked', 'profile_data': cs.get('pdata', 0), 'file_offset': 14 + cs.get('pdata', 0),
               'size': cs.get('psize', 0), 'path': cs.get('path')}
    else:
        rec = {'type': 'unknown', 'cs_type': '0x%08X' % t}
    if hdrsize >= 124:
        rec['intent'] = cs.get('intent', LCS_GM_IMAGES)
    return rec


# ------------------------------------------------------------------------------------------------ RLE

def rle_bytes(ops, bpp):
    """ops: ('run', n, index or (hi, lo)), ('abs', indices[, opts]), ('eol',), ('eob',), ('delta', dx, dy),
    ('bytes', raw). abs opts: declared (count byte when the data is cut short), pad (padding byte), nibble (the
    unused low nibble of an odd RLE4 run)."""
    out = bytearray()
    for op in ops:
        k = op[0]
        if k == 'run':
            v = op[2]
            out += bytes((op[1], v if bpp == 8 else (v[0] << 4) | v[1]))
        elif k == 'abs':
            idx = op[1]
            o = op[2] if len(op) > 2 else {}
            declared = o.get('declared', len(idx))
            assert 3 <= declared <= 255
            out += bytes((0, declared))
            if bpp == 8:
                d = bytearray(idx)
            else:
                d = bytearray()
                for j in range(0, len(idx), 2):
                    lo = idx[j + 1] if j + 1 < len(idx) else o.get('nibble', 0)
                    d.append((idx[j] << 4) | lo)
            out += d
            if declared == len(idx) and len(d) % 2:
                out.append(o.get('pad', 0))
        elif k == 'eol':
            out += b'\x00\x00'
        elif k == 'eob':
            out += b'\x00\x01'
        elif k == 'delta':
            out += bytes((0, 2, op[1], op[2]))
        elif k == 'bytes':
            out += op[1]
        else:
            raise ValueError(k)
    return bytes(out)


def rle_model(ops, w, h, bpp):
    """What the ops draw: indices in data row order (row 0 first in the data), None where nothing is drawn."""
    canvas = [None] * (w * h)
    x = y = 0
    for op in ops:
        k = op[0]
        if k in ('eob', 'bytes'):
            break
        if k == 'eol':
            x, y = 0, y + 1
            continue
        if k == 'delta':
            x, y = x + op[1], y + op[2]
            continue
        if k == 'run':
            n, v = op[1], op[2]
            seq = [v] * n if bpp == 8 else [v[j & 1] for j in range(n)]
        else:
            seq = op[1]
        for v in seq:
            if x < w and y < h:
                canvas[y * w + x] = v
            x += 1
    return canvas


def rle_compress(rows, bpp, eol_last=False, eob=True, use_abs=True):
    """Ops for rows given in data order: runs of 3+ equal indices as encoded runs (split at 255), other stretches of
    3+ as absolute runs, shorter ones as runs of 1."""
    ops = []

    def run(n, v):
        ops.append(('run', n, v if bpp == 8 else (v, v)))

    for ri, row in enumerate(rows):
        lit = []

        def flush():
            while lit:
                if len(lit) >= 3 and use_abs:
                    chunk = lit[:255]
                    ops.append(('abs', list(chunk)))
                    del lit[:len(chunk)]
                else:
                    run(1, lit.pop(0))

        i = 0
        while i < len(row):
            j = i
            while j < len(row) and row[j] == row[i]:
                j += 1
            n = j - i
            if n >= 3 or not use_abs:
                flush()
                while n:
                    k = min(n, 255)
                    run(k, row[i])
                    n -= k
            else:
                lit.extend(row[i:j])
            i = j
        flush()
        if ri < len(rows) - 1 or eol_last:
            ops.append(('eol',))
    if eob:
        ops.append(('eob',))
    return ops


# ------------------------------------------------------------------------------------------------ PNG, JPEG, ICC

def png_chunk(typ, body):
    return struct.pack('>I', len(body)) + typ + body + struct.pack('>I', zlib.crc32(typ + body) & 0xFFFFFFFF)


def png_bytes(w, h, rgba, alpha=True):
    """8-bit RGBA (colour type 6) or RGB (2) PNG; row filters cycle through None, Sub, Up, Average, Paeth."""
    ch = 4 if alpha else 3
    raw = bytearray()
    prev = bytearray(w * ch)
    for y in range(h):
        src = rgba[y * w * 4:(y + 1) * w * 4]
        if alpha:
            line = bytearray(src)
        else:
            line = bytearray(w * 3)
            line[0::3], line[1::3], line[2::3] = src[0::4], src[1::4], src[2::4]
        ft = y % 5
        f = bytearray(len(line))
        for i in range(len(line)):
            a = line[i - ch] if i >= ch else 0
            b = prev[i]
            c = prev[i - ch] if i >= ch else 0
            if ft == 0:
                p = 0
            elif ft == 1:
                p = a
            elif ft == 2:
                p = b
            elif ft == 3:
                p = (a + b) // 2
            else:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                p = a if pa <= pb and pa <= pc else b if pb <= pc else c
            f[i] = (line[i] - p) & 255
        raw.append(ft)
        raw += f
        prev = line
    ihdr = struct.pack('>IIBBBBB', w, h, 8, 6 if alpha else 2, 0, 0, 0)
    return PNG_SIG + png_chunk(b'IHDR', ihdr) + png_chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + png_chunk(b'IEND', b'')


def jpeg_payload(w, h, seed, quality=90):
    """Baseline 4:4:4 JFIF from tests\\jpeg_enc.py, and the picture a T.81 decoder gives: the A.3.3 inverse DCT of
    the dequantized coefficients (double precision, direct sum), level shift, round, clamp, then T.871's YCbCr to
    RGB, rounded and clamped."""
    sys.path.insert(0, HERE)
    import jpeg_enc as je
    rgb = je.synth(w, h, seed, 'mix')
    samp = [(1, 1)] * 3
    fr = je.build_frame(rgb, w, h, samp, quality)
    data, _ = je.encode(fr, je.Opts(sampling=samp, quality=quality))
    cos = [[(math.sqrt(0.5) if u == 0 else 1.0) * 0.5 * math.cos((2 * x + 1) * u * math.pi / 16) for x in range(8)]
           for u in range(8)]
    planes = []
    for c in fr.comps:
        qt = fr.qts[c.tq]
        plane = bytearray(w * h)
        for by in range(c.bh):
            for bx in range(c.bw):
                blk = c.blocks[by * c.gw + bx]
                F = [blk[i] * qt[i] for i in range(64)]
                for y in range(8):
                    py = by * 8 + y
                    if py >= h:
                        break
                    for x in range(8):
                        px = bx * 8 + x
                        if px >= w:
                            break
                        s = 0.0
                        for v in range(8):
                            cv = cos[v][y]
                            for u in range(8):
                                s += cos[u][x] * cv * F[v * 8 + u]
                        plane[py * w + px] = min(255, max(0, int(math.floor(s + 128 + 0.5))))
        planes.append(plane)
    out = bytearray()
    for Y, Cb, Cr in zip(*planes):
        r = Y + 1.402 * (Cr - 128)
        g = Y - 0.344136 * (Cb - 128) - 0.714136 * (Cr - 128)
        b = Y + 1.772 * (Cb - 128)
        out += bytes(min(255, max(0, int(math.floor(v + 0.5)))) for v in (r, g, b))
        out.append(255)
    return data, out


def icc_profile():
    """A small ICC v2.1 display profile (ICC.1:2001-04): header, tag table, desc, cprt, wtpt, r/g/bXYZ (sRGB
    primaries adapted to D50) and one shared-value gamma-2.2 curv per channel."""
    def s15(v):
        return struct.pack('>i', int(round(v * 65536)))

    def xyz(x, y, z):
        return b'XYZ \0\0\0\0' + s15(x) + s15(y) + s15(z)

    curv = b'curv\0\0\0\0' + struct.pack('>IH', 1, 0x0233) + b'\0\0'
    text = b'GVG BMP test profile: sRGB primaries, gamma 2.2'
    desc = (b'desc\0\0\0\0' + struct.pack('>I', len(text) + 1) + text + b'\0' + struct.pack('>II', 0, 0) +
            struct.pack('>HB', 0, 0) + bytes(67))
    cprt = b'text\0\0\0\0' + b'No copyright, use freely\0'
    tags = [(b'desc', desc), (b'cprt', cprt), (b'wtpt', xyz(0.9642, 1.0, 0.8249)),
            (b'rXYZ', xyz(0.4361, 0.2225, 0.0139)), (b'gXYZ', xyz(0.3851, 0.7169, 0.0971)),
            (b'bXYZ', xyz(0.1431, 0.0606, 0.7141)), (b'rTRC', curv), (b'gTRC', curv), (b'bTRC', curv)]
    start = 128 + 4 + 12 * len(tags)
    table = struct.pack('>I', len(tags))
    body = b''
    for sig, d in tags:
        table += sig + struct.pack('>II', start + len(body), len(d))
        body += d + bytes((-len(d)) % 4)
    size = 128 + len(table) + len(body)
    head = (struct.pack('>I', size) + b'\0\0\0\0' + struct.pack('>I', 0x02100000) + b'mntrRGB XYZ ' +
            struct.pack('>6H', 2026, 11, 28, 0, 0, 0) + b'acspMSFT' + bytes(4 + 4 + 4 + 8) + struct.pack('>I', 0) +
            s15(0.9642) + s15(1.0) + s15(0.8249) + bytes(4))
    head += bytes(128 - len(head))
    return head + table + body


# ------------------------------------------------------------------------------------------------ ICO / CUR

def icon_shape(w, h):
    """Distance from the centre in ellipse radii, per pixel (top row first); > 1 is outside."""
    cx, cy = (w - 1) / 2.0, (h - 1) / 2.0
    rx, ry = w * 0.46, h * 0.46
    return [((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2 for y in range(h) for x in range(w)]


def icon_entry(w, h, bpp, seed, mode='mask', sizeimage=True, kind='dib'):
    """One icon/cursor image. DIB: BITMAPINFOHEADER (height doubled), colour table, XOR bits, AND mask, bottom-up.
    mode for 32 bpp: alpha (own alpha, AND mask agrees), conflict (own alpha, random AND mask), alpha0 (alpha bytes
    all 0, so the AND mask decides). kind png / png-rgb: a PNG of the same picture. Returns a dict with blob, the
    expected RGBA and whether transparent pixels' colour is open."""
    rng = Rng(seed)
    dist = icon_shape(w, h)
    mask = [1 if d > 1 else 0 for d in dist]
    rgb = design_rgb(w, h, seed)
    alpha = bytearray(min(255, max(0, int(255 * (1 - d) / 0.25))) if d > 0.75 else 255 for d in dist)
    if kind in ('png', 'png-rgb'):
        rgba = rgba_from_rgb(rgb, alpha if kind == 'png' else None)
        blob = png_bytes(w, h, rgba, kind == 'png')
        return {'w': w, 'h': h, 'bpp': 32 if kind == 'png' else 24, 'kind': 'png', 'blob': blob, 'rgba': rgba,
                'alpha0': False}
    pal = b''
    alpha0 = True
    if bpp <= 8:
        n = 1 << bpp
        p = [(0, 0, 0), (255, 255, 255)] if bpp == 1 else make_palette(n, seed)
        idx = []
        for y in range(h):
            for x in range(w):
                i = y * w + x
                if mask[i]:
                    idx.append(n - 1 if i % 5 == 0 else 0)     # some "inverted screen" pixels: AND 1, XOR not 0
                else:
                    idx.append(((x * n) // w + (y * 5) // h + rng.below(2)) % n)
        rows = [idx[y * w:(y + 1) * w] for y in range(h)]
        xor = pack_indexed(rows, bpp, False)
        pal = quad(p)
        rgba = bytearray()
        for i, v in enumerate(idx):
            rgba += b'\x00\x00\x00\x00' if mask[i] else bytes(p[v]) + b'\xff'
    elif bpp == 24:
        xor = pack24(rgb, w, h, False)
        rgba = rgba_from_rgb(rgb)
        for i in range(w * h):
            if mask[i]:
                rgba[i * 4:i * 4 + 4] = b'\x00\x00\x00\x00'
    elif bpp == 32:
        stored = bytearray(w * h) if mode == 'alpha0' else alpha
        vals = [rgb[i * 3 + 2] | rgb[i * 3 + 1] << 8 | rgb[i * 3] << 16 | stored[i] << 24 for i in range(w * h)]
        xor = pack_words(vals, w, h, 32, False)
        if mode == 'alpha0':
            rgba = rgba_from_rgb(rgb, bytes(0 if m else 255 for m in mask))
        else:
            rgba = rgba_from_rgb(rgb, alpha)
            alpha0 = False
            if mode == 'conflict':
                mask = [rng.below(2) for _ in range(w * h)]
            else:
                mask = [1 if a == 0 else 0 for a in alpha]
    else:
        raise ValueError(bpp)
    andm = pack_indexed([mask[y * w:(y + 1) * w] for y in range(h)], 1, False)
    header = struct.pack('<IiiHHIIiiII', 40, w, 2 * h, 1, bpp, 0, len(xor) + len(andm) if sizeimage else 0, 0, 0, 0, 0)
    return {'w': w, 'h': h, 'bpp': bpp, 'kind': 'dib', 'blob': header + pal + xor + andm, 'rgba': rgba,
            'alpha0': alpha0, 'mode': mode if bpp == 32 else 'and-mask'}


def ico_bytes(entries, typ=1, count=None, overrides=None):
    n = len(entries)
    out = bytearray(struct.pack('<HHH', 0, typ, n if count is None else count))
    off = 6 + 16 * n
    blobs = bytearray()
    for i, e in enumerate(entries):
        o, size = off + len(blobs), len(e['blob'])
        ov = (overrides or {}).get(i, {})
        o, size = ov.get('offset', o), ov.get('size', size)
        cc = (1 << e['bpp']) if e['kind'] == 'dib' and e['bpp'] < 8 else 0
        if typ == 2:
            planes, bitc = e.get('hotspot', (e['w'] // 2, e['h'] // 2))
        elif e.get('dir_zero'):
            planes, bitc = 0, 0
        else:
            planes, bitc = 1, e['bpp']
        out += struct.pack('<BBBBHHII', e['w'] & 0xFF, e['h'] & 0xFF, cc, 0, planes, bitc, size, o)
        blobs += e['blob']
    return bytes(out + blobs)


def ico_pick(entries, skip=()):
    order = sorted((i for i in range(len(entries)) if i not in skip),
                   key=lambda i: (-entries[i]['w'] * entries[i]['h'], -entries[i]['bpp'], i))
    return order[0]


# ------------------------------------------------------------------------------------------------ the suite

class Suite:
    def __init__(self, outdir, log=print):
        self.outdir = outdir
        self.cases = []
        self.names = set()
        self.log = log
        self.seed = 1000

    def next_seed(self):
        self.seed += 17
        return self.seed

    def add(self, name, ext, data, w, h, rgba, features, why, expected='pixels', tolerance=0, colour_space=None,
            alpha0_rgb_any=False, entry=None):
        fn = '%s.%s' % (name, ext)
        if fn in self.names:
            raise ValueError('duplicate ' + fn)
        self.names.add(fn)
        if expected == 'refuse':
            w = h = 0
            rgba = b''
        if len(rgba) != w * h * 4:
            raise ValueError('%s: sidecar is %d bytes for %dx%d' % (fn, len(rgba), w, h))
        with open(os.path.join(self.outdir, fn), 'wb') as f:
            f.write(data)
        with open(os.path.join(self.outdir, name + '.rgba'), 'wb') as f:
            f.write(struct.pack('<II', w, h) + bytes(rgba))
        rec = {'file': fn, 'features': list(features), 'width': w, 'height': h, 'expected': expected, 'why': why,
               'tolerance': tolerance, 'colour_space': colour_space, 'alpha0_rgb_any': bool(alpha0_rgb_any)}
        if entry is not None:
            rec['entry'] = entry
        self.cases.append(rec)


def orient(td):
    return 'top-down' if td else 'bottom-up'


def hname(size):
    return {12: 'core-header', 40: 'info-header', 52: 'v2-header', 56: 'v3-header', 108: 'v4-header',
            124: 'v5-header'}.get(size, 'header-%d' % size)


def palette_file(s, name, bpp, w, h, td=False, n_pal=None, clr_used=None, vmax=None, hsize=40, reserved=None,
                 junk=False, gap=b'', features=(), why='', cs=None, off=None, res=(0, 0), bf_size=None, planes=1,
                 size_image=0, clr_important=0, rows=None, seed=None, usable=None):
    seed = seed or s.next_seed()
    n = 1 << bpp
    n_pal = n if n_pal is None else n_pal
    pal = make_palette(n_pal, seed)
    rows = rows or index_rows(w, h, vmax or n, seed + 1)
    if hsize == 12:
        header = hdr(12, w, h, bpp, planes=planes)
        pre = triple(pal)
    else:
        cu = (0 if n_pal == n else n_pal) if clr_used is None else clr_used
        header = hdr(hsize, w, -h if td else h, bpp, size_image=size_image, clr_used=cu, planes=planes,
                     clr_important=clr_important, cs=cs)
        pre = quad(pal, reserved)
    data = bmp(header, pack_indexed(rows, bpp, td, junk), pre=pre, gap=gap, off=off, res=res, size=bf_size)
    usable = min(n_pal, n) if usable is None else usable
    feats = ['bpp%d' % bpp, 'palette', hname(hsize), orient(td)]
    if (w * bpp) % 32:
        feats.append('row-padding')
    s.add(name, 'bmp', data, w, h, rgba_indexed(rows, pal, usable), feats + list(features), why,
          colour_space=cs_json(cs or {}, hsize))


def g_palette(s):
    widths, heights = (1, 3, 8, 9, 31, 33), (1, 5, 4, 7, 3, 6)
    for bpp in (1, 4, 8):
        for w, h in zip(widths, heights):
            for td in (False, True):
                palette_file(s, 'pal%d_%dx%d_%s' % (bpp, w, h, 'td' if td else 'bu'), bpp, w, h, td,
                             why='%d bpp, full colour table (biClrUsed 0 = 2^%d entries), %s%s.'
                             % (bpp, bpp, orient(td), ', rows padded to 4 bytes' if (w * bpp) % 32 else ''))
    for name, w, h, td, npal in (('pal2_9x5_bu', 9, 5, False, 4), ('pal2_33x6_td', 33, 6, True, 4),
                                 ('pal2_1x1_bu', 1, 1, False, 4), ('pal2_13x4_clr3', 13, 4, False, 3)):
        palette_file(s, name, 2, w, h, td, n_pal=npal, features=['windows-ce'],
                     why='2 bpp (Windows CE: "four possible color values"), four pixels a byte from the most '
                         'significant bits%s.' % ('; biClrUsed 3, so index 3 is opaque black' if npal == 3 else ''))
    for bpp, npal, w, h in ((1, 1, 17, 3), (4, 5, 21, 4), (4, 12, 16, 5), (8, 1, 12, 3), (8, 17, 40, 6),
                            (8, 100, 30, 9), (8, 255, 32, 8)):
        palette_file(s, 'pal%d_clr%d' % (bpp, npal), bpp, w, h, n_pal=npal, features=['short-palette',
                                                                                     'index-past-palette'],
                     why='biClrUsed %d < 2^%d: the colour table has %d entries; indices at or past %d are opaque '
                         'black (ours).' % (npal, bpp, npal, npal))
    palette_file(s, 'pal8_clr256_explicit', 8, 19, 5, clr_used=256, why='biClrUsed 256 written out (same as 0).')
    palette_file(s, 'pal4_clr20', 4, 15, 4, n_pal=20, clr_used=20, features=['long-palette'],
                 why='biClrUsed 20 > 16: 20 entries before the pixels; only the first 16 can be indexed.')
    palette_file(s, 'pal8_clr300', 8, 23, 4, n_pal=300, clr_used=300, features=['long-palette'],
                 why='biClrUsed 300 > 256: 300 entries; bfOffBits after all of them; only 256 can be indexed.')
    palette_file(s, 'pal8_reserved_nonzero', 8, 14, 6, reserved=[(i * 37 + 1) & 255 for i in range(256)],
                 features=['palette-reserved'],
                 why='RGBQUAD rgbReserved not 0 ("must be zero"): ignored, every pixel opaque (ours).')
    palette_file(s, 'pal4_clrimportant', 4, 10, 4, clr_important=3, features=['clr-important'],
                 why='biClrImportant 3: no effect on decoding.')
    palette_file(s, 'pal8_two_entries_all_indices', 8, 64, 4, n_pal=2, vmax=256,
                 features=['short-palette', 'index-past-palette'],
                 why='Two entries, indices 0..255: everything but indices 0 and 1 is opaque black (ours).')
    for bpp, w in ((1, 13), (2, 7), (4, 5), (8, 3)):
        palette_file(s, 'pal%d_junk_padding' % bpp, bpp, w, 5, junk=True, features=['padding-junk'],
                     why='Unused low bits of each row\'s last byte and the row padding are not zero: ignored (ours).')
    palette_file(s, 'pal8_gap_before_bits', 8, 11, 5, gap=b'GAP!' * 13, features=['bfoffbits-gap'],
                 why='52 junk bytes between the colour table and the pixels; bfOffBits points past them.')
    palette_file(s, 'pal4_gap_odd', 4, 9, 3, gap=b'\xEE' * 3, features=['bfoffbits-gap'],
                 why='Pixels at an odd offset (3-byte gap): bfOffBits is the only authority.')
    palette_file(s, 'pal1_bfreserved', 1, 20, 4, res=(0x1234, 0xBEEF), features=['bf-reserved'],
                 why='bfReserved1/2 not zero ("must be zero"): ignored (ours).')
    palette_file(s, 'pal8_bfsize_zero', 8, 9, 4, bf_size=0, features=['bfsize-wrong'],
                 why='bfSize 0: ignored (ours).')
    palette_file(s, 'pal8_bfsize_huge', 8, 9, 4, bf_size=0x7FFFFFF0, features=['bfsize-wrong'],
                 why='bfSize far larger than the file: ignored (ours).')
    palette_file(s, 'pal4_planes0', 4, 12, 3, planes=0, features=['planes-wrong'],
                 why='biPlanes 0 ("must be 1"): ignored by a forgiving decoder (ours).')
    palette_file(s, 'pal8_sizeimage_wrong', 8, 10, 4, size_image=12345, features=['sizeimage-wrong'],
                 why='biSizeImage 12345 for BI_RGB: ignored; the stride and height decide (ours).')
    # core headers
    for bpp, w, h in ((1, 13, 5), (4, 9, 6), (8, 7, 4), (1, 1, 1), (4, 32, 3), (8, 33, 2)):
        palette_file(s, 'core%d_%dx%d' % (bpp, w, h), bpp, w, h, hsize=12,
                     why='BITMAPCOREHEADER (12 bytes), RGBTRIPLE colour table of 2^%d entries, bottom-up.' % bpp)
    palette_file(s, 'core8_short_table', 8, 9, 4, hsize=12, n_pal=20, vmax=20, features=['short-palette'],
                 why='BITMAPCOREHEADER with only 20 RGBTRIPLEs before bfOffBits (BITMAPCOREINFO says "up to" 256): the '
                     'table ends at bfOffBits (ours); indices are all below 20.')


def g_direct(s):
    # 16-bit BI_RGB
    for w, h, td in ((1, 1, False), (2, 3, True), (3, 4, False), (7, 5, True), (32, 4, False), (13, 6, False)):
        seed = s.next_seed()
        masks = (0x7C00, 0x03E0, 0x001F, 0)
        vals = bitfield_values(w, h, 16, masks, seed, junk=(w == 13))
        data = bmp(hdr(40, w, -h if td else h, 16), pack_words(vals, w, h, 16, td))
        s.add('rgb16_%dx%d_%s' % (w, h, 'td' if td else 'bu'), 'bmp', data, w, h, rgba_bitfields(vals, masks, False),
              ['bpp16', 'bi-rgb', 'info-header', orient(td)] + (['unused-bits-set'] if w == 13 else []),
              '16 bpp BI_RGB: 5-5-5, blue in the low bits, %s; 5-bit values scale as round(v*255/31).%s'
              % (orient(td), ' The unused top bit is random: ignored.' if w == 13 else ''))
    seed = s.next_seed()
    masks = (0x7C00, 0x03E0, 0x001F, 0)
    vals = bitfield_values(9, 4, 16, masks, seed)
    data = bmp(hdr(40, 9, 4, 16, clr_used=16), pack_words(vals, 9, 4, 16, False), pre=quad(make_palette(16, seed)))
    s.add('rgb16_with_palette', 'bmp', data, 9, 4, rgba_bitfields(vals, masks, False),
          ['bpp16', 'bi-rgb', 'optimal-palette'], '16 bpp with biClrUsed 16: a 16-entry "optimal palette" sits before '
          'the pixels and is not used for them.')
    # 24-bit
    for w, h, td in ((1, 1, False), (2, 2, True), (3, 5, False), (4, 3, True), (5, 4, False), (31, 7, True),
                     (64, 33, False)):
        rgb = design_rgb(w, h, s.next_seed())
        data = bmp(hdr(40, w, -h if td else h, 24), pack24(rgb, w, h, td))
        s.add('rgb24_%dx%d_%s' % (w, h, 'td' if td else 'bu'), 'bmp', data, w, h, rgba_from_rgb(rgb),
              ['bpp24', 'info-header', orient(td)] + (['row-padding'] if (w * 3) % 4 else []),
              '24 bpp blue-green-red, %s%s.' % (orient(td), ', rows padded' if (w * 3) % 4 else ''))
    rgb = design_rgb(6, 5, s.next_seed())
    data = bmp(hdr(40, 6, 5, 24, clr_used=8), pack24(rgb, 6, 5, False), pre=quad(make_palette(8, 5)))
    s.add('rgb24_with_palette', 'bmp', data, 6, 5, rgba_from_rgb(rgb), ['bpp24', 'optimal-palette'],
          '24 bpp with biClrUsed 8: an 8-entry colour table before the pixels, not used for them.')
    rgb = design_rgb(7, 3, s.next_seed())
    data = bmp(hdr(40, 7, 3, 24), pack24(rgb, 7, 3, False, junk=True))
    s.add('rgb24_junk_padding', 'bmp', data, 7, 3, rgba_from_rgb(rgb), ['bpp24', 'padding-junk'],
          'Row padding bytes 0x5A instead of 0: ignored (ours).')
    rgb = design_rgb(10, 6, s.next_seed())
    data = bmp(hdr(40, 10, -6, 24), pack24(rgb, 10, 6, True), gap=bytes(range(200)))
    s.add('rgb24_gap', 'bmp', data, 10, 6, rgba_from_rgb(rgb), ['bpp24', 'bfoffbits-gap', 'top-down'],
          '200 bytes between the header and the pixels; bfOffBits points past them.')
    rgb = design_rgb(12, 4, s.next_seed())
    data = bmp(hdr(40, 12, 4, 24, xppm=-5, yppm=0x7FFFFFFF), pack24(rgb, 12, 4, False))
    s.add('rgb24_resolution_odd', 'bmp', data, 12, 4, rgba_from_rgb(rgb), ['bpp24', 'resolution'],
          'biXPelsPerMeter -5, biYPelsPerMeter 2^31-1: no effect on decoding.')
    w, h = 2000, 1500
    s.log('  large 2000x1500 picture ...')
    rgb = design_rgb(w, h, s.next_seed())
    data = bmp(hdr(40, w, h, 24, size_image=row_stride(w, 24) * h), pack24(rgb, w, h, False))
    s.add('rgb24_large_2000x1500', 'bmp', data, w, h, rgba_from_rgb(rgb), ['bpp24', 'large', 'bottom-up'],
          'A large picture (2000x1500, 9 MB of pixels).')
    # 32-bit BI_RGB
    for name, w, h, td, amode in (('rgb32_noalpha_bu', 11, 5, False, 'zero'), ('rgb32_noalpha_td', 6, 7, True, 'zero'),
                                  ('rgb32_alpha_bu', 12, 9, False, 'varied'), ('rgb32_alpha_td', 9, 6, True, 'varied'),
                                  ('rgb32_alpha_one_pixel', 8, 4, False, 'one'),
                                  ('rgb32_alpha_all255', 5, 5, False, 'full'), ('rgb32_1x1_alpha0', 1, 1, False, 'zero')):
        seed = s.next_seed()
        rgb = design_rgb(w, h, seed)
        a = {'zero': bytearray(w * h), 'varied': design_alpha(w, h, seed), 'full': bytearray(b'\xff' * (w * h))}.get(
            amode)
        if amode == 'one':
            a = bytearray(w * h)
            a[w * h // 2 + 1] = 1
        vals = [rgb[i * 3 + 2] | rgb[i * 3 + 1] << 8 | rgb[i * 3] << 16 | a[i] << 24 for i in range(w * h)]
        data = bmp(hdr(40, w, -h if td else h, 32), pack_words(vals, w, h, 32, td))
        exp_a = a if any(a) else None
        why = {'zero': 'The fourth bytes are all 0: every pixel opaque (ours, as browsers).',
               'varied': 'The fourth bytes vary: they are alpha, straight (ours, as browsers; the documentation calls '
                         'the byte unused).',
               'one': 'Only one pixel\'s fourth byte is not 0 (it is 1): so they are alpha, and every other pixel is '
                      'fully transparent (ours).',
               'full': 'Every fourth byte 255: alpha, all opaque.'}[amode]
        s.add(name, 'bmp', data, w, h, rgba_from_rgb(rgb, exp_a), ['bpp32', 'bi-rgb', orient(td)] +
              (['alpha'] if exp_a else []), '32 bpp BI_RGB. ' + why)


def bitfield_file(s, name, bpp, masks, hsize=40, comp=BI_BITFIELDS, w=13, h=7, td=False, junk=True, features=(),
                  why='', gap=b'', clr_used=0, cs=None, after_masks=b''):
    seed = s.next_seed()
    vals = bitfield_values(w, h, bpp, masks, seed, junk)
    if hsize == 40:
        pre = struct.pack('<IIII' if comp == BI_ALPHABITFIELDS else '<III', *masks[:4 if comp == BI_ALPHABITFIELDS
                                                                                  else 3])
        hm = (0, 0, 0, 0)
    else:
        pre, hm = b'', masks
    pre += after_masks
    if clr_used:
        pre += quad(make_palette(clr_used, seed))
    alpha_used = masks[3] != 0 and (comp == BI_ALPHABITFIELDS or hsize >= 56)
    header = hdr(hsize, w, -h if td else h, bpp, comp, size_image=row_stride(w, bpp) * h, clr_used=clr_used,
                 masks=hm, cs=cs)
    data = bmp(header, pack_words(vals, w, h, bpp, td), pre=pre, gap=gap)
    feats = ['bpp%d' % bpp, 'alphabitfields' if comp == BI_ALPHABITFIELDS else 'bitfields', hname(hsize), orient(td)]
    if alpha_used:
        feats.append('alpha')
    if junk and ((1 << bpp) - 1) & ~(masks[0] | masks[1] | masks[2] | masks[3]):
        feats.append('unused-bits-set')
    ms = ', '.join('%s %08X' % (c, m) for c, m in zip('RGBA', masks) if m)
    s.add(name, 'bmp', data, w, h, rgba_bitfields(vals, masks, alpha_used), feats + list(features),
          '%s %d bpp, masks %s%s. %s' % ('BI_ALPHABITFIELDS' if comp == BI_ALPHABITFIELDS else 'BI_BITFIELDS', bpp, ms,
                                         ' in the header' if hsize > 40 else ' after the 40-byte header', why),
          colour_space=cs_json(cs or {}, hsize))


def g_bitfields(s):
    B = bitfield_file
    B(s, 'bf16_565', 16, (0xF800, 0x07E0, 0x001F, 0), junk=False, why='5-6-5.')
    B(s, 'bf16_565_td', 16, (0xF800, 0x07E0, 0x001F, 0), td=True, w=6, h=5, why='5-6-5 top-down.')
    B(s, 'bf16_555', 16, (0x7C00, 0x03E0, 0x001F, 0), why='5-5-5 through masks; the top bit is random and ignored.')
    B(s, 'bf16_444', 16, (0x0F00, 0x00F0, 0x000F, 0), why='4-4-4, top nibble random: 4-bit channels scale by 17.')
    B(s, 'bf16_1bit', 16, (0x8000, 0x4000, 0x2000, 0), why='One-bit masks: 0 or 255; the low 13 bits are random.')
    B(s, 'bf16_bgr565', 16, (0x001F, 0x07E0, 0xF800, 0), why='Red in the low bits, blue in the high bits.')
    B(s, 'bf16_shifted', 16, (0x3E00, 0x01F0, 0x000E, 0), why='Masks not starting at bit 0 (3-bit blue at bits 1-3).')
    B(s, 'bf16_664', 16, (0xFC00, 0x03F0, 0x000F, 0), w=5, h=3, why='6-6-4, odd width (row padding).')
    B(s, 'bf16_1x1', 16, (0xF800, 0x07E0, 0x001F, 0), w=1, h=1, why='One pixel, padded row.')
    B(s, 'bf32_888', 32, (0xFF0000, 0xFF00, 0xFF, 0), why='8-8-8 like BI_RGB; the top byte is random and is not '
                                                          'alpha (no alpha mask).')
    B(s, 'bf32_888_td', 32, (0xFF0000, 0xFF00, 0xFF, 0), td=True, w=7, h=4, why='8-8-8 top-down.')
    B(s, 'bf32_bgr888', 32, (0x0000FF, 0x00FF00, 0xFF0000, 0), why='Red in the low byte.')
    B(s, 'bf32_101010', 32, (0x3FF00000, 0x000FFC00, 0x000003FF, 0), why='10-10-10: 10-bit channels scale down '
                                                                       'as round(v*255/1023); top 2 bits random.')
    B(s, 'bf32_101010_shift1', 32, (0x7FE00000, 0x001FF800, 0x000007FE, 0), why='10-10-10 starting at bit 1.')
    B(s, 'bf32_11_11_10', 32, (0xFFE00000, 0x001FFC00, 0x000003FF, 0), why='11-11-10 using all 32 bits.')
    B(s, 'bf32_1bit', 32, (0x80000000, 0x00010000, 0x00000001, 0), why='One-bit masks far apart.')
    B(s, 'bf32_16bit_red', 32, (0xFFFF0000, 0x0000FF00, 0x000000FF, 0), why='A 16-bit red channel.')
    B(s, 'bf32_565_low', 32, (0xF800, 0x07E0, 0x001F, 0), why='5-6-5 in the low 16 bits of a DWORD; high bits random.')
    B(s, 'bf32_overlap', 32, (0x00FF0000, 0x00FFFF00, 0x000000FF, 0),
      why='Green\'s 16-bit mask overlaps red\'s ("should not overlap"): each is read on its own (ours).')
    B(s, 'bf32_info_gap_looks_like_alpha', 32, (0xFF0000, 0xFF00, 0xFF, 0), after_masks=struct.pack('<I', 0xFF000000),
      features=['bfoffbits-gap'], why='The 4 bytes after the three masks (before bfOffBits) hold FF000000, like an '
                                      'alpha mask, and the pixels\' top bytes vary: a 40-byte BI_BITFIELDS header has '
                                      'no alpha mask, so opaque (ours).')
    B(s, 'bf32_with_palette', 32, (0xFF0000, 0xFF00, 0xFF, 0), clr_used=6, features=['optimal-palette'],
      why='biClrUsed 6: the optimal palette follows the masks and is not used.')
    A = BI_ALPHABITFIELDS
    B(s, 'abf16_4444', 16, (0x0F00, 0x00F0, 0x000F, 0xF000), comp=A, why='4-4-4-4 with alpha.')
    B(s, 'abf16_1555', 16, (0x7C00, 0x03E0, 0x001F, 0x8000), comp=A, why='1-bit alpha.')
    B(s, 'abf32_8888', 32, (0xFF0000, 0xFF00, 0xFF, 0xFF000000), comp=A, why='8-8-8-8.')
    B(s, 'abf32_2_10_10_10', 32, (0x3FF00000, 0x000FFC00, 0x000003FF, 0xC0000000), comp=A, why='2-bit alpha.')
    B(s, 'abf32_alpha_mask0', 32, (0xFF0000, 0xFF00, 0xFF, 0), comp=A, why='Alpha mask 0: opaque; top byte random.')
    B(s, 'abf32_td_palette', 32, (0x0000FF, 0x00FF00, 0xFF0000, 0xFF000000), comp=A, td=True, clr_used=4,
      features=['optimal-palette'], why='Top-down, an unused 4-entry palette after the four masks.')
    # V2 / V3
    B(s, 'v2_bf16_565', 16, (0xF800, 0x07E0, 0x001F, 0), hsize=52, why='52-byte header: RGB masks are its fields.')
    B(s, 'v2_bf32_888', 32, (0xFF0000, 0xFF00, 0xFF, 0), hsize=52, why='52-byte header has no alpha mask: opaque.')
    B(s, 'v3_bf32_8888', 32, (0xFF0000, 0xFF00, 0xFF, 0xFF000000), hsize=56, why='56-byte header with alpha mask.')
    B(s, 'v3_bf16_4444', 16, (0x0F00, 0x00F0, 0x000F, 0xF000), hsize=56, why='56-byte header, 4-4-4-4.')
    # V4 / V5
    B(s, 'v4_bf32_8888', 32, (0xFF0000, 0xFF00, 0xFF, 0xFF000000), hsize=108, cs={'cstype': LCS_sRGB},
      why='BITMAPV4HEADER with alpha mask.')
    B(s, 'v4_bf16_1555', 16, (0x7C00, 0x03E0, 0x001F, 0x8000), hsize=108, cs={'cstype': LCS_sRGB}, why='1-bit alpha.')
    B(s, 'v4_alpha_mask0', 32, (0xFF0000, 0xFF00, 0xFF, 0), hsize=108, cs={'cstype': LCS_sRGB},
      why='V4, alpha mask 0: opaque although the top bytes vary.')
    B(s, 'v4_bf32_td', 32, (0xFF, 0xFF00, 0xFF0000, 0xFF000000), hsize=108, td=True, cs={'cstype': LCS_sRGB},
      why='V4 top-down, R in the low byte.')
    B(s, 'v5_bf32_8888', 32, (0xFF0000, 0xFF00, 0xFF, 0xFF000000), hsize=124, cs={'cstype': LCS_sRGB},
      why='BITMAPV5HEADER with alpha mask.')
    B(s, 'v5_bf16_4444', 16, (0x0F00, 0x00F0, 0x000F, 0xF000), hsize=124, cs={'cstype': LCS_sRGB}, why='4-4-4-4.')
    B(s, 'v5_bf32_101010_a2', 32, (0x3FF00000, 0x000FFC00, 0x000003FF, 0xC0000000), hsize=124,
      cs={'cstype': LCS_sRGB}, why='10-10-10 with 2-bit alpha.')
    # alpha all zero under an alpha mask: transparent, colours as stored
    seed = s.next_seed()
    w, h = 8, 6
    rgb = design_rgb(w, h, seed)
    vals = [rgb[i * 3 + 2] | rgb[i * 3 + 1] << 8 | rgb[i * 3] << 16 for i in range(w * h)]
    data = bmp(hdr(124, w, h, 32, BI_BITFIELDS, masks=(0xFF0000, 0xFF00, 0xFF, 0xFF000000), cs={'cstype': LCS_sRGB}),
               pack_words(vals, w, h, 32, False))
    s.add('v5_bf32_alpha_all_zero', 'bmp', data, w, h, rgba_from_rgb(rgb, bytearray(w * h)),
          ['bpp32', 'bitfields', 'v5-header', 'alpha'],
          'V5 BI_BITFIELDS with alpha mask FF000000 and every alpha 0: an alpha mask always gives alpha, so the whole '
          'picture is transparent; colours as stored (ours).', colour_space=cs_json({'cstype': LCS_sRGB}, 124))
    for name, hsize, amode, why in (
            ('v5_rgb32_alphamask_all_zero', 124, 'zero', 'V5 BI_RGB 32 bpp, bV5AlphaMask FF000000 (the page does not '
             'say it needs BI_BITFIELDS) and every fourth byte 0: BI_RGB\'s rule applies, so opaque (ours).'),
            ('v5_rgb32_alpha', 124, 'varied', 'V5 BI_RGB 32 bpp with varied fourth bytes: alpha.'),
            ('v3_rgb32_alpha', 56, 'varied', '56-byte header, BI_RGB 32 bpp, varied fourth bytes: alpha.')):
        seed = s.next_seed()
        rgb = design_rgb(9, 5, seed)
        a = design_alpha(9, 5, seed) if amode == 'varied' else bytearray(45)
        vals = [rgb[i * 3 + 2] | rgb[i * 3 + 1] << 8 | rgb[i * 3] << 16 | a[i] << 24 for i in range(45)]
        cs = {'cstype': LCS_sRGB}
        data = bmp(hdr(hsize, 9, 5, 32, BI_RGB, masks=(0xFF0000, 0xFF00, 0xFF, 0xFF000000), cs=cs),
                   pack_words(vals, 9, 5, 32, False))
        s.add(name, 'bmp', data, 9, 5, rgba_from_rgb(rgb, a if any(a) else None),
              ['bpp32', 'bi-rgb', hname(hsize)] + (['alpha'] if any(a) else []), why,
              colour_space=cs_json(cs, hsize))


def g_headers(s):
    cs = {'cstype': LCS_sRGB}
    for hsize, bpp, w, h, td in ((52, 24, 7, 4, False), (108, 24, 6, 5, False), (124, 24, 9, 3, True),
                                 (140, 24, 5, 5, False), (56, 8, 10, 4, False), (108, 8, 12, 3, False),
                                 (124, 4, 11, 6, False), (124, 1, 21, 4, True), (140, 8, 6, 3, False)):
        name = '%s_%s%d' % ({52: 'v2', 56: 'v3', 108: 'v4', 124: 'v5', 140: 'hdr140'}[hsize],
                            'rgb' if bpp == 24 else 'pal', bpp)
        why = {52: '52-byte header', 56: '56-byte header', 108: 'BITMAPV4HEADER', 124: 'BITMAPV5HEADER',
               140: 'A 140-byte header: V5 plus 16 unknown bytes, skipped (ours)'}[hsize]
        if bpp == 24:
            rgb = design_rgb(w, h, s.next_seed())
            data = bmp(hdr(hsize, w, -h if td else h, 24, cs=cs), pack24(rgb, w, h, td))
            s.add(name, 'bmp', data, w, h, rgba_from_rgb(rgb), ['bpp24', hname(hsize), orient(td)],
                  why + ', 24 bpp BI_RGB, %s.' % orient(td), colour_space=cs_json(cs, hsize))
        else:
            palette_file(s, name, bpp, w, h, td, hsize=hsize, cs=cs,
                         why=why + ', %d bpp with its colour table after the header, %s.' % (bpp, orient(td)))


def g_colour_space(s):
    def one(name, hsize, cs, why, profile=None, where='after', pal=False, valid=True):
        seed = s.next_seed()
        w, h = 10, 6
        cs = dict(cs)
        if pal:
            p = make_palette(16, seed)
            rows = index_rows(w, h, 16, seed)
            bits, pre, bpp = pack_indexed(rows, 4, False), quad(p), 4
            rgba = rgba_indexed(rows, p)
        else:
            rgb = design_rgb(w, h, seed)
            bits, pre, bpp = pack24(rgb, w, h, False), b'', 24
            rgba = rgba_from_rgb(rgb)
        gap = b''
        tail = b''
        if profile is not None:
            if where == 'after':
                cs['pdata'] = hsize + len(pre) + len(bits)
                tail = profile
            else:
                cs['pdata'] = hsize + len(pre)
                gap = profile
            cs.setdefault('psize', len(profile))
        cs['valid'] = valid
        if where == 'bad':
            cs['pdata'] = 0x10000000
        data = bmp(hdr(hsize, w, h, bpp, cs=cs), bits, pre=pre, gap=gap, tail=tail)
        s.add(name, 'bmp', data, w, h, rgba, ['bpp%d' % bpp, hname(hsize), 'colour-space'] +
              ([] if profile is None and cs['cstype'] != PROFILE_LINKED else ['profile']), why,
              colour_space=cs_json(cs, hsize))

    srgb_xyz = [0.4124, 0.2126, 0.0193, 0.3576, 0.7152, 0.1192, 0.1805, 0.0722, 0.9505]
    srgb_xy = [0.64, 0.33, 0.03, 0.30, 0.60, 0.10, 0.15, 0.06, 0.79]
    g22 = (0x00023300,) * 3          # 2.19921875: valid as 16.16 and as MS-WMF's "8.8 shifted left 8"
    one('v4_cs_calibrated_xy', 108, {'cstype': LCS_CALIBRATED_RGB, 'endpoints_raw': [fx30(v) for v in srgb_xy],
                                     'gamma_raw': g22, 'note': 'endpoints as chromaticities x, y, z (sum 1)'},
        'V4 LCS_CALIBRATED_RGB, endpoints as CIE chromaticities (MS-WMF says "chromaticity x, y, and z"), gamma 2.2 '
        '(0x00023300, the same in 16.16 and in MS-WMF\'s 8.8<<8). Pixels as stored.')
    one('v5_cs_calibrated_xyz', 124, {'cstype': LCS_CALIBRATED_RGB, 'endpoints_raw': [fx30(v) for v in srgb_xyz],
                                      'gamma_raw': (0x00018000, 0x00020000, 0x00028000),
                                      'note': 'endpoints as XYZ of the sRGB primaries'},
        'V5 LCS_CALIBRATED_RGB, endpoints as XYZ (the GDI page says "x, y, and z coordinates"), gammas 1.5, 2, 2.5.')
    one('v5_cs_calibrated_zero', 124, {'cstype': LCS_CALIBRATED_RGB},
        'V5 LCS_CALIBRATED_RGB (0) with every endpoint and gamma 0, as many writers leave it: nothing usable.')
    one('v4_cs_srgb', 108, {'cstype': LCS_sRGB}, 'V4 LCS_sRGB.')
    one('v4_cs_windows', 108, {'cstype': LCS_WINDOWS_COLOR_SPACE}, 'V4 LCS_WINDOWS_COLOR_SPACE ("Win ", sRGB).')
    one('v5_cs_srgb', 124, {'cstype': LCS_sRGB, 'intent': LCS_GM_GRAPHICS}, 'V5 LCS_sRGB, intent LCS_GM_GRAPHICS.')
    one('v5_cs_windows', 124, {'cstype': LCS_WINDOWS_COLOR_SPACE, 'intent': LCS_GM_BUSINESS}, 'V5 "Win ".')
    one('v5_cs_unknown', 124, {'cstype': 0x12345678}, 'V5 with an undefined bV5CSType: decode the pixels anyway.')
    prof = icc_profile()
    one('v5_cs_embedded_after', 124, {'cstype': PROFILE_EMBEDDED}, 'PROFILE_EMBEDDED: a %d-byte ICC matrix/TRC '
        'profile after the pixels (as the V5 page says for files); bV5ProfileData counts from the V5 header.'
        % len(prof), profile=prof)
    one('v5_cs_embedded_before', 124, {'cstype': PROFILE_EMBEDDED}, 'PROFILE_EMBEDDED with the profile between the '
        'header and the pixels (the in-memory layout); bfOffBits after it.', profile=prof, where='before')
    one('v5_cs_embedded_pal4', 124, {'cstype': PROFILE_EMBEDDED, 'intent': LCS_GM_ABS_COLORIMETRIC},
        'PROFILE_EMBEDDED in a 4-bit file: colour table, pixels, then the profile.', profile=prof, pal=True)
    one('v5_cs_embedded_bad_offset', 124, {'cstype': PROFILE_EMBEDDED, 'psize': 3000}, 'PROFILE_EMBEDDED whose offset points far '
        'past the end of the file: ignore the profile, decode the pixels.', profile=b'', where='bad', valid=False)
    path = 'C:\\GVG test files\\do not open\\profil-li\u00e9.icc'
    pb = path.encode('cp1252') + b'\0'
    one('v5_cs_linked', 124, {'cstype': PROFILE_LINKED, 'path': path}, 'PROFILE_LINKED: a code page 1252 file name '
        '(with an e-acute) after the pixels. The decoder must NOT open it.', profile=pb)


def rle_file(s, name, bpp, w, h, ops, pal=None, hsize=40, td=False, size_image=None, features=(), why='',
             check_rows=None, cs=None):
    pal = pal or make_palette(1 << bpp, s.next_seed())
    stream = rle_bytes(ops, bpp)
    canvas = rle_model(ops, w, h, bpp)
    rgba = bytearray()
    unset = False
    for r in range(h):
        d = r if td else h - 1 - r
        for x in range(w):
            v = canvas[d * w + x]
            if v is None:
                rgba += b'\x00\x00\x00\x00'
                unset = True
            elif v < len(pal):
                rgba += bytes(pal[v]) + b'\xff'
            else:
                rgba += b'\x00\x00\x00\xff'
    if check_rows is not None:
        assert canvas == [v for row in check_rows for v in row], name
    comp = BI_RLE8 if bpp == 8 else BI_RLE4
    cu = 0 if len(pal) == 1 << bpp else len(pal)
    header = hdr(hsize, w, -h if td else h, bpp, comp, size_image=len(stream) if size_image is None else size_image,
                 clr_used=cu, cs=cs)
    data = bmp(header, stream, pre=quad(pal))
    feats = ['rle%d' % bpp, hname(hsize), orient(td)]
    kinds = {op[0] for op in ops}
    for k, f in (('abs', 'rle-absolute'), ('delta', 'rle-delta')):
        if k in kinds:
            feats.append(f)
    if unset:
        feats.append('rle-unset-pixels')
    s.add(name, 'bmp', data, w, h, rgba, feats + list(features), why, alpha0_rgb_any=unset,
          colour_space=cs_json(cs or {}, hsize))


def g_rle(s):
    pal256 = make_palette(256, 77)
    pal16 = make_palette(16, 78)
    doc8 = [('run', 3, 0x04), ('run', 5, 0x06), ('abs', [0x45, 0x56, 0x67]), ('run', 2, 0x78), ('delta', 5, 1),
            ('run', 2, 0x78), ('eol',), ('run', 9, 0x1E), ('eob',)]
    assert rle_bytes(doc8, 8) == bytes.fromhex('0304 0506 0003455667 00 0278 00020501 0278 0000 091E 0001'.replace(' ', ''))
    rle_file(s, 'rle8_doc_example', 8, 32, 4, doc8, pal256, features=['doc-example'],
             why='The example of "Bitmap Compression" byte for byte, 32x4: what it does not set is transparent.')
    doc4 = [('run', 3, (0, 4)), ('run', 5, (0, 6)), ('abs', [4, 5, 5, 6, 6, 7]), ('run', 4, (7, 8)), ('delta', 5, 1),
            ('run', 4, (7, 8)), ('eol',), ('run', 9, (1, 0xE)), ('eob',)]
    assert rle_bytes(doc4, 4) == bytes.fromhex('030405060006455667000478000205010478000009 1E0001'.replace(' ', ''))
    rle_file(s, 'rle4_doc_example', 4, 32, 4, doc4, pal16, features=['doc-example'],
             why='The RLE4 example of "Bitmap Compression" and MS-WMF 3.1.6.2, 32x4 as MS-WMF expands it (whose unset '
                 'pixels are index 0 there, transparent here).')
    for bpp in (8, 4):
        n = 1 << bpp
        for w, h, td_last in ((1, 1, False), (7, 5, True), (33, 17, False), (64, 40, True), (300, 12, False)):
            seed = s.next_seed()
            rows = run_rows(w, h, n, seed, maxrun=300 if w == 300 else None)
            data_rows = rows[::-1]
            ops = rle_compress(data_rows, bpp, eol_last=td_last)
            rle_file(s, 'rle%d_%dx%d' % (bpp, w, h), bpp, w, h, ops, pal256 if bpp == 8 else pal16,
                     check_rows=data_rows,
                     why='Encoded and absolute runs%s, every row ended by end of line%s, then end of bitmap.'
                         % (' (runs over 255 split)' if w == 300 else '', ' (the last one too)' if td_last else ''))
        seed = s.next_seed()
        rows = run_rows(20, 6, n, seed)
        rle_file(s, 'rle%d_runs_only' % bpp, bpp, 20, 6, rle_compress(rows[::-1], bpp, use_abs=False),
                 check_rows=rows[::-1], why='Encoded runs only (single pixels as runs of 1).')
    P = rle_file
    # RLE8 specifics
    P(s, 'rle8_abs_min3', 8, 9, 2, [('abs', [1, 2, 3]), ('abs', [4, 5, 6]), ('run', 3, 7), ('eol',),
                                    ('abs', [8, 9, 10, 11]), ('run', 5, 12), ('eob',)], pal256,
      why='Absolute runs of 3 (odd, padded) and 4 (even, no padding).')
    P(s, 'rle8_abs_255', 8, 260, 2, [('abs', [(i * 7) % 256 for i in range(255)]), ('run', 5, 9), ('eol',),
                                     ('abs', [(i * 3) % 256 for i in range(254)]), ('run', 6, 1), ('eob',)], pal256,
      why='Absolute runs of 255 (padded) and 254 indices.')
    P(s, 'rle8_abs_pad_nonzero', 8, 8, 2, [('abs', [5, 6, 7], {'pad': 0xFF}), ('abs', [1, 2, 3, 4, 5], {'pad': 0x01}),
                                           ('eol',), ('run', 8, 3), ('eob',)], pal256,
      why='Absolute-run padding bytes FF and 01 instead of 0 ("zero-padded"): skipped (ours).')
    P(s, 'rle8_delta', 8, 16, 8, [('run', 4, 1), ('delta', 3, 0), ('run', 2, 2), ('delta', 0, 2), ('run', 3, 3),
                                  ('eol',), ('delta', 6, 1), ('abs', [4, 5, 6, 7]), ('delta', 2, 3), ('run', 1, 8),
                                  ('eob',)], pal256,
      why='Deltas right only, up only and both: skipped pixels are transparent; rows after a delta keep the column.')
    P(s, 'rle8_delta_past_right', 8, 10, 3, [('run', 3, 1), ('delta', 20, 0), ('run', 4, 2), ('eol',), ('run', 10, 3),
                                             ('eob',)], pal256,
      why='A delta past the right edge: the run after it is clipped away; the end of line returns to column 0.')
    P(s, 'rle8_delta_past_top', 8, 6, 4, [('run', 6, 1), ('eol',), ('run', 2, 2), ('delta', 1, 9), ('run', 5, 3),
                                          ('eob',)], pal256,
      why='A delta that leaves the bitmap at the top: what follows is ignored.')
    P(s, 'rle8_early_eol', 8, 12, 4, [('run', 5, 1), ('eol',), ('eol',), ('abs', [2, 3, 4]), ('eol',), ('run', 12, 5),
                                      ('eob',)], pal256,
      why='Rows ended early and an empty row (two ends of line): the rest of those rows is transparent.')
    P(s, 'rle8_early_eob', 8, 10, 5, [('run', 10, 1), ('eol',), ('run', 4, 2), ('eob',), ('run', 10, 3)], pal256,
      why='End of bitmap in the second row; the run after it is never read.')
    P(s, 'rle8_eob_at_start', 8, 5, 3, [('eob',)], pal256, why='Nothing but end of bitmap: all transparent.')
    P(s, 'rle8_run_overflow', 8, 13, 3, [('run', 5, 1), ('run', 20, 2), ('run', 3, 3), ('eol',), ('run', 13, 4),
                                         ('eol',), ('run', 255, 5), ('eob',)], pal256,
      why='Runs past the right edge are clipped; the run after one does not wrap to the next row (ours).')
    P(s, 'rle8_abs_overflow', 8, 6, 2, [('run', 3, 1), ('abs', [2, 3, 4, 5, 6]), ('eol',), ('abs', [7, 8, 9, 10, 11,
                                                                                                    12, 13]), ('eob',)],
      pal256, why='Absolute runs past the right edge: clipped, and their padding still skipped.')
    P(s, 'rle8_index_past_palette', 8, 12, 3, [('run', 4, 3), ('run', 4, 40), ('abs', [1, 200, 2, 255]), ('eol',),
                                               ('run', 12, 9), ('eob',)], make_palette(10, 99),
      features=['index-past-palette'], why='A 10-entry table: indices 40, 200 and 255 are opaque black.')
    seed = s.next_seed()
    rows = run_rows(25, 7, 256, seed)
    P(s, 'rle8_sizeimage_zero', 8, 25, 7, rle_compress(rows[::-1], 8), pal256, size_image=0, check_rows=rows[::-1],
      features=['sizeimage-wrong'], why='biSizeImage 0 for RLE: the data runs to the end of the file (ours).')
    seed = s.next_seed()
    rows = run_rows(25, 7, 256, seed)
    ops = rle_compress(rows[::-1], 8)
    P(s, 'rle8_sizeimage_small', 8, 25, 7, ops, pal256, size_image=len(rle_bytes(ops, 8)) // 3, check_rows=rows[::-1],
      features=['sizeimage-wrong'], why='biSizeImage a third of the RLE data: not trusted, decode to end of bitmap.')
    seed = s.next_seed()
    rows = run_rows(14, 9, 256, seed)
    P(s, 'rle8_topdown', 8, 14, 9, rle_compress(rows, 8), pal256, td=True, check_rows=rows,
      features=['compressed-top-down'],
      why='Negative height with BI_RLE8 ("Top-down DIBs cannot be compressed"): decoded top-down, first data row at '
          'the top (ours, forgiving).')
    P(s, 'rle8_v5', 8, 9, 4, rle_compress(run_rows(9, 4, 256, 5)[::-1], 8), pal256, hsize=124, cs={'cstype': LCS_sRGB},
      check_rows=run_rows(9, 4, 256, 5)[::-1], why='BI_RLE8 with a BITMAPV5HEADER.')
    # RLE4 specifics
    P(s, 'rle4_alternating_runs', 4, 16, 3, [('run', 7, (1, 2)), ('run', 9, (3, 4)), ('eol',), ('run', 16, (5, 5)),
                                             ('eol',), ('run', 1, (6, 7)), ('run', 2, (8, 9)), ('run', 13, (10, 11)),
                                             ('eob',)], pal16,
      why='Encoded runs alternating the high and low nibble, odd counts restarting at the high nibble.')
    P(s, 'rle4_abs_odd', 4, 12, 3, [('abs', [1, 2, 3]), ('abs', [4, 5, 6, 7, 8]), ('eol',), ('abs', [9, 10, 11, 12]),
                                    ('abs', [13, 14, 15, 0, 1, 2, 3]), ('eol',),
                                    ('abs', [5] * 5, {'nibble': 0xF}), ('run', 7, (2, 3)), ('eob',)], pal16,
      why='Absolute runs of 3, 4, 5 and 7 nibbles: whole bytes, padded to 16 bits; one odd run\'s unused low nibble '
          'is F (never drawn).')
    P(s, 'rle4_delta', 4, 14, 6, [('run', 3, (1, 2)), ('delta', 4, 1), ('abs', [3, 4, 5]), ('delta', 0, 2),
                                  ('run', 2, (6, 6)), ('eol',), ('delta', 13, 0), ('run', 1, (7, 7)), ('eob',)], pal16,
      why='RLE4 deltas; skipped pixels transparent.')
    P(s, 'rle4_run_overflow', 4, 9, 2, [('run', 30, (1, 2)), ('run', 3, (3, 3)), ('eol',),
                                        ('abs', [4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14]), ('eob',)], pal16,
      why='RLE4 encoded and absolute runs past the right edge: clipped, no wrap.')
    P(s, 'rle4_early_eob', 4, 8, 4, [('run', 8, (1, 1)), ('eol',), ('run', 3, (2, 3)), ('eob',)], pal16,
      why='RLE4 end of bitmap in the second row.')
    P(s, 'rle4_index_past_palette', 4, 10, 2, [('run', 10, (2, 12)), ('eol',), ('abs', [1, 11, 15, 3]),
                                               ('run', 6, (14, 0)), ('eob',)], make_palette(10, 98),
      features=['index-past-palette'], why='10-entry table: indices 11, 12, 14, 15 are opaque black.')


def g_jpeg_png(s):
    w, h = 40, 30
    seed = s.next_seed()
    rgba = rgba_from_rgb(design_rgb(w, h, seed), design_alpha(w, h, seed))
    png = png_bytes(w, h, rgba, True)
    s.add('bipng_rgba', 'bmp', bmp(hdr(40, w, h, 0, BI_PNG, size_image=len(png)), png), w, h, rgba,
          ['bi-png', 'info-header', 'alpha'], 'BI_PNG: an 8-bit RGBA PNG (every row filter) as the bits; biBitCount 0, '
          'biSizeImage its size.')
    w, h = 23, 17
    rgba = rgba_from_rgb(design_rgb(w, h, s.next_seed()))
    png = png_bytes(w, h, rgba, False)
    cs = {'cstype': LCS_sRGB}
    s.add('bipng_rgb_v5', 'bmp', bmp(hdr(124, w, h, 0, BI_PNG, size_image=len(png), cs=cs), png), w, h, rgba,
          ['bi-png', 'v5-header'], 'BI_PNG with a V5 header: an RGB PNG.', colour_space=cs_json(cs, 124))
    s.add('bipng_bitcount32', 'bmp', bmp(hdr(40, w, h, 32, BI_PNG, size_image=len(png)), png), w, h, rgba,
          ['bi-png'], 'BI_PNG with biBitCount 32 instead of 0: the PNG decides (ours).')
    bad = bytearray(png)
    bad[40:60] = b'\xAA' * 20
    s.add('bipng_corrupt', 'bmp', bmp(hdr(40, w, h, 0, BI_PNG, size_image=len(bad)), bytes(bad)), w, h, b'',
          ['bi-png', 'broken'], 'BI_PNG whose PNG data is damaged (CRC and zlib stream): refuse.', expected='refuse')
    for name, w, h, hsize in (('bijpeg_info', 64, 48, 40), ('bijpeg_v5_odd', 37, 29, 124)):
        s.log('  JPEG %dx%d ...' % (w, h))
        jpg, rgba = jpeg_payload(w, h, s.next_seed())
        cs = {'cstype': LCS_sRGB}
        s.add(name, 'bmp', bmp(hdr(hsize, w, h, 0, BI_JPEG, size_image=len(jpg), cs=cs), jpg), w, h, rgba,
              ['bi-jpeg', hname(hsize)], 'BI_JPEG: a baseline 4:4:4 JFIF from tests\\jpeg_enc.py (quality 90) as the '
              'bits; the inverse DCT and colour conversion leave rounding open (tolerance 3).', tolerance=3,
              colour_space=cs_json(cs, hsize))


def g_icons(s):
    def ent(w, h, bpp, mode='mask', kind='dib', sizeimage=True, **kw):
        e = icon_entry(w, h, bpp, s.next_seed(), mode, sizeimage, kind)
        e.update(kw)
        return e

    def add(name, entries, why, typ=1, features=(), expected_index=None, overrides=None, count=None):
        ext = 'cur' if typ == 2 else 'ico'
        data = ico_bytes(entries, typ, count, overrides)
        i = ico_pick(entries) if expected_index is None else expected_index
        e = entries[i]
        info = {'index': i, 'of': len(entries), 'width': e['w'], 'height': e['h'], 'bpp': e['bpp'], 'kind': e['kind'],
                'mode': e.get('mode')}
        feats = [ext, 'entries-%d' % len(entries)] + sorted({'%s-%d' % (x['kind'], x['bpp']) for x in entries})
        s.add(name, ext, data, e['w'], e['h'], e['rgba'], feats + list(features),
              why + ' Shown: entry %d (%dx%d, %s %d bpp).' % (i, e['w'], e['h'], e['kind'].upper(), e['bpp']),
              alpha0_rgb_any=e['alpha0'], entry=info)

    add('ico_multi_png256', [ent(16, 16, 4), ent(32, 32, 8), ent(48, 48, 32, 'alpha'), ent(256, 256, 32, kind='png')],
        'The usual Vista-style set: 16/4-bit, 32/8-bit, 48/32-bit DIBs and a 256x256 PNG (directory width/height 0).')
    add('ico_dib_sizes_depths', [ent(16, 16, 1), ent(16, 16, 32, 'alpha'), ent(32, 32, 4), ent(32, 32, 32, 'alpha'),
                                 ent(48, 48, 8), ent(48, 48, 24), ent(48, 48, 32, 'alpha')],
        'Seven DIB entries, three sizes: the 48x48 at the deepest bit depth.')
    add('ico_dib256', [ent(32, 32, 8), ent(256, 256, 32, 'alpha')], 'A 256x256 DIB entry (directory 0 = 256).')
    add('ico_1bit_32', [ent(32, 32, 1)], '1-bit icon: black/white table, AND mask; some transparent pixels have XOR 1 '
        '("inverted screen" on Windows), still transparent here (ours).')
    add('ico_4bit_32', [ent(32, 32, 4)], '4-bit icon with AND mask.')
    add('ico_8bit_48', [ent(48, 48, 8)], '8-bit icon with AND mask.')
    add('ico_24bit_32', [ent(32, 32, 24)], '24-bit icon with AND mask.')
    add('ico_32bit_alpha_48', [ent(48, 48, 32, 'alpha')], '32-bit icon with its own alpha (soft edge).')
    add('ico_32bit_alpha_zero', [ent(32, 32, 32, 'alpha0')], '32-bit icon whose alpha bytes are all 0: the AND mask '
        'gives the transparency (ours).')
    add('ico_32bit_mask_conflict', [ent(32, 32, 32, 'conflict')], '32-bit icon with alpha and a random AND mask: the '
        'alpha wins, the mask is ignored (ours).')
    add('ico_png_rgb_64', [ent(64, 64, 24, kind='png-rgb')], 'A PNG entry without alpha (colour type 2): opaque.')
    add('ico_png_small_dib_large', [ent(32, 32, 32, kind='png'), ent(64, 64, 24)], 'A 32x32 PNG and a 64x64 24-bit '
        'DIB: size first, so the DIB.')
    add('ico_largest_first', [ent(48, 48, 32, 'alpha'), ent(32, 32, 8), ent(16, 16, 4)], 'Largest entry listed first.')
    add('ico_same_size_depths', [ent(32, 32, 1), ent(32, 32, 4), ent(32, 32, 8), ent(32, 32, 24),
                                 ent(32, 32, 32, 'alpha')], 'Five 32x32 entries, 1 to 32 bpp: the 32-bit one.')
    add('ico_same_size_depths_rev', [ent(32, 32, 32, 'alpha'), ent(32, 32, 24), ent(32, 32, 8), ent(32, 32, 4)],
        'Same, deepest listed first.')
    add('ico_odd_20', [ent(20, 20, 8), ent(20, 20, 24)], '20x20: XOR and AND rows padded to 4 bytes.')
    add('ico_nonsquare_24x16', [ent(24, 16, 4), ent(12, 8, 4)], 'Non-square entries.')
    add('ico_dir_bitcount_zero', [ent(32, 32, 4, dir_zero=True), ent(32, 32, 8, dir_zero=True)],
        'Directory wPlanes and wBitCount 0: the depth comes from each image\'s own header.')
    add('ico_png256_dib128', [ent(128, 128, 32, 'alpha'), ent(256, 256, 32, kind='png')], 'PNG 256 over DIB 128.')
    add('ico_sizeimage_zero', [ent(16, 16, 8, sizeimage=False), ent(32, 32, 24, sizeimage=False)],
        'Entries with biSizeImage 0.')
    add('ico_17x17_1bit', [ent(17, 17, 1)], '1-bit 17x17: odd width.')
    # cursors
    add('cur_1bit_32', [ent(32, 32, 1, hotspot=(3, 2))], 'Classic 1-bit cursor; hotspot (3,2) in the directory.', 2)
    add('cur_32bit_alpha_32', [ent(32, 32, 32, 'alpha', hotspot=(16, 16))], '32-bit cursor with alpha.', 2)
    add('cur_multi', [ent(32, 32, 4, hotspot=(0, 0)), ent(48, 48, 32, 'alpha', hotspot=(24, 24)),
                      ent(64, 64, 32, kind='png', hotspot=(31, 40))], 'Cursor with three sizes, largest a PNG.', 2)
    add('cur_same_size', [ent(32, 32, 24, hotspot=(1, 31)), ent(32, 32, 8, hotspot=(31, 1))],
        'Two 32x32 cursor images: the directory holds hotspots, so the depth comes from the images (24 bpp).', 2)
    add('cur_png256', [ent(256, 256, 32, kind='png', hotspot=(128, 128)), ent(32, 32, 8, hotspot=(16, 16))],
        'A 256x256 PNG cursor image.', 2)
    # broken icons
    es = [ent(16, 16, 8), ent(32, 32, 24), ent(48, 48, 32, 'alpha')]
    add('ico_bad_offset', es, 'The largest entry\'s offset points past the end of the file: show the next best '
        '(ours, forgiving).', features=['broken'], expected_index=1, overrides={2: {'offset': 0x7FFFFF00}})
    # the largest entry's data stored last, and the file cut half-way through it
    es = [ent(16, 16, 4), ent(48, 48, 8), ent(32, 32, 24)]
    order = [0, 2, 1]
    n = len(es)
    head = bytearray(struct.pack('<HHH', 0, 1, n))
    off = 6 + 16 * n
    pos = {}
    blob = bytearray()
    for i in order:
        pos[i] = off + len(blob)
        blob += es[i]['blob']
    for i, e in enumerate(es):
        cc = (1 << e['bpp']) if e['bpp'] < 8 else 0
        head += struct.pack('<BBBBHHII', e['w'], e['h'], cc, 0, 1, e['bpp'], len(e['blob']), pos[i])
    data = bytes(head + blob)
    data = data[:len(data) - len(es[1]['blob']) // 2]
    s.add('ico_entry_cut', 'ico', data, 32, 32, es[2]['rgba'], ['ico', 'broken', 'truncated'],
          'The file ends half-way through the largest entry (48x48, stored last): show the next best, 32x32 (ours).',
          alpha0_rgb_any=es[2]['alpha0'], entry={'index': 2, 'of': 3, 'width': 32, 'height': 32, 'bpp': 24,
                                                  'kind': 'dib', 'mode': 'and-mask'})
    es = [ent(16, 16, 4)]
    s.add('ico_count_zero', 'ico', ico_bytes(es, count=0), 0, 0, b'', ['ico', 'broken'],
          'idCount 0: no images; refuse.', expected='refuse')
    s.add('ico_bad_type', 'ico', ico_bytes(es, typ=3), 0, 0, b'', ['ico', 'broken'],
          'idType 3 (1 = icon, 2 = cursor): refuse.', expected='refuse')
    s.add('ico_dir_cut', 'ico', ico_bytes([ent(16, 16, 4), ent(32, 32, 4)])[:20], 0, 0, b'', ['ico', 'broken'],
          'The directory is cut short: refuse.', expected='refuse')
    es = [ent(16, 16, 4), ent(32, 32, 8)]
    s.add('ico_all_entries_bad', 'ico', ico_bytes(es, overrides={0: {'offset': 0x40000000}, 1: {'offset': 0x40000100}}),
          0, 0, b'', ['ico', 'broken'], 'Every entry\'s offset is past the end: refuse.', expected='refuse')


def g_broken(s):
    def refuse(name, data, why, feats=()):
        s.add(name, 'bmp', data, 0, 0, b'', ['broken'] + list(feats), why, expected='refuse')

    seed = s.next_seed()
    rgb = design_rgb(8, 4, seed)
    good = bmp(hdr(40, 8, 4, 24), pack24(rgb, 8, 4, False))
    refuse('empty_file', b'', 'Zero bytes.')
    refuse('trunc_fileheader', good[:10], 'Cut inside BITMAPFILEHEADER.', ['truncated'])
    refuse('trunc_infoheader', good[:14 + 24], 'Cut inside BITMAPINFOHEADER.', ['truncated'])
    core = bmp(hdr(12, 8, 4, 24), pack24(rgb, 8, 4, False))
    refuse('trunc_coreheader', core[:14 + 8], 'Cut inside BITMAPCOREHEADER.', ['truncated'])
    v5 = bmp(hdr(124, 8, 4, 24), pack24(rgb, 8, 4, False))
    refuse('trunc_v5header', v5[:14 + 100], 'Cut inside BITMAPV5HEADER (and no pixels).', ['truncated'])
    refuse('bad_magic_BA', b'BA' + good[2:], 'bfType "BA" (an OS/2 bitmap array), not "BM": refuse.')
    refuse('header_size_20', good[:14] + struct.pack('<I', 20) + good[18:], 'biSize 20: no such header.')
    refuse('header_size_huge', good[:14] + struct.pack('<I', 100000) + good[18:], 'biSize 100000, past the end.')
    pal = make_palette(256, seed)
    rows = index_rows(10, 4, 256, seed)
    full = bmp(hdr(40, 10, 4, 8), pack_indexed(rows, 8, False), pre=quad(pal))
    refuse('palette_cut', full[:14 + 40 + 400], 'The file ends inside the colour table (bfOffBits past the end).',
           ['truncated'])
    # colour table claims more than there is room for
    p16 = make_palette(16, seed + 1)
    rows = index_rows(12, 5, 20, seed + 2)
    data = bmp(hdr(40, 12, 5, 8, clr_used=256), pack_indexed(rows, 8, False), pre=quad(p16))
    s.add('palette_claims_256_has_16', 'bmp', data, 12, 5, rgba_indexed(rows, p16), ['broken', 'bpp8', 'short-palette'],
          'biClrUsed 256 but bfOffBits leaves room for 16 entries: the table ends at bfOffBits (ours), indices 16+ '
          'are opaque black.')
    # pixel data cut short
    w, h = 20, 10
    rgb = design_rgb(w, h, s.next_seed())
    data = bmp(hdr(40, w, h, 24), pack24(rgb, w, h, False))
    keep = 6
    cut = data[:14 + 40 + row_stride(w, 24) * keep]
    rgba = rgba_from_rgb(rgb)
    for y in range(h - keep):
        rgba[y * w * 4:(y + 1) * w * 4] = bytes(w * 4)
    s.add('pixels_cut_rows_24', 'bmp', cut, w, h, rgba, ['broken', 'truncated', 'bpp24', 'bottom-up'],
          'Bottom-up 24 bpp cut after 6 of 10 rows: the bottom 6 rows, the top 4 transparent black (ours).',
          alpha0_rgb_any=True)
    w, h = 17, 9
    p = make_palette(256, s.next_seed())
    rows = index_rows(w, h, 256, s.next_seed())
    data = bmp(hdr(40, w, -h, 8), pack_indexed(rows, 8, True), pre=quad(p))
    cut = data[:14 + 40 + 1024 + row_stride(w, 8) * 4 + 7]
    rgba = rgba_indexed(rows, p)
    for i in range(4 * w + 7, w * h):
        rgba[i * 4:i * 4 + 4] = b'\0\0\0\0'
    s.add('pixels_cut_midrow_8', 'bmp', cut, w, h, rgba, ['broken', 'truncated', 'bpp8', 'top-down'],
          'Top-down 8 bpp cut 7 bytes into the fifth row: 4 rows and 7 pixels, the rest transparent black (ours).',
          alpha0_rgb_any=True)
    w, h = 37, 8
    p = [(10, 20, 30), (240, 230, 220)]
    rows = index_rows(w, h, 2, s.next_seed())
    data = bmp(hdr(40, w, h, 1), pack_indexed(rows, 1, False), pre=quad(p))
    cut = data[:14 + 40 + 8 + row_stride(w, 1) * 3 + 3]
    rgba = rgba_indexed(rows, p)
    for y in range(h):
        d = h - 1 - y
        for x in range(w):
            if not (d < 3 or (d == 3 and x < 24)):
                rgba[(y * w + x) * 4:(y * w + x) * 4 + 4] = b'\0\0\0\0'
    s.add('pixels_cut_midrow_1', 'bmp', cut, w, h, rgba, ['broken', 'truncated', 'bpp1', 'bottom-up'],
          'Bottom-up 1 bpp cut 3 bytes into the fourth data row: 3 rows and 24 pixels from the bottom (ours).',
          alpha0_rgb_any=True)
    w, h = 9, 3
    masks = (0xF800, 0x07E0, 0x001F, 0)
    vals = bitfield_values(w, h, 16, masks, s.next_seed(), False)
    data = bmp(hdr(40, w, -h, 16, BI_BITFIELDS), pack_words(vals, w, h, 16, True), pre=struct.pack('<III', *masks[:3]))
    cut = data[:14 + 40 + 12 + row_stride(w, 16) + 9]
    rgba = rgba_bitfields(vals, masks, False)
    for i in range(w + 4, w * h):
        rgba[i * 4:i * 4 + 4] = b'\0\0\0\0'
    s.add('pixels_cut_halfpixel_16', 'bmp', cut, w, h, rgba, ['broken', 'truncated', 'bpp16', 'bitfields'],
          'Top-down 5-6-5 cut inside the fifth pixel of row 2 (one byte of it): 4 pixels of that row, the half pixel '
          'and the rest transparent black (ours).', alpha0_rgb_any=True)
    refuse('pixels_none', data[:14 + 40 + 12], 'Headers and masks, then nothing: bfOffBits at the end of the file.',
           ['truncated'])
    # RLE cut short / no end of bitmap
    pal256 = make_palette(256, 55)
    pal16 = make_palette(16, 56)
    for bpp, pal in ((8, pal256), (4, pal16)):
        rows = run_rows(15, 6, 1 << bpp, s.next_seed())
        ops = rle_compress(rows[::-1], bpp, eol_last=True, eob=False)
        rle_file(s, 'rle%d_no_eob' % bpp, bpp, 15, 6, ops, pal, check_rows=rows[::-1], features=['broken'],
                 why='Every row and its end of line, but no end of bitmap: the whole picture (ours).')
        rows = run_rows(15, 6, 1 << bpp, s.next_seed())
        ops = rle_compress(rows[::-1], bpp)
        k = [i for i, op in enumerate(ops) if op[0] == 'eol'][2]
        rle_file(s, 'rle%d_cut_short' % bpp, bpp, 15, 6, ops[:k + 3], pal, size_image=len(rle_bytes(ops, bpp)),
                 features=['broken', 'truncated'],
                 why='RLE data that stops after three rows and a bit (file cut at an op boundary): what was drawn, the '
                     'rest transparent (ours).')
    rle_file(s, 'rle8_cut_in_absolute', 8, 10, 2, [('run', 10, 3), ('eol',), ('run', 2, 4),
                                                   ('abs', [7, 8, 9, 10], {'declared': 7})], pal256,
             features=['broken', 'truncated'],
             why='Cut inside an absolute run of 7 after 4 of its indices: those 4 are drawn (ours).')
    rle_file(s, 'rle4_cut_in_absolute', 4, 12, 2, [('run', 12, (1, 2)), ('eol',),
                                                   ('abs', [3, 4, 5, 6], {'declared': 9})], pal16,
             features=['broken', 'truncated'], why='RLE4 cut after 2 of an absolute run\'s 5 bytes: 4 indices drawn.')
    rle_file(s, 'rle8_cut_in_delta', 8, 8, 3, [('run', 8, 1), ('eol',), ('run', 3, 2), ('bytes', b'\x00\x02\x05')],
             pal256, features=['broken', 'truncated'], why='Cut inside a delta escape: stop there.')
    rle_file(s, 'rle8_cut_after_count', 8, 8, 2, [('run', 8, 1), ('eol',), ('run', 5, 2), ('bytes', b'\x06')], pal256,
             features=['broken', 'truncated'], why='A lone count byte at the end: ignored.')
    # bitfields
    bitfield_file(s, 'bf16_mask_green_zero', 16, (0xF800, 0, 0x001F, 0), features=['broken'],
                  why='Green mask 0: green is 0 everywhere (ours); bits 5-10 are random.')
    seed = s.next_seed()
    vals = bitfield_values(6, 3, 32, (0xFF0000, 0xFF00, 0xFF, 0), seed)
    refuse('bf32_masks_all_zero', bmp(hdr(40, 6, 3, 32, BI_BITFIELDS), pack_words(vals, 6, 3, 32, False),
                                      pre=bytes(12)), 'BI_BITFIELDS with all three masks 0: nothing left.')
    refuse('bf32_mask_not_contiguous', bmp(hdr(40, 6, 3, 32, BI_BITFIELDS), pack_words(vals, 6, 3, 32, False),
                                           pre=struct.pack('<III', 0xF0F00000, 0xFF00, 0xFF)),
           'Red mask F0F00000: "must be contiguous"; refuse (ours).')
    rgb = design_rgb(6, 3, seed)
    refuse('bitfields_24bpp', bmp(hdr(40, 6, 3, 24, BI_BITFIELDS), pack24(rgb, 6, 3, False),
                                  pre=struct.pack('<III', 0xFF0000, 0xFF00, 0xFF)),
           'BI_BITFIELDS with 24 bpp ("valid when used with 16- and 32-bpp"): refuse.')
    # sizes
    bits = pack24(rgb, 6, 3, False)
    refuse('width_zero', bmp(hdr(40, 0, 3, 24), bits), 'biWidth 0.')
    refuse('height_zero', bmp(hdr(40, 6, 0, 24), bits), 'biHeight 0.')
    refuse('width_negative', bmp(hdr(40, -6, 3, 24), bits), 'biWidth -6.')
    refuse('core_width_zero', bmp(hdr(12, 0, 3, 24), bits), 'bcWidth 0.')
    refuse('height_overflow', bmp(hdr(40, 16, 0x7FFFFFFF, 24), bits), 'biHeight 2^31-1 with width 16: the bitmap\'s '
           'size overflows 32 bits; refuse (ours).', ['declared-size-overflow'])
    refuse('height_int_min', bmp(hdr(40, 16, -0x80000000, 24), bits), 'biHeight -2^31: no positive height.',
           ['declared-size-overflow'])
    refuse('size_product_overflow', bmp(hdr(40, 70000, 70000, 32), bits), '70000x70000 at 32 bpp: 19.6 GB, over 32 '
           'bits; refuse (ours).', ['declared-size-overflow'])
    refuse('bpp_7', bmp(hdr(40, 6, 3, 7), bits), 'biBitCount 7.')
    refuse('bpp_0_rgb', bmp(hdr(40, 6, 3, 0), bits), 'biBitCount 0 with BI_RGB (0 is only for JPEG/PNG).')
    refuse('compression_cmyk', bmp(hdr(40, 6, 3, 24, BI_CMYK), bits), 'BI_CMYK (11, metafile only): refuse.')
    refuse('compression_99', bmp(hdr(40, 6, 3, 24, 99), bits), 'Compression 99: unknown.')
    refuse('rle8_with_bpp4', bmp(hdr(40, 6, 3, 4, BI_RLE8), b'\x06\x01\x00\x01', pre=quad(make_palette(16, 3))),
           'BI_RLE8 with biBitCount 4.')
    refuse('rle4_with_bpp8', bmp(hdr(40, 6, 3, 8, BI_RLE4), b'\x06\x11\x00\x01', pre=quad(make_palette(256, 3))),
           'BI_RLE4 with biBitCount 8.')
    refuse('offbits_past_eof', bmp(hdr(40, 6, 3, 24), bits, off=100000), 'bfOffBits past the end of the file.')
    w, h = 9, 4
    p = make_palette(16, s.next_seed())
    rows = index_rows(w, h, 16, s.next_seed())
    data = bmp(hdr(40, w, h, 4), pack_indexed(rows, 4, False), pre=quad(p), off=0)
    s.add('offbits_zero', 'bmp', data, w, h, rgba_indexed(rows, p), ['broken', 'bpp4'],
          'bfOffBits 0: taken as "the pixels follow the colour table" (ours, forgiving).')


def build_suite(outdir, log=print):
    os.makedirs(outdir, exist_ok=True)
    for f in os.listdir(outdir):
        if f.endswith(('.bmp', '.ico', '.cur', '.rgba')) or f == 'cases.json':
            os.remove(os.path.join(outdir, f))
    s = Suite(outdir, log)
    for g in (g_palette, g_direct, g_bitfields, g_headers, g_colour_space, g_rle, g_jpeg_png, g_icons, g_broken):
        log('%s ...' % g.__name__[2:])
        g(s)
    write_cases(outdir, s.cases)
    return s.cases


def write_cases(outdir, cases):
    with open(os.path.join(outdir, 'cases.json'), 'w', encoding='utf-8') as f:
        json.dump(cases, f, indent=1, ensure_ascii=False)
        f.write('\n')


# ================================================================================================ Windows' decoder

PS_DECODE = r'''
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName PresentationCore
Add-Type -AssemblyName WindowsBase
$list = [IO.File]::ReadAllLines('__LIST__')
$out = '__OUT__'
$opts = [System.Windows.Media.Imaging.BitmapCreateOptions]::PreservePixelFormat -bor [System.Windows.Media.Imaging.BitmapCreateOptions]::IgnoreColorProfile
$lines = New-Object System.Collections.ArrayList
foreach ($f in $list) {
  if (-not $f) { continue }
  $name = [IO.Path]::GetFileName($f)
  try {
    $bytes = [IO.File]::ReadAllBytes($f)
    $ms = New-Object System.IO.MemoryStream(,$bytes)
    $dec = [System.Windows.Media.Imaging.BitmapDecoder]::Create($ms, $opts, [System.Windows.Media.Imaging.BitmapCacheOption]::OnLoad)
    $codec = $dec.CodecInfo.FriendlyName
    $n = $dec.Frames.Count
    if ($n -eq 0) { [void]$lines.Add("ERR`t$name`tno frames") }
    for ($i = 0; $i -lt $n; $i++) {
      try {
        $fr = $dec.Frames[$i]
        $cv = New-Object System.Windows.Media.Imaging.FormatConvertedBitmap
        $cv.BeginInit(); $cv.Source = $fr; $cv.DestinationFormat = [System.Windows.Media.PixelFormats]::Bgra32; $cv.EndInit()
        $w = $cv.PixelWidth; $h = $cv.PixelHeight
        $buf = New-Object byte[] ($w * $h * 4)
        $cv.CopyPixels($buf, $w * 4, 0)
        [IO.File]::WriteAllBytes((Join-Path $out ('{0}.{1}.bgra' -f $name, $i)), $buf)
        [void]$lines.Add("OK`t$name`t$i`t$w`t$h`t$($fr.Format)`t$codec")
      } catch {
        $e = $_.Exception; while ($e.InnerException) { $e = $e.InnerException }
        [void]$lines.Add("FERR`t$name`t$i`t" + ($e.Message -replace '[\r\n\t]+', ' '))
      }
    }
  } catch {
    $e = $_.Exception; while ($e.InnerException) { $e = $e.InnerException }
    [void]$lines.Add("ERR`t$name`t" + ($e.Message -replace '[\r\n\t]+', ' '))
  }
}
[IO.File]::WriteAllLines((Join-Path $out 'wic.txt'), $lines)
'''


def run_wic(files, tmp, timeout):
    lst = os.path.join(tmp, 'files.txt')
    with open(lst, 'w', encoding='utf-8') as f:
        f.write('\n'.join(files))
    res = os.path.join(tmp, 'wic.txt')
    if os.path.exists(res):
        os.remove(res)
    script = PS_DECODE.replace('__LIST__', lst.replace("'", "''")).replace('__OUT__', tmp.replace("'", "''"))
    enc = base64.b64encode(script.encode('utf-16-le')).decode('ascii')
    try:
        subprocess.run(['powershell', '-NoProfile', '-NonInteractive', '-EncodedCommand', enc], capture_output=True,
                       text=True, errors='replace', timeout=timeout)
    except subprocess.TimeoutExpired:
        return None
    if not os.path.exists(res):
        return None
    out = {}
    with open(res, encoding='utf-8-sig', errors='replace') as f:
        for line in f.read().splitlines():
            p = line.split('\t')
            e = out.setdefault(p[1], {'frames': [], 'error': None, 'frame_errors': []})
            if p[0] == 'OK':
                e['frames'].append({'i': int(p[2]), 'w': int(p[3]), 'h': int(p[4]), 'fmt': p[5], 'codec': p[6]})
            elif p[0] == 'FERR':
                e['frame_errors'].append(p[3])
            else:
                e['error'] = p[2] if len(p) > 2 else '?'
    return out


def max_diff(exp, got, alpha0_any):
    if exp == got:
        return 0
    md = 0
    for i in range(0, len(exp), 4):
        if alpha0_any and exp[i + 3] == 0:
            d = got[i + 3]
        else:
            d = max(abs(exp[i] - got[i]), abs(exp[i + 1] - got[i + 1]), abs(exp[i + 2] - got[i + 2]),
                    abs(exp[i + 3] - got[i + 3]))
        if d > md:
            md = d
            if md == 255:
                break
    return md


def windows_compare(outdir, cases=None, log=print):
    if cases is None:
        with open(os.path.join(outdir, 'cases.json'), encoding='utf-8') as f:
            cases = json.load(f)
    tmp = tempfile.mkdtemp(prefix='gvg_bmpwic_')
    try:
        risky = [c for c in cases if 'declared-size-overflow' in c['features']]
        normal = [c for c in cases if c not in risky]
        wic = run_wic([os.path.abspath(os.path.join(outdir, c['file'])) for c in normal], tmp, 1800) or {}
        for c in risky:
            r = run_wic([os.path.abspath(os.path.join(outdir, c['file']))], tmp, 120)
            wic[c['file']] = (r or {}).get(c['file'], {'frames': [], 'error': 'timed out or crashed',
                                                       'frame_errors': []})
        for c in cases:
            e = wic.get(c['file'], {'frames': [], 'error': 'no result', 'frame_errors': []})
            with open(os.path.join(outdir, c['file'].rsplit('.', 1)[0] + '.rgba'), 'rb') as f:
                side = f.read()
            ew, eh = struct.unpack_from('<II', side)
            exp = side[8:]
            if not e['frames']:
                msg = e['error'] or ('; '.join(e['frame_errors']) or 'no frames')
                c['windows'] = {'decodes': False, 'max_diff': None, 'note': 'Windows refuses: ' + msg}
                continue
            best = None
            for fr in e['frames']:
                with open(os.path.join(tmp, '%s.%d.bgra' % (c['file'], fr['i'])), 'rb') as f:
                    b = f.read()
                got = bytearray(b)
                got[0::4], got[2::4] = b[2::4], b[0::4]
                if c['expected'] == 'refuse' or (fr['w'], fr['h']) != (ew, eh):
                    cand = (1000, fr, None)
                else:
                    cand = (max_diff(exp, got, c['alpha0_rgb_any']), fr, None)
                if best is None or cand[0] < best[0]:
                    best = cand
            md, fr = best[0], best[1]
            nf = len(e['frames'])
            where = ' (frame %d of %d)' % (fr['i'], nf) if nf > 1 else ''
            fmt = '%s %s' % (fr['codec'], fr['fmt'])
            if c['expected'] == 'refuse':
                c['windows'] = {'decodes': True, 'max_diff': None,
                                'note': 'Windows decodes it (%dx%d, %s)%s; we refuse' % (fr['w'], fr['h'], fmt, where)}
            elif md == 1000:
                sizes = ', '.join('%dx%d' % (x['w'], x['h']) for x in e['frames'])
                c['windows'] = {'decodes': True, 'max_diff': None,
                                'note': 'Windows gives %s, not %dx%d (%s)' % (sizes, ew, eh, fmt)}
            else:
                note = fmt + where
                if md > c['tolerance']:
                    note += '; differs beyond the tolerance'
                c['windows'] = {'decodes': True, 'max_diff': md, 'note': note}
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    write_cases(outdir, cases)
    summarize_windows(cases, log)
    return cases


def summarize_windows(cases, log=print):
    groups = {}
    for c in cases:
        wn = c.get('windows')
        if not wn:
            continue
        if c['expected'] == 'refuse':
            k = 'we refuse, Windows decodes' if wn['decodes'] else 'both refuse'
        elif not wn['decodes']:
            k = 'Windows refuses'
        elif wn['max_diff'] is None:
            k = 'Windows gives another size'
        elif wn['max_diff'] <= c['tolerance']:
            k = 'same'
        else:
            k = 'differs'
        groups.setdefault(k, []).append(c['file'])
    for k in sorted(groups):
        log('%-28s %3d  %s' % (k, len(groups[k]), ' '.join(groups[k]) if k != 'same' else ''))


# ================================================================================================ verify: own parser
# Nothing below uses the generator's code: a minimal reader of the files written from the same documentation.

class Refused(Exception):
    pass


def _u16(d, o):
    return d[o] | d[o + 1] << 8


def _u32(d, o):
    return d[o] | d[o + 1] << 8 | d[o + 2] << 16 | d[o + 3] << 24


def _s32(d, o):
    v = _u32(d, o)
    return v - (1 << 32) if v >= 1 << 31 else v


def _field(mask):
    """(shift, width) of a contiguous mask, None for 0."""
    if mask == 0:
        return None
    sh = 0
    while not (mask >> sh) & 1:
        sh += 1
    n = 0
    while (mask >> (sh + n)) & 1:
        n += 1
    if mask >> (sh + n):
        raise Refused('mask %08X not contiguous' % mask)
    return sh, n


def _scaler(f):
    if f is None:
        return None
    sh, n = f
    m = (1 << n) - 1
    table = None
    if n <= 16:
        table = bytes(int(v * 255.0 / m + 0.5) for v in range(m + 1))
    return sh, m, table


def _apply(raw, sc):
    sh, m, table = sc
    v = (raw >> sh) & m
    return table[v] if table is not None else int(v * 255.0 / m + 0.5)


def v_png(b):
    if bytes(b[:8]) != PNG_SIG:
        raise Refused('not a PNG')
    p, ihdr, idat = 8, None, bytearray()
    while p + 12 <= len(b):
        ln = int.from_bytes(b[p:p + 4], 'big')
        typ = bytes(b[p + 4:p + 8])
        body = bytes(b[p + 8:p + 8 + ln])
        if len(body) != ln or p + 12 + ln > len(b):
            raise Refused('PNG chunk cut short')
        if zlib.crc32(typ + body) & 0xFFFFFFFF != int.from_bytes(b[p + 8 + ln:p + 12 + ln], 'big'):
            raise Refused('PNG CRC')
        p += 12 + ln
        if typ == b'IHDR':
            ihdr = struct.unpack('>IIBBBBB', body)
        elif typ == b'IDAT':
            idat += body
        elif typ == b'IEND':
            break
    if ihdr is None:
        raise Refused('no IHDR')
    w, h, bd, ct, _, _, il = ihdr
    if bd != 8 or ct not in (2, 6) or il:
        raise Refused('PNG kind not handled here')
    ch = 4 if ct == 6 else 3
    try:
        raw = zlib.decompress(bytes(idat))
    except zlib.error:
        raise Refused('PNG zlib')
    st = w * ch
    if len(raw) < h * (st + 1):
        raise Refused('PNG data short')
    out = bytearray(w * h * 4)
    prev = bytearray(st)
    for y in range(h):
        q = y * (st + 1)
        ft = raw[q]
        ln = bytearray(raw[q + 1:q + 1 + st])
        for i in range(st):
            a = ln[i - ch] if i >= ch else 0
            up = prev[i]
            if ft == 1:
                ln[i] = (ln[i] + a) & 255
            elif ft == 2:
                ln[i] = (ln[i] + up) & 255
            elif ft == 3:
                ln[i] = (ln[i] + ((a + up) >> 1)) & 255
            elif ft == 4:
                c = prev[i - ch] if i >= ch else 0
                pp = a + up - c
                pa, pb, pc = abs(pp - a), abs(pp - up), abs(pp - c)
                ln[i] = (ln[i] + (a if pa <= pb and pa <= pc else up if pb <= pc else c)) & 255
            elif ft:
                raise Refused('PNG filter %d' % ft)
        o = y * w * 4
        for x in range(w):
            out[o + 4 * x:o + 4 * x + 3] = ln[x * ch:x * ch + 3]
            out[o + 4 * x + 3] = ln[x * ch + 3] if ch == 4 else 255
        prev = ln
    return w, h, out


def v_jpeg(b):
    sys.path.insert(0, HERE)
    import jpeg_enc as je
    try:
        fr, info = je.decode_coefficients(bytes(b))
    except je.JpegError as e:
        raise Refused('JPEG: %s' % e)
    if len(fr.comps) != 3 or any((c.h, c.v) != (1, 1) for c in fr.comps):
        raise Refused('only 4:4:4 here')
    w, h = fr.w, fr.h
    k = [[(1 / math.sqrt(2) if u == 0 else 1.0) / 2 * math.cos(math.pi * u * (2 * x + 1) / 16) for u in range(8)]
         for x in range(8)]                                         # k[x][u]
    planes = []
    for c in fr.comps:
        q = info['qts'][c.tq]
        qn = [0] * 64
        for i in range(64):
            qn[je.ZZ[i]] = q[i]
        pl = bytearray(w * h)
        for by in range((h + 7) // 8):
            for bx in range((w + 7) // 8):
                blk = c.blocks[by * c.gw + bx]
                F = [blk[i] * qn[i] for i in range(64)]
                rowsum = [[sum(F[v * 8 + u] * k[x][u] for u in range(8)) for x in range(8)] for v in range(8)]
                for y in range(8):
                    if by * 8 + y >= h:
                        break
                    for x in range(8):
                        if bx * 8 + x >= w:
                            break
                        val = sum(rowsum[v][x] * k[y][v] for v in range(8)) + 128
                        pl[(by * 8 + y) * w + bx * 8 + x] = max(0, min(255, int(math.floor(val + 0.5))))
        planes.append(pl)
    out = bytearray(w * h * 4)
    for i in range(w * h):
        Y, cb, cr = planes[0][i] * 1.0, planes[1][i] - 128.0, planes[2][i] - 128.0
        for j, v in enumerate((Y + 1.402 * cr, Y - 0.344136 * cb - 0.714136 * cr, Y + 1.772 * cb)):
            out[i * 4 + j] = max(0, min(255, int(math.floor(v + 0.5))))
        out[i * 4 + 3] = 255
    return w, h, out


def v_bmp(d):
    n = len(d)
    if n < 18 or d[:2] != b'BM':
        raise Refused('no BITMAPFILEHEADER')
    off = _u32(d, 10)
    hs = _u32(d, 14)
    top = False
    size_image = clr = 0
    hm = None
    if hs == 12:
        if n < 26:
            raise Refused('core header cut short')
        w, h, bpp = _u16(d, 18), _u16(d, 20), _u16(d, 24)
        comp, esz = BI_RGB, 3
        if bpp not in (1, 4, 8, 24):
            raise Refused('core bpp %d' % bpp)
    elif hs >= 40:
        if n < 14 + hs:
            raise Refused('header cut short')
        w, h, bpp, comp, size_image, clr = _s32(d, 18), _s32(d, 22), _u16(d, 28), _u32(d, 30), _u32(d, 34), _u32(d, 46)
        esz = 4
        if h == -(1 << 31):
            raise Refused('height -2^31')
        top, h = h < 0, abs(h)
        if hs >= 52:
            hm = [_u32(d, 54), _u32(d, 58), _u32(d, 62), _u32(d, 66) if hs >= 56 else 0]
    else:
        raise Refused('header size %d' % hs)
    if w <= 0 or h <= 0:
        raise Refused('size %dx%d' % (w, h))
    table = 14 + hs
    masks, alpha_mask = None, False
    if comp == BI_BITFIELDS or comp == BI_ALPHABITFIELDS:
        if bpp not in (16, 32):
            raise Refused('bitfields at %d bpp' % bpp)
        if hs == 40:
            k = 4 if comp == BI_ALPHABITFIELDS else 3
            if n < table + 4 * k:
                raise Refused('masks cut short')
            masks = [_u32(d, table + 4 * i) for i in range(k)] + [0] * (4 - k)
            table += 4 * k
            alpha_mask = comp == BI_ALPHABITFIELDS
        else:
            masks = list(hm)
            alpha_mask = hs >= 56 or comp == BI_ALPHABITFIELDS
        if not any(masks[:3]):
            raise Refused('no colour masks')
    elif comp == BI_RGB:
        if bpp not in (1, 2, 4, 8, 16, 24, 32):
            raise Refused('bpp %d' % bpp)
    elif comp == BI_RLE8:
        if bpp != 8:
            raise Refused('RLE8 at %d bpp' % bpp)
    elif comp == BI_RLE4:
        if bpp != 4:
            raise Refused('RLE4 at %d bpp' % bpp)
    elif comp in (BI_JPEG, BI_PNG):
        if off < table or off >= n:
            raise Refused('no image data')
        payload = d[off:off + size_image] if size_image else d[off:]
        return (v_png if comp == BI_PNG else v_jpeg)(payload)
    else:
        raise Refused('compression %d' % comp)
    st = (w * bpp + 31) // 32 * 4
    if st * h >= 1 << 32 or 4 * w * h >= 1 << 32:
        raise Refused('too large')
    pal = []
    if bpp <= 8:
        cnt = clr if (esz == 4 and clr) else 1 << bpp
    else:
        cnt = clr if esz == 4 else 0
    if off < table:
        off = table + cnt * esz
    elif bpp <= 8:
        cnt = min(cnt, (off - table) // esz)
    if off >= n:
        raise Refused('no pixel data')
    if bpp <= 8:
        for i in range(min(cnt, 1 << bpp)):
            q = table + i * esz
            pal.append(bytes((d[q + 2], d[q + 1], d[q], 255)))
    black = b'\x00\x00\x00\xff'
    out = bytearray(w * h * 4)
    if comp in (BI_RLE8, BI_RLE4):
        x = y = 0
        p = off

        def put(v):
            nonlocal x
            if x < w and y < h:
                o = (y if top else h - 1 - y) * w + x
                out[o * 4:o * 4 + 4] = pal[v] if v < len(pal) else black
            x += 1

        while p + 2 <= n:
            c, v = d[p], d[p + 1]
            p += 2
            if c:
                for j in range(c):
                    put(v if bpp == 8 else (v >> 4 if j % 2 == 0 else v & 15))
            elif v == 0:
                x, y = 0, y + 1
            elif v == 1:
                break
            elif v == 2:
                if p + 2 > n:
                    break
                x, y = x + d[p], y + d[p + 1]
                p += 2
            else:
                nb = v if bpp == 8 else (v + 1) // 2
                got = d[p:p + nb]
                if bpp == 8:
                    for idx in got:
                        put(idx)
                else:
                    for j in range(min(v, 2 * len(got))):
                        put(got[j // 2] >> 4 if j % 2 == 0 else got[j // 2] & 15)
                p += nb + (nb & 1)
        return w, h, out
    present = bytearray(w * h)
    raws = []
    for r in range(h):
        y = r if top else h - 1 - r
        base = off + r * st
        if base >= n:
            break
        row = d[base:base + st]
        nb = len(row)
        o = y * w
        if bpp <= 8:
            mask = (1 << bpp) - 1
            for x in range(w):
                bit = x * bpp
                if (bit + bpp + 7) // 8 > nb:
                    break
                v = (row[bit >> 3] >> (8 - bpp - (bit & 7))) & mask
                out[(o + x) * 4:(o + x) * 4 + 4] = pal[v] if v < len(pal) else black
        elif bpp == 24:
            full = min(w, nb // 3)
            seg = row[:full * 3]
            q = o * 4
            out[q:q + full * 4:4] = seg[2::3]
            out[q + 1:q + full * 4:4] = seg[1::3]
            out[q + 2:q + full * 4:4] = seg[0::3]
            out[q + 3:q + full * 4:4] = b'\xff' * full
        else:
            sz = bpp // 8
            for x in range(min(w, nb // sz)):
                raws.append((o + x, int.from_bytes(row[x * sz:x * sz + sz], 'little')))
    if bpp in (16, 32):
        if masks is None:
            if bpp == 16:
                masks = [0x7C00, 0x03E0, 0x001F, 0]
            else:
                masks = [0xFF0000, 0xFF00, 0xFF, 0xFF000000 if any(r >> 24 for _, r in raws) else 0]
                alpha_mask = True
        scs = [_scaler(_field(m)) for m in masks[:3]]
        asc = _scaler(_field(masks[3])) if alpha_mask and masks[3] else None
        for i, raw in raws:
            px = [0 if sc is None else _apply(raw, sc) for sc in scs]
            px.append(255 if asc is None else _apply(raw, asc))
            out[i * 4:i * 4 + 4] = bytes(px)
    return w, h, out


def v_icon_image(b):
    if bytes(b[:8]) == PNG_SIG:
        return v_png(b)
    if len(b) < 40 or _u32(b, 0) < 40:
        raise Refused('icon image header')
    hs, w, h2, bpp, comp, clr = _u32(b, 0), _s32(b, 4), _s32(b, 8), _u16(b, 14), _u32(b, 16), _u32(b, 32)
    h = h2 // 2
    if w <= 0 or h <= 0 or comp != BI_RGB or bpp not in (1, 4, 8, 24, 32):
        raise Refused('icon image kind')
    cnt = (clr or 1 << bpp) if bpp <= 8 else 0
    xo = hs + 4 * cnt
    st, ast = (w * bpp + 31) // 32 * 4, (w + 31) // 32 * 4
    ao = xo + st * h
    if len(b) < ao + ast * h:
        raise Refused('icon image cut short')
    out = bytearray(w * h * 4)
    anyalpha = False
    for r in range(h):
        y = h - 1 - r
        row = b[xo + r * st:xo + (r + 1) * st]
        for x in range(w):
            q = (y * w + x) * 4
            if bpp <= 8:
                bit = x * bpp
                v = (row[bit >> 3] >> (8 - bpp - (bit & 7))) & ((1 << bpp) - 1)
                pe = hs + 4 * v
                out[q:q + 4] = bytes((b[pe + 2], b[pe + 1], b[pe], 255)) if v < cnt else b'\0\0\0\xff'
            else:
                s = x * (bpp // 8)
                out[q:q + 4] = bytes((row[s + 2], row[s + 1], row[s], row[s + 3] if bpp == 32 else 255))
                if bpp == 32 and row[s + 3]:
                    anyalpha = True
    if not anyalpha:
        for r in range(h):
            y = h - 1 - r
            row = b[ao + r * ast:ao + (r + 1) * ast]
            for x in range(w):
                q = (y * w + x) * 4
                out[q + 3] = 0 if (row[x >> 3] >> (7 - (x & 7))) & 1 else 255
    return w, h, out


def v_ico(d):
    if len(d) < 6:
        raise Refused('ICONDIR cut short')
    res, typ, cnt = _u16(d, 0), _u16(d, 2), _u16(d, 4)
    if res or typ not in (1, 2) or not cnt or len(d) < 6 + 16 * cnt:
        raise Refused('ICONDIR')
    cands = []
    for i in range(cnt):
        e = 6 + 16 * i
        w, h = d[e] or 256, d[e + 1] or 256
        size, offs = _u32(d, e + 8), _u32(d, e + 12)
        blob = d[offs:offs + size]
        depth = 0
        if bytes(blob[:8]) == PNG_SIG and len(blob) >= 26:
            depth = blob[24] * {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(blob[25], 1)
        elif len(blob) >= 16:
            depth = _u16(blob, 14)
        cands.append((-w * h, -depth, i, blob))
    for _, _, i, blob in sorted(cands, key=lambda c: c[:3]):
        try:
            return v_icon_image(blob) + (i,)
        except Refused:
            continue
    raise Refused('no entry decodes')


def v_colour_space(d):
    if len(d) < 18 or d[:2] != b'BM':
        return None
    hs = _u32(d, 14)
    if hs < 108 or len(d) < 14 + hs:
        return None
    t = _u32(d, 70)
    if t in (LCS_sRGB, LCS_WINDOWS_COLOR_SPACE):
        return {'type': 'sRGB'}
    if t == LCS_CALIBRATED_RGB:
        return {'type': 'calibrated', 'endpoints_fxpt2dot30': [_s32(d, 74 + 4 * i) for i in range(9)]}
    if t in (PROFILE_EMBEDDED, PROFILE_LINKED) and hs >= 124:
        pdata, psize = _u32(d, 126), _u32(d, 130)
        r = {'type': 'embedded' if t == PROFILE_EMBEDDED else 'linked', 'profile_data': pdata, 'size': psize}
        blob = d[14 + pdata:14 + pdata + psize]
        if t == PROFILE_EMBEDDED:
            r['valid'] = len(blob) == psize >= 128 and blob[36:40] == b'acsp' and int.from_bytes(blob[:4], 'big') == psize
        else:
            r['path'] = bytes(blob).split(b'\0')[0].decode('cp1252')
        return r
    return {'type': 'unknown'}


def cmd_verify(outdir):
    with open(os.path.join(outdir, 'cases.json'), encoding='utf-8') as f:
        cases = json.load(f)
    bad = 0
    listed = {c['file'] for c in cases}
    present = {f for f in os.listdir(outdir) if f.endswith(('.bmp', '.ico', '.cur'))}
    for f in sorted(present ^ listed):
        print('FAIL %s: %s' % (f, 'not in cases.json' if f in present else 'listed but missing'))
        bad += 1
    for c in cases:
        fn = c['file']
        msg = None
        try:
            with open(os.path.join(outdir, fn), 'rb') as f:
                data = f.read()
            with open(os.path.join(outdir, fn.rsplit('.', 1)[0] + '.rgba'), 'rb') as f:
                side = f.read()
            sw, sh = struct.unpack_from('<II', side)
            if len(side) != 8 + sw * sh * 4 or (sw, sh) != (c['width'], c['height']):
                raise AssertionError('sidecar size %dx%d / %d bytes vs cases.json %dx%d' % (sw, sh, len(side),
                                                                                          c['width'], c['height']))
            if c['expected'] not in ('pixels', 'refuse') or not isinstance(c['tolerance'], int):
                raise AssertionError('bad cases.json record')
            try:
                r = v_bmp(data) if fn.endswith('.bmp') else v_ico(data)
            except Refused as e:
                r = e
            if c['expected'] == 'refuse':
                if not isinstance(r, Refused):
                    raise AssertionError('the parser decodes it (%dx%d) but cases.json says refuse' % r[:2])
                if sw or sh:
                    raise AssertionError('refuse case with pixels in its sidecar')
            else:
                if isinstance(r, Refused):
                    raise AssertionError('the parser refuses it: %s' % r)
                w, h, got = r[:3]
                if (w, h) != (sw, sh):
                    raise AssertionError('parser gives %dx%d, sidecar %dx%d' % (w, h, sw, sh))
                exp = side[8:]
                tol = c['tolerance']
                worst = 0
                for i in range(0, len(exp) if bytes(got) != exp else 0, 4):
                    if c['alpha0_rgb_any'] and exp[i + 3] == 0:
                        dd = got[i + 3]
                    else:
                        dd = max(abs(exp[i + j] - got[i + j]) for j in range(4))
                    if dd > worst:
                        worst = dd
                        where = i // 4
                if worst > tol:
                    raise AssertionError('pixel (%d,%d) off by %d (tolerance %d)' % (where % w, where // w, worst, tol))
                if len(r) > 3 and c.get('entry') and r[3] != c['entry']['index']:
                    raise AssertionError('parser shows entry %d, cases.json %d' % (r[3], c['entry']['index']))
                if not c['alpha0_rgb_any'] and exp[3::4].count(0) and any(
                        f in c['features'] for f in ('rle-unset-pixels', 'truncated')):
                    raise AssertionError('transparent unset pixels but alpha0_rgb_any false')
            if fn.endswith('.bmp'):
                cs, want = v_colour_space(data), c['colour_space']
                if (cs is None) != (want is None) or (cs and cs['type'] != want['type']):
                    raise AssertionError('colour space %r vs cases.json %r' % (cs, want))
                if cs and cs['type'] in ('embedded', 'linked'):
                    for k in ('profile_data', 'size', 'valid', 'path'):
                        if k in cs and cs[k] != want.get(k):
                            raise AssertionError('colour space %s %r vs %r' % (k, cs[k], want.get(k)))
                if cs and cs['type'] == 'calibrated' and cs['endpoints_fxpt2dot30'] != want['endpoints_fxpt2dot30']:
                    raise AssertionError('calibrated endpoints differ')
        except (AssertionError, OSError, struct.error) as e:
            msg = str(e)
        if msg:
            bad += 1
            print('FAIL %s: %s' % (fn, msg))
    print('%d files checked, %d failed' % (len(cases), bad))
    return 1 if bad else 0


# ================================================================================================ main

def main(argv=None):
    ap = argparse.ArgumentParser(description='BMP / ICO / CUR test files for GVG.')
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('suite', help='write the test suite (and compare with Windows)')
    p.add_argument('outdir')
    p.add_argument('--no-windows', action='store_true', help='skip the comparison with Windows\' decoder')
    p = sub.add_parser('windows', help='decode the suite with Windows (WIC) and record the differences')
    p.add_argument('outdir')
    p = sub.add_parser('verify', help='read every file back with the separate parser and check the sidecars')
    p.add_argument('outdir')
    a = ap.parse_args(argv)
    if a.cmd == 'suite':
        cases = build_suite(a.outdir)
        total = sum(os.path.getsize(os.path.join(a.outdir, f)) for f in os.listdir(a.outdir))
        print('%d files (+ %d .rgba) in %s, %.1f MB, listed in cases.json' % (len(cases), len(cases), a.outdir,
                                                                             total / 1e6))
        if not a.no_windows:
            print('Windows (WIC) ...')
            windows_compare(a.outdir, cases)
        return 0
    if a.cmd == 'windows':
        windows_compare(a.outdir)
        return 0
    return cmd_verify(a.outdir)


if __name__ == '__main__':
    sys.exit(main())
