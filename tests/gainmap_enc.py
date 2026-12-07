# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Ultra HDR (gain-mapped JPEG) test suite for GVG's picture viewer, and its checker.

Written from Google's "Ultra HDR Image Format v1.1" page (developer.android.com/media/platform/hdr-image-format)
alone, with tests\\jpeg_enc.py (ITU-T T.81) encoding the pictures; no other codec's or library's source. The MPF
segment layout (the page only points at CIPA DC-x 007) follows ExifTool's MPF tag documentation and common
practice; files that can only be located through MPF are marked "locate": "mpf" in cases.json. Standard library
only.

Commands
  suite [OUTDIR]          write the files and OUTDIR\\cases.json (default build\\gainmapcheck). Every file is read
                          back (markers, XMP through xml.etree with namespaces, MPF, ICC) and compared with its
                          record before it is kept.
  check [OUTDIR] [--only TEXT]
                          run build\\gvg.exe on every file and compare it with this file's own reckoning; a line per
                          failure, a summary, exit status 1 if anything fails. Builds gvg.exe first if it's missing.

The files (spec: Encode, Gain map container, GContainer details)
  primary JPEG: SOI, [APP0 JFIF], [APP1 Exif], APP1 XMP, APP2 ICC_PROFILE, APP2 MPF (order varied), frame, EOI.
    XMP: hdrgm:Version="1.0" (hdrgm = http://ns.adobe.com/hdr-gain-map/1.0/; "Signal of the format") and a
    Container:Directory (http://ns.google.com/photos/1.0/container/): an rdf:Seq of Container:Item structs
    (Item = http://ns.google.com/photos/1.0/container/item/), first Item:Semantic="Primary" Item:Mime="image/jpeg",
    then Item:Semantic="GainMap" with Item:Length; Item:Padding optional on either (on the last item: bytes up to
    the end of the file). The gain map starts at the primary's length (found by parsing it to its EOI) plus the
    paddings and lengths before it.
    ICC: the spec requires a profile for the primary. Minimal ICC v4 matrix/TRC display profiles are written here
    (sRGB and Display P3 primaries, D65 white Bradford-adapted to D50 with a chad tag, wtpt D50, TRCs one
    parametricCurveType function 3 with sRGB's parameters, shared by rTRC/gTRC/bTRC).
    MPF: 'MPF\\0', then a TIFF header (II or MM, 42, 8) and the MP Index IFD: MPFVersion (0xB000 UNDEFINED 4
    "0100"), NumberOfImages (0xB001 LONG 2), MPEntry (0xB002 UNDEFINED 32), next IFD 0; each entry u32
    attributes (0x20030000 for the primary: representative image, baseline MP primary; 0 for the gain map), u32
    size, u32 offset from the MP header's byte-order field (0 for the primary), u16 u16 dependent entries 0.
  gain map JPEG, appended: 1 component (greyscale) or 3 (YCbCr), with its own APP1 XMP whose rdf:Description holds
    the hdrgm metadata (spec: HDR Gain map metadata): Version (Text, required, "1.0"), BaseRenditionIsHDR
    (Boolean, default False), GainMapMin (default 0), GainMapMax (required), Gamma (default 1), OffsetSDR and
    OffsetHDR (default 1/64): each a Real or an ordered array (rdf:Seq) of 1 or 3 Reals; HDRCapacityMin (Real,
    default 0), HDRCapacityMax (Real, required). Constraints: GainMapMax >= GainMapMin, Gamma > 0, offsets >= 0,
    HDRCapacityMin >= 0, HDRCapacityMax > HDRCapacityMin. "Handle invalid metadata": a required field missing or
    a value unparseable or out of range makes the metadata invalid; the gain map is then ignored and the SDR
    picture shown. Those files have "valid": false and a "why".

The reckoning (spec: Display), per base pixel, double precision
  SDR       = the decoded base samples / 255 through its profile's curve (sRGB's), in the base's own primaries
  recovery  = the decoded gain map samples / 255 (the gain map's own colour profile and orientation ignored, as
              the spec says), sampled bilinearly with pixel centres aligned: gx = clamp((x + 0.5) * gw / W - 0.5,
              0, gw - 1), likewise y (the spec: "bilinear or better", implementation defined)
  log_recovery = recovery ^ (1 / Gamma)
  weight    = clamp((log2(H) - HDRCapacityMin) / (HDRCapacityMax - HDRCapacityMin), 0, 1), and 1 - that when
              BaseRenditionIsHDR is True; H = max display boost (gvg --wide H)
  log_boost = GainMapMin * (1 - log_recovery) + GainMapMax * log_recovery
  HDR       = (SDR + OffsetSDR) * 2 ^ (log_boost * weight) - OffsetHDR, per channel; a 1-channel map gives R, G
              and B the same recovery, each with its own channel's metadata
  then the base's primaries to BT.709's (sRGB and Display P3 are both D65: no adaptation). gvg --decode IN OUT
  --wide H writes scRGB half floats with sRGB's curve extended (sign(l) * oetf(|l|)); they're linearised and
  compared within 0.5% relative or 1/1024 absolute; 8-bit output (sRGB, clipped) is accepted where the expected
  picture lies within 0..1, within rounding. Invalid files: the SDR picture at every H.
  Where the spec reads two ways the checker accepts the other reading too and counts it (READINGS below).
"""
import argparse
import glob
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import jpeg_enc as je  # noqa: E402

GVG = os.path.join(ROOT, 'build', 'gvg.exe')
DEFAULT_OUT = os.path.join(ROOT, 'build', 'gainmapcheck')

HEADROOMS = (1.0, 2.0, 4.0, 16.0)
TOL_REL, TOL_ABS = 0.005, 1.0 / 1024
INF = float('inf')

READINGS = {
    'clamp0': 'HDR values below 0 (the offset taken off a strongly attenuated near-black) clamped to 0 in the '
              "base's primaries; the spec's formula leaves them negative",
    'sdr_weight0': 'weight 0 with OffsetSDR != OffsetHDR shown as the SDR picture (HDRCapacityMin: "the minimum '
                   'display boost value for which the map is applied at all"); the formula gives SDR + OffsetSDR '
                   '- OffsetHDR',
    'sdr_brih': 'BaseRenditionIsHDR="True" treated as invalid (the metadata table says it must be False) and the '
                'base shown; the display section gives weight = 1 - clamp(...)',
    'sdr_minpos': 'GainMapMin > 0 treated as invalid (the encode section puts min content boost in (0, 1]); the '
                  'metadata table only asks for GainMapMin <= GainMapMax',
}


# ================================================================================================ colour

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


def xyz_of(x, y):
    return [x / y, 1.0, (1.0 - x - y) / y]


def rgb_to_xyz(prims, white):
    P = [[xyz_of(*prims[c])[r] for c in range(3)] for r in range(3)]
    S = mvec(minv(P), xyz_of(*white))
    return [[P[r][c] * S[c] for c in range(3)] for r in range(3)]


D65 = (0.3127, 0.3290)                                # IEC 61966-2-1 / SMPTE EG 432-1
PCS_D50 = [0.9642, 1.0, 0.8249]                       # ICC PCS illuminant
BRADFORD = [[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]]


def bradford(src, dst):
    rs, rd = mvec(BRADFORD, src), mvec(BRADFORD, dst)
    return mmul(minv(BRADFORD), mmul([[rd[0] / rs[0], 0, 0], [0, rd[1] / rs[1], 0], [0, 0, rd[2] / rs[2]]],
                                     BRADFORD))


PRIMARIES = {'srgb': ((0.64, 0.33), (0.30, 0.60), (0.15, 0.06)),
             'p3': ((0.680, 0.320), (0.265, 0.690), (0.150, 0.060))}
TO_709 = {k: mmul(minv(rgb_to_xyz(PRIMARIES['srgb'], D65)), rgb_to_xyz(PRIMARIES[k], D65)) for k in PRIMARIES}
FROM_709 = {k: minv(m) for k, m in TO_709.items()}
SRGB_PARA = (2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045)   # Y = (aX + b)^g for X >= d, cX below


def srgb_eotf(v):
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


def srgb_oetf(l):
    return 12.92 * l if l <= 0.0031308 else 1.055 * l ** (1 / 2.4) - 0.055


def linear_of(e):
    """a --wide value (sRGB's curve, extended both ways) as light"""
    a = abs(e)
    v = srgb_eotf(a)
    return -v if e < 0 else v


EOTF8 = [srgb_eotf(v / 255.0) for v in range(256)]


# ================================================================================================ ICC profiles

def s15(v):
    return int(math.floor(v * 65536 + 0.5))


def _mluc(text):
    s = text.encode('utf-16-be')
    return b'mluc' + bytes(4) + struct.pack('>II', 1, 12) + b'enUS' + struct.pack('>II', len(s), 28) + s


def _xyz_tag(v):
    return b'XYZ ' + bytes(4) + struct.pack('>3i', *[s15(t) for t in v])


_ICC_CACHE = {}


def icc_profile(kind):
    """ICC v4.3 display profile, matrix/TRC: colorants D50-adapted (Bradford) from the primaries and D65"""
    if kind in _ICC_CACHE:
        return _ICC_CACHE[kind]
    chad = bradford(xyz_of(*D65), PCS_D50)
    M = mmul(chad, rgb_to_xyz(PRIMARIES[kind], D65))
    para = b'para' + bytes(4) + struct.pack('>HH', 3, 0) + struct.pack('>5i', *[s15(v) for v in SRGB_PARA])
    name = {'srgb': 'GVG test sRGB (v4 matrix/TRC)', 'p3': 'GVG test Display P3 (v4 matrix/TRC)'}[kind]
    tags = [('desc', _mluc(name)), ('cprt', _mluc('No copyright, GVG test data')), ('wtpt', _xyz_tag(PCS_D50)),
            ('chad', b'sf32' + bytes(4) + struct.pack('>9i', *[s15(chad[r][c]) for r in range(3) for c in range(3)])),
            ('rXYZ', _xyz_tag([M[r][0] for r in range(3)])), ('gXYZ', _xyz_tag([M[r][1] for r in range(3)])),
            ('bXYZ', _xyz_tag([M[r][2] for r in range(3)])), ('rTRC', para), ('gTRC', 'rTRC'), ('bTRC', 'rTRC')]
    base = 128 + 4 + 12 * len(tags)
    data, table, placed = bytearray(), [], {}
    for sig, body in tags:
        if isinstance(body, str):
            off, ln = placed[body]
        else:
            data += bytes(-(base + len(data)) & 3)
            off, ln = base + len(data), len(body)
            data += body
            placed[sig] = (off, ln)
        table.append(struct.pack('>4sII', sig.encode('ascii'), off, ln))
    data += bytes(-(base + len(data)) & 3)
    size = base + len(data)
    hdr = struct.pack('>I4sI4s4s4s6H4s4sIIIQI3i4s16s28s', size, bytes(4), 0x04300000, b'mntr', b'RGB ', b'XYZ ',
                      2026, 11, 29, 0, 0, 0, b'acsp', bytes(4), 0, 0, 0, 0, 0, *[s15(v) for v in PCS_D50],
                      b'GVGt', bytes(16), bytes(28))
    prof = bytearray(hdr + struct.pack('>I', len(tags)) + b''.join(table) + data)
    prof[84:100] = hashlib.md5(bytes(prof)).digest()   # profile ID: flags, intent and ID are zero here
    _ICC_CACHE[kind] = bytes(prof)
    return _ICC_CACHE[kind]


# ================================================================================================ XMP writing

NS = {'x': 'adobe:ns:meta/', 'rdf': 'http://www.w3.org/1999/02/22-rdf-syntax-ns#',
      'hdrgm': 'http://ns.adobe.com/hdr-gain-map/1.0/', 'Container': 'http://ns.google.com/photos/1.0/container/',
      'Item': 'http://ns.google.com/photos/1.0/container/item/', 'xmp': 'http://ns.adobe.com/xap/1.0/'}
XMP_ID = b'http://ns.adobe.com/xap/1.0/\x00'


class XmpStyle:
    """How a packet is spelt. form: simple hdrgm values as attributes ('attr') or elements ('elem') (arrays are
    always rdf:Seq elements); prefix: other prefixes for the namespaces; ns_where: xmlns declarations on each
    rdf:Description, on rdf:RDF or on x:xmpmeta; quote: attribute quote; ws: pretty, compact (no whitespace),
    crlf, wild (tabs, CR LF, blank lines, comments, space around '=' and before '>' and '/>'); xpacket: the
    <?xpacket?> wrapper with padding; about: rdf:about=""; extra_desc: another rdf:Description (xmp:CreatorTool)
    first; dir_form: Container:Item structs as attributes on Container:Item inside rdf:li parseType="Resource"
    (the spec's example, 'spec'), as elements under parseType="Resource" ('elem'), or as nested rdf:Description
    nodes ('desc'); reverse: hdrgm fields in reverse order."""
    def __init__(self, form='attr', prefix=None, ns_where='desc', quote='"', ws='pretty', xpacket=True,
                 about=True, extra_desc=False, dir_form='spec', reverse=False):
        self.form, self.prefix, self.ns_where, self.quote, self.ws = form, dict(prefix or {}), ns_where, quote, ws
        self.xpacket, self.about, self.extra_desc, self.dir_form, self.reverse = (xpacket, about, extra_desc,
                                                                                  dir_form, reverse)

    def features(self, who):
        f = []
        if self.form != 'attr':
            f.append('%s XMP: element form' % who)
        if self.prefix:
            f.append('%s XMP prefixes %s' % (who, ', '.join('%s->%s' % kv for kv in sorted(self.prefix.items()))))
        if self.ns_where != 'desc':
            f.append('%s XMP: xmlns on %s' % (who, 'rdf:RDF' if self.ns_where == 'rdf' else 'x:xmpmeta'))
        if self.quote != '"':
            f.append("%s XMP: single quotes" % who)
        if self.ws != 'pretty':
            f.append('%s XMP whitespace: %s' % (who, self.ws))
        if not self.xpacket:
            f.append('%s XMP without <?xpacket?>' % who)
        if not self.about:
            f.append('%s XMP without rdf:about' % who)
        if self.extra_desc:
            f.append('%s XMP: two rdf:Description' % who)
        if self.dir_form != 'spec' and who == 'primary':
            f.append('directory structs: %s form' % self.dir_form)
        if self.reverse:
            f.append('%s XMP: fields in reverse order' % who)
        return f


S = XmpStyle


def _esc(s, q):
    s = s.replace('&', '&amp;').replace('<', '&lt;').replace('>', '&gt;')
    if q == '"':
        s = s.replace('"', '&quot;')
    elif q == "'":
        s = s.replace("'", '&apos;')
    return s


class _Writer:
    def __init__(self, st):
        self.st, self.k = st, 0
        self.nl = '\r\n' if st.ws in ('crlf', 'wild') else '\n'

    def name(self, qn):
        p, local = qn.split(':', 1)
        return self.st.prefix.get(p, p) + ':' + local

    def gap(self, depth):
        ws = self.st.ws
        if ws == 'compact':
            return ''
        if ws == 'wild':
            self.k += 1
            return (self.nl, self.nl + '\t' * depth, self.nl + self.nl + '  ' * depth, ' \t',
                    self.nl + '<!-- whitespace and comments -->' + self.nl + ' ' * depth)[self.k % 5]
        return self.nl + ' ' * depth

    def attr_gap(self, depth, n):
        ws = self.st.ws
        if ws == 'compact':
            return ' '
        if ws == 'wild':
            self.k += 1
            return (' ', self.nl + '\t\t', ' \t ', self.nl + '      ')[self.k % 4]
        return self.nl + ' ' * (depth + 3) if n > 2 else ' '

    def eq(self):
        if self.st.ws != 'wild':
            return '='
        self.k += 1
        return ('=', ' = ', '=' + self.nl + '   ', '\t=')[self.k % 4]

    def element(self, node, depth):
        tag, attrs, kids = node
        q = self.st.quote
        out = '<' + self.name(tag)
        for k, v in attrs:
            if k == 'xmlns':
                key, val = 'xmlns:' + self.st.prefix.get(v, v), NS[v]
            else:
                key, val = self.name(k), v
            out += self.attr_gap(depth, len(attrs)) + key + self.eq() + q + _esc(val, q) + q
        wild = self.st.ws == 'wild'
        if not kids:
            return out + (self.nl + ' ' * depth + '/>' if wild and attrs else '/>')
        if isinstance(kids, str):
            return out + '>' + _esc(kids, None) + '</' + self.name(tag) + '>'
        inner = ''.join(self.gap(depth + 1) + self.element(k, depth + 1) for k in kids)
        return out + '>' + inner + self.gap(depth) + '</' + self.name(tag) + ('\t' if wild else '') + '>'


def packet(descs, st):
    """XMP packet bytes for rdf:Description nodes (tag, attrs, kids); namespace declarations are ('xmlns', p)
    attributes on the descriptions, moved up when the style says so"""
    decls = []
    if st.ns_where != 'desc':
        moved = []
        for tag, attrs, kids in descs:
            decls += [v for k, v in attrs if k == 'xmlns' and v not in decls]
            moved.append((tag, [(k, v) for k, v in attrs if k != 'xmlns'], kids))
        descs = moved
    rdf_attrs = [('xmlns', 'rdf')]
    meta_attrs = [('xmlns', 'x'), ('x:xmptk', 'GVG gainmap_enc')]
    if st.ns_where == 'rdf':
        rdf_attrs += [('xmlns', p) for p in decls]
    elif st.ns_where == 'xmpmeta':
        meta_attrs = [('xmlns', 'x'), ('xmlns', 'rdf')] + [('xmlns', p) for p in decls] + [('x:xmptk', 'GVG gainmap_enc')]
        rdf_attrs = []
    w = _Writer(st)
    text = w.element(('x:xmpmeta', meta_attrs, [('rdf:RDF', rdf_attrs, descs)]), 0)
    if st.xpacket:
        text = ('<?xpacket begin="\ufeff" id="W5M0MpCehiHzreSzNTczkc9d"?>' + w.nl + text + w.nl +
                (' ' * 60 + w.nl) * 4 + '<?xpacket end="w"?>')
    return text.encode('utf-8')


def _about(st):
    return [('rdf:about', '')] if st.about else []


def _extra_desc(st):
    return ('rdf:Description', _about(st) + [('xmlns', 'xmp'), ('xmp:CreatorTool', 'GVG gainmap_enc')], [])


def gainmap_xmp(fields, st):
    attrs = _about(st) + [('xmlns', 'hdrgm')]
    kids = []
    for name, val in (list(reversed(fields)) if st.reverse else fields):
        qn = 'hdrgm:' + name
        if isinstance(val, list):
            kids.append((qn, [], [('rdf:Seq', [], [('rdf:li', [], v) for v in val])]))
        elif st.form == 'attr':
            attrs.append((qn, val))
        else:
            kids.append((qn, [], val))
    descs = ([_extra_desc(st)] if st.extra_desc else []) + [('rdf:Description', attrs, kids)]
    return packet(descs, st)


def _li(item, form):
    attrs = [('Item:' + k, v) for k, v in item]
    if form == 'spec':
        return ('rdf:li', [('rdf:parseType', 'Resource')], [('Container:Item', attrs, [])])
    if form == 'elem':
        return ('rdf:li', [('rdf:parseType', 'Resource')],
                [('Container:Item', [('rdf:parseType', 'Resource')], [('Item:' + k, [], v) for k, v in item])])
    return ('rdf:li', [], [('rdf:Description', [], [('Container:Item', [], [('rdf:Description', attrs, [])])])])


def primary_xmp(version, items, st):
    attrs = _about(st)
    if items:
        attrs += [('xmlns', 'Container'), ('xmlns', 'Item')]
    kids = []
    if version is not None:
        attrs.append(('xmlns', 'hdrgm'))
        if st.form == 'attr':
            attrs.append(('hdrgm:Version', version))
        else:
            kids.append(('hdrgm:Version', [], version))
    if items:
        kids.append(('Container:Directory', [], [('rdf:Seq', [], [_li(it, st.dir_form) for it in items])]))
    descs = ([_extra_desc(st)] if st.extra_desc else []) + [('rdf:Description', attrs, kids)]
    return packet(descs, st)


# ================================================================================================ XMP reading

def _q(p, local):
    return '{%s}%s' % (NS[p], local)


_RDF = '{%s}' % NS['rdf']


def _props(el):
    d = {k: v for k, v in el.attrib.items() if not k.startswith(_RDF)}
    for c in el:
        d[c.tag] = _value(c)
    return d


def _value(el):
    if el.get(_RDF + 'parseType') == 'Resource':
        return _props(el)
    kids = list(el)
    if kids:
        k = kids[0]
        if k.tag in (_RDF + 'Seq', _RDF + 'Bag', _RDF + 'Alt'):
            return [_value(li) for li in k if li.tag == _RDF + 'li']
        if k.tag == _RDF + 'Description':
            return _props(k)
        raise ValueError('unexpected element %s' % k.tag)
    attrs = {k: v for k, v in el.attrib.items() if not k.startswith(_RDF)}
    return attrs if attrs else (el.text or '')


def xmp_props(pkt):
    """every rdf:Description's properties, merged: {'{uri}local': text | [values] | {struct}}"""
    root = ET.fromstring(pkt)
    rdf = root if root.tag == _RDF + 'RDF' else root.find(_RDF + 'RDF')
    props = {}
    for d in rdf.findall(_RDF + 'Description'):
        props.update(_props(d))
    return props


def directory_items(props):
    d = props.get(_q('Container', 'Directory'))
    if d is None:
        return None
    pre = '{%s}' % NS['Item']
    return [{k[len(pre):]: v for k, v in li[_q('Container', 'Item')].items() if k.startswith(pre)} for li in d]


# ================================================================================================ JPEG structure

def jpeg_segments(data, start=0):
    """header segments of the JPEG at start ([(marker, position, body)], up to the first SOS), the frame (w, h,
    components) and the position just past its EOI"""
    if data[start:start + 2] != b'\xff\xd8':
        raise ValueError('no SOI at %d' % start)
    p, segs, frame, in_header = start + 2, [], None, True
    while True:
        if p + 1 >= len(data) or data[p] != 0xFF:
            raise ValueError('marker expected at %d' % p)
        m = data[p + 1]
        if m == 0xFF:
            p += 1
            continue
        if m == 0xD9:
            return segs, frame, p + 2
        ln = struct.unpack_from('>H', data, p + 2)[0]
        body = data[p + 4:p + 2 + ln]
        if in_header and m != 0xDA:
            segs.append((m, p, body))
        if m in (0xC0, 0xC1, 0xC2):
            h, w = struct.unpack_from('>HH', body, 1)
            frame = (w, h, body[5])
        p += 2 + ln
        if m == 0xDA:
            in_header = False
            while not (data[p] == 0xFF and data[p + 1] != 0 and not 0xD0 <= data[p + 1] <= 0xD7):
                p += 1
                if p + 1 >= len(data):
                    raise ValueError('scan runs past the end')


def parse_mpf(body):
    """(byte order, {tag: (type, count, raw value)}, [(attributes, size, offset, dep1, dep2)])"""
    t = body[4:]
    order = bytes(t[:2])
    e = {b'II': '<', b'MM': '>'}[order]
    magic, off = struct.unpack_from(e + 'HI', t, 2)
    if magic != 42:
        raise ValueError('MPF magic %d' % magic)
    n = struct.unpack_from(e + 'H', t, off)[0]
    tags = {}
    for i in range(n):
        tag, typ, cnt, raw = struct.unpack_from(e + 'HHI4s', t, off + 2 + 12 * i)
        tags[tag] = (typ, cnt, raw)
    typ, cnt, raw = tags[0xB002]
    p = struct.unpack(e + 'I', raw)[0]
    return order.decode(), tags, [struct.unpack_from(e + 'IIIHH', t, p + 16 * k) for k in range(cnt // 16)]


def mpf_body(order, entries):
    e = '<' if order == 'II' else '>'
    head = order.encode() + struct.pack(e + 'HI', 42, 8)
    ifd = struct.pack(e + 'H', 3)
    ifd += struct.pack(e + 'HHI', 0xB000, 7, 4) + b'0100'
    ifd += struct.pack(e + 'HHII', 0xB001, 4, 1, len(entries))
    ifd += struct.pack(e + 'HHII', 0xB002, 7, 16 * len(entries), 8 + 2 + 3 * 12 + 4)
    ifd += struct.pack(e + 'I', 0)
    ent = b''.join(struct.pack(e + 'IIIHH', a, s, o & 0xFFFFFFFF, 0, 0) for a, s, o in entries)
    return b'MPF\x00' + head + ifd + ent


def strip_app(data):
    """the JPEG without its APP1..APP13 and APP15 segments (Exif, XMP, ICC, MPF...): JFIF and Adobe stay"""
    segs, _, end = jpeg_segments(data)
    out = bytearray(data[:2])
    p = 2
    for m, pos, body in segs:
        if pos > p:
            out += data[p:pos]
        nxt = pos + 4 + len(body)
        if not (0xE1 <= m <= 0xED or m == 0xEF):
            out += data[pos:nxt]
        p = nxt
    out += data[p:end]
    return bytes(out)


# ================================================================================================ pictures

SAMPLINGS = {'444': [(1, 1)] * 3, '420': [(2, 2), (1, 1), (1, 1)], '422': [(2, 1), (1, 1), (1, 1)],
             'grey': [(1, 1)]}


def jpeg_bytes(rgb, w, h, samp, quality, mode='base', restart=0, jfif=True, exif=0):
    fr = je.build_frame(rgb, w, h, samp, quality)
    data, _ = je.encode(fr, je.Opts(sampling=samp, quality=quality, mode=mode, restart=restart, jfif=jfif,
                                    exif=exif))
    return data


def insert_after_app(data, segs):
    """segs inserted after SOI and the APP0/APP1 segments the encoder wrote; returns (bytes, position)"""
    p = 2
    while data[p] == 0xFF and data[p + 1] in (0xE0, 0xE1):
        p += 2 + struct.unpack_from('>H', data, p + 2)[0]
    return data[:p] + segs + data[p:], p


def hsv(h, s, v):
    i = int(h * 6) % 6
    f = h * 6 - math.floor(h * 6)
    p, q, t = v * (1 - s), v * (1 - s * f), v * (1 - s * (1 - f))
    return [(v, t, p), (q, v, p), (p, v, t), (p, q, v), (t, p, v), (v, p, q)][i]


PURE = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255), (0, 0, 0), (255, 255, 0), (0, 255, 255),
        (255, 0, 255)]


def make_scene(w, h, kind, seed):
    """hues: saturated hue sweep across, bright to dark down, a row of pure colours (and black, white) at the top
    and a grey ramp 0..255 at the bottom; mix and smooth: tests\\jpeg_enc.py's synthetic pictures"""
    if kind in ('mix', 'smooth'):
        return je.synth(w, h, seed, kind)
    rng = je.Rng(seed)
    img = bytearray(w * h * 3)
    band = max(3, h // 6)
    top = h - band
    patch = max(3, w // 14)
    phase = rng.unit()
    p = 0
    for y in range(h):
        for x in range(w):
            if y >= top:
                v = int(255 * x / (w - 1) + 0.5)
                c = (v, v, v)
            elif y < patch and x < patch * len(PURE):
                c = PURE[x // patch]
            else:
                val = 1.0 - 0.9 * y / max(1, top - 1)
                sat = 1.0 if ((x // 9) + (y // 7)) % 4 else 0.55
                c = tuple(int(t * 255 + 0.5) for t in hsv((x / w + phase) % 1.0, sat, val))
            img[p:p + 3] = bytes(c)
            p += 3
    return img


def _gain_value(kind, fx, fy, cx, cy, x):
    if kind == 'ramp':
        v = fx
    elif kind == 'radial':
        v = max(0.0, 1.0 - 1.4 * math.hypot(fx - cx, fy - cy))
    elif kind == 'edges':
        v = 0.0 if fx < 1 / 3 else 0.5 if fx < 2 / 3 else 1.0
        if (fx - 0.2) ** 2 + (fy - 0.5) ** 2 < 0.15 ** 2:
            v = 1.0
        if 0.75 <= fx < 0.85:
            v = 0.0
    else:                                       # mixed
        v = 0.15 + 0.6 * fx + 0.1 * fy
        if (fx - cx) ** 2 + (fy - cy) ** 2 < 0.2 ** 2:
            v = 1.0
        if 0.08 <= fx < 0.3 and 0.62 <= fy < 0.92:
            v = 0.0
        if x % 5 == 4 and fy < 0.3:
            v = 1.0 - v
    return min(255, max(0, int(v * 255 + 0.5)))


def gain_rgb(gw, gh, ch, kind, seed):
    """gain map samples as RGB (grey for 1 channel): gradients and hard edges; for 3 channels the pattern turned
    for G and mirrored for B"""
    rng = je.Rng(seed + 7)
    cx, cy = 0.3 + 0.4 * rng.unit(), 0.3 + 0.4 * rng.unit()
    planes = []
    for k in range(ch):
        pl = []
        for y in range(gh):
            for x in range(gw):
                fx, fy = (x + 0.5) / gw, (y + 0.5) / gh
                if k == 1:
                    fx, fy = fy, 1 - fx
                elif k == 2:
                    fx = 1 - fx
                pl.append(_gain_value(kind, fx, fy, cx, cy, x))
        planes.append(pl)
    rgb = bytearray(gw * gh * 3)
    for i in range(gw * gh):
        for c in range(3):
            rgb[3 * i + c] = planes[c if ch == 3 else 0][i]
    return rgb


# ================================================================================================ metadata

FIELD_ORDER = ('Version', 'GainMapMin', 'GainMapMax', 'Gamma', 'OffsetSDR', 'OffsetHDR', 'HDRCapacityMin',
               'HDRCapacityMax', 'BaseRenditionIsHDR')   # the spec example's order
PER_CHANNEL = (('GainMapMin', 'gain_map_min', 0.0), ('GainMapMax', 'gain_map_max', None),
               ('Gamma', 'gamma', 1.0), ('OffsetSDR', 'offset_sdr', 1 / 64), ('OffsetHDR', 'offset_hdr', 1 / 64))
REAL = re.compile(r'[+-]?(\d+(\.\d*)?|\.\d+)\Z')


def _text(v):
    if isinstance(v, str):
        return v
    if isinstance(v, bool):
        return 'True' if v else 'False'
    if isinstance(v, (list, tuple)):
        return [_text(e) for e in v]
    return '%.8g' % v


def M(version='1.0', mn=None, mx=None, gamma=None, osdr=None, ohdr=None, cmin=None, cmax=None, brih=None):
    """the hdrgm fields to write (None: left out), in the spec example's order: [(name, text | [texts])]"""
    vals = dict(Version=version, GainMapMin=mn, GainMapMax=mx, Gamma=gamma, OffsetSDR=osdr, OffsetHDR=ohdr,
                HDRCapacityMin=cmin, HDRCapacityMax=cmax, BaseRenditionIsHDR=brih)
    return [(k, _text(vals[k])) for k in FIELD_ORDER if vals[k] is not None]


def _real(t):
    return float(t) if isinstance(t, str) and REAL.match(t) else None


def intended(fields):
    """the metadata as a correct reader gets it: per-channel lists of 3 (None where missing without a default,
    unparseable, or an array of neither 1 nor 3), defaults filled in"""
    d = dict(fields)
    md = {'version': d.get('Version')}
    for name, key, default in PER_CHANNEL:
        v = d.get(name)
        if v is None:
            md[key] = None if default is None else [default] * 3
        elif isinstance(v, list):
            xs = [_real(t) for t in v]
            md[key] = None if None in xs or len(xs) not in (1, 3) else (xs * 3 if len(xs) == 1 else xs)
        else:
            x = _real(v)
            md[key] = None if x is None else [x] * 3
    for name, key, default in (('HDRCapacityMin', 'hdr_capacity_min', 0.0), ('HDRCapacityMax', 'hdr_capacity_max',
                                                                              None)):
        v = d.get(name)
        md[key] = default if v is None else (_real(v) if not isinstance(v, list) else None)
    v = d.get('BaseRenditionIsHDR')
    md['base_rendition_is_hdr'] = False if v is None else {'True': True, 'False': False}.get(v)
    return md


def problems(md):
    """what makes the metadata invalid (spec: HDR Gain map metadata, Handle invalid metadata)"""
    p = []
    if md['version'] != '1.0':
        p.append('Version missing' if md['version'] is None else 'Version is not 1.0')
    for name, key, _ in PER_CHANNEL:
        if md[key] is None:
            p.append('%s missing or not a Real / array of 1 or 3 Reals' % name)
    if md['gain_map_min'] and md['gain_map_max'] and any(a > b for a, b in zip(md['gain_map_min'],
                                                                              md['gain_map_max'])):
        p.append('GainMapMax < GainMapMin')
    if md['gamma'] and any(g <= 0 for g in md['gamma']):
        p.append('Gamma <= 0')
    for key in ('offset_sdr', 'offset_hdr'):
        if md[key] and any(o < 0 for o in md[key]):
            p.append('%s < 0' % key)
    if md['hdr_capacity_min'] is None:
        p.append('HDRCapacityMin not a Real')
    elif md['hdr_capacity_min'] < 0:
        p.append('HDRCapacityMin < 0')
    if md['hdr_capacity_max'] is None:
        p.append('HDRCapacityMax missing or not a Real')
    elif md['hdr_capacity_min'] is not None and md['hdr_capacity_max'] <= md['hdr_capacity_min']:
        p.append('HDRCapacityMax <= HDRCapacityMin')
    if md['base_rendition_is_hdr'] is None:
        p.append('BaseRenditionIsHDR not a Boolean')
    return p


# ================================================================================================ the cases

def C(name, **kw):
    c = dict(name=name, w=128, h=96, profile='srgb', scene='hues', base_samp='444', base_q=95, base_mode='base',
             base_restart=0, jfif=True, exif=0, gw=32, gh=24, gch=1, gpat='mixed', gm_samp='444', gm_q=95,
             gm_mode='base', gm_restart=0, gm_icc=False, gm_exif=0, meta=M(mx=2, cmax=2), gst=S(), pst=S(),
             locate='directory', mpf='II', seg_order=('xmp', 'icc', 'mpf'), pad_primary=0, pad_gm=0,
             pad_fill='zero', gap=0, trailing=0, items=None, primary_version='1.0', special=None, valid=True,
             why=None, note=None, features=[])
    for k in kw:
        if k not in c:
            raise TypeError('unknown case option ' + k)
    c.update(kw)
    return c


NOTE_MINPOS = ('GainMapMin > 0: the metadata table only asks for GainMapMin <= GainMapMax, the encode section puts '
               'min content boost in (0, 1]; reckoned as valid, the SDR picture accepted as the other reading')
NOTE_BRIH = ('BaseRenditionIsHDR True: the metadata table says it must be False, the display section gives '
             'weight = 1 - clamp(...); reckoned with the display section, the base as it is (invalid) accepted '
             'as the other reading')
NOTE_OFFSETS = ('OffsetSDR != OffsetHDR: at weight 0 the formula gives SDR + OffsetSDR - OffsetHDR, not SDR; '
                'the SDR picture is accepted there as the other reading')


def all_cases():
    L = []
    a = L.append
    # ---- sizes and ratios
    a(C('basic_quarter', features=['only the required fields: defaults omitted']))
    a(C('spec_example_p3', w=96, h=64, profile='p3', scene='smooth', gw=24, gh=16,
        meta=M(mn='-0.57609993', mx='4.7090998', gamma='1', osdr='0.015625', ohdr='0.015625', cmin='0',
               cmax='4.7090998', brih='False'), features=["every field given: the spec example's values"]))
    a(C('full_size_map', w=64, h=48, scene='mix', gw=64, gh=48, gpat='edges', meta=M(mn=0, mx=3, cmax=3)))
    a(C('half_map_3ch', gw=64, gh=48, gch=3, gpat='ramp', meta=M(mx=2.5, cmax=2.5),
        features=['3-channel map, scalar metadata']))
    a(C('perchannel_3ch_p3', w=160, h=120, profile='p3', gw=40, gh=30, gch=3,
        meta=M(mn=[0, -0.5, -0.25], mx=[2, 3, 1.5], gamma=[1, 2.2, 0.5], osdr=[0.015625, 0, 0.03],
               ohdr=[0.015625, 0.01, 0], cmin=0, cmax=3), gst=S(form='elem'), note=NOTE_OFFSETS,
        features=['3-channel map, 3-value metadata']))
    a(C('odd_ratio_13x11', w=64, h=48, gw=13, gh=11, gpat='edges'))
    a(C('odd_base_77x53_p3', w=77, h=53, profile='p3', base_samp='420', gw=20, gh=14, gch=3, gpat='edges',
        meta=M(mn=-0.3, mx=1.8, cmax=1.8)))
    a(C('odd_base_101x67_full', w=101, h=67, scene='smooth', gw=101, gh=67, gpat='radial', base_restart=3,
        meta=M(mx=2.2, cmax=2.2)))
    a(C('tiny_map_3x2', w=96, h=64, gw=3, gh=2, gpat='ramp', meta=M(mx=1.5, cmax=1.5)))
    a(C('odd_base_131x97_map_33x25', w=131, h=97, scene='mix', gw=33, gh=25, gch=3, gm_samp='422',
        meta=M(mn=-0.2, mx=2.6, cmax=2.6), features=['3-channel map 4:2:2']))
    # ---- metadata values
    a(C('gamma_0_5', w=96, h=72, gw=24, gh=18, gpat='ramp', meta=M(mx=3, gamma=0.5, cmax=3)))
    a(C('gamma_2_2_p3', profile='p3', gpat='ramp', meta=M(mx=2, gamma=2.2, cmax=2)))
    a(C('min_negative', meta=M(mn=-1, mx=2, cmax=2), features=['attenuation: near-black HDR below 0']))
    a(C('min_positive', meta=M(mn=0.5, mx=2.5, cmin=0.5, cmax=2.5), note=NOTE_MINPOS))
    a(C('max_6', gpat='radial', meta=M(mx=6, cmax=6)))
    a(C('capmax_below_max', meta=M(mx=3, cmax=2), features=['boost beyond the headroom']))
    a(C('capmax_above_max', gch=3, meta=M(mx=2, cmax=4)))
    a(C('capmin_positive', gpat='ramp', meta=M(mx=3, cmin=1, cmax=3)))
    a(C('capmin_fraction_p3', profile='p3', gch=3, meta=M(mn=-0.5, mx=2.5, cmin=0.5, cmax=2.5)))
    a(C('offsets_zero', meta=M(mx=2, osdr=0, ohdr=0, cmax=2)))
    a(C('offsets_unequal', meta=M(mx=2, osdr=0.03, ohdr=0.01, cmax=2), note=NOTE_OFFSETS))
    a(C('offsets_perchannel_1ch', meta=M(mx=2, osdr=[0.01, 0.02, 0.04], ohdr=[0.04, 0.02, 0.01], cmax=2),
        note=NOTE_OFFSETS, features=['1-channel map, 3-value offsets']))
    a(C('meta3_on_1ch_map', profile='p3', meta=M(mn=[0, -0.25, 0], mx=[1.5, 2, 2.5], gamma=[1, 0.5, 2.2],
                                                  cmax=2.5), features=['1-channel map, 3-value metadata']))
    a(C('seq_single_item', gch=3, meta=M(mn=[-0.5], mx=[2], gamma=[1.5], cmax=2),
        features=['arrays of one rdf:li']))
    a(C('brih_true', meta=M(mn=-2, mx=0, cmax=2, brih=True), note=NOTE_BRIH))
    a(C('brih_true_p3_3ch', profile='p3', gch=3, meta=M(mn=[-1.5, -1, -2], mx=0, cmin=0, cmax=1.5, brih='True'),
        note=NOTE_BRIH))
    # ---- XMP spelling
    a(C('xmp_elements', meta=M(mn=0, mx=2, gamma=1, cmax=2), gst=S(form='elem'),
        pst=S(form='elem', dir_form='elem')))
    a(C('xmp_prefixes', gch=3, meta=M(mn=[0, 0, -0.5], mx=[2, 2.5, 2], cmax=2.5),
        gst=S(prefix={'hdrgm': 'hg'}), pst=S(prefix={'hdrgm': 'hg', 'Container': 'c', 'Item': 'i'})))
    a(C('xmp_prefixes_rdf', profile='p3', gst=S(prefix={'rdf': 'r', 'x': 'xm', 'hdrgm': 'g'}, form='elem'),
        pst=S(prefix={'rdf': 'R', 'x': 'm', 'hdrgm': 'gm', 'Container': 'dir', 'Item': 'it'})))
    a(C('xmp_ns_on_root', meta=M(mn=-0.25, mx=2, cmax=2), gst=S(ns_where='xmpmeta'), pst=S(ns_where='rdf')))
    a(C('xmp_compact_no_xpacket', gst=S(ws='compact', xpacket=False), pst=S(ws='compact', xpacket=False)))
    a(C('xmp_wild_whitespace', gch=3, meta=M(mn=[0, -0.5, 0], mx=[2, 2, 3], gamma=0.8, cmax=3),
        gst=S(ws='wild', quote="'", reverse=True), pst=S(ws='wild', quote="'", dir_form='elem')))
    a(C('xmp_description_structs', meta=M(mx=2.5, osdr=0.02, ohdr=0.02, cmax=2.5),
        gst=S(about=False, extra_desc=True), pst=S(dir_form='desc', extra_desc=True, about=False, ws='crlf')))
    # ---- structure
    a(C('padding_primary', pad_primary=37))
    a(C('padding_gainmap', pad_gm=64, profile='p3'))
    a(C('padding_both_soi_like', pad_primary=100, pad_gm=20, pad_fill='junk',
        features=['padding bytes FF D8 FF D9 ... (a fake JPEG)']))
    a(C('trailing_bytes', trailing=200, features=['200 bytes after the gain map, not declared']))
    a(C('restart_markers', w=96, h=80, base_restart=2, gm_restart=1, gch=3, meta=M(mx=2, cmax=2)))
    a(C('progressive', base_mode='prog', gm_mode='prog', scene='mix'))
    a(C('progressive_p3_420', profile='p3', base_mode='prog', base_samp='420', gch=3, gm_mode='prog',
        gm_samp='420', meta=M(mn=-0.5, mx=2, cmax=2)))
    a(C('mpf_only_le', locate='mpf', features=['no directory: MPF only']))
    a(C('mpf_only_be_gap', locate='mpf', mpf='MM', gap=45, profile='p3',
        features=['no directory: MPF only', '45 bytes between the primary and the gain map']))
    a(C('exif_first_mpf_be', exif=1, mpf='MM', features=['Exif before the XMP']))
    a(C('gainmap_icc_exif', gm_icc=True, gm_exif=6,
        features=["gain map has a P3 ICC profile and Exif orientation 6: both ignored"]))
    a(C('items_label_length', jfif=False, seg_order=('xmp', 'mpf', 'icc'),
        items=[[('Mime', 'image/jpeg'), ('Semantic', 'Primary'), ('Label', 'Base'), ('Length', '{PLEN}')],
               [('Length', '{GLEN}'), ('Label', 'Gain map'), ('Mime', 'image/jpeg'), ('Semantic', 'GainMap')]],
        features=['Item:Label, the primary with Item:Length, attributes reordered', 'no JFIF',
                  'MPF before ICC']))
    # ---- invalid: the gain map ignored, the SDR picture shown
    def bad(name, why, **kw):
        a(C(name, valid=False, why=why, **kw))
    bad('bad_missing_gainmapmax', 'GainMapMax missing (required)', meta=M(mn=-1, cmax=2))
    bad('bad_missing_capmax', 'HDRCapacityMax missing (required)', meta=M(mx=2), profile='p3')
    bad('bad_missing_version', 'hdrgm:Version missing from the gain map XMP (required)',
        meta=M(version=None, mx=2, cmax=2))
    bad('bad_primary_no_version', 'the primary XMP has no hdrgm:Version (GContainer details: the packet shall '
        'define hdrgm:Version="1.0"; Signal of the format)', primary_version=None,
        note='the gain map XMP is complete, so a reader that finds it through the directory or MPF alone could '
             'apply it; reckoned as not an Ultra HDR file')
    bad('bad_primary_version_1_1', 'the primary XMP has hdrgm:Version="1.1" (Signal of the format and GContainer '
        'details ask for "1.0"; the gain map XMP says "1.0")', primary_version='1.1',
        note='only the primary says 1.1; a reader that checks just the gain map XMP would apply it; reckoned as '
             'not an Ultra HDR file')
    bad('bad_version_2', 'Version is "2.0" in both XMPs (this format is version "1.0")', primary_version='2.0',
        meta=M(version='2.0', mx=2, cmax=2), profile='p3')
    bad('bad_max_below_min', 'GainMapMax < GainMapMin', meta=M(mn=1, mx=0.5, cmax=1))
    bad('bad_max_below_min_channel', 'GainMapMax < GainMapMin in G', gch=3,
        meta=M(mn=[0, 0, 0], mx=[2, -0.5, 2], cmax=2))
    bad('bad_gamma_zero', 'Gamma 0 (must be > 0)', meta=M(mx=2, gamma=0, cmax=2), profile='p3')
    bad('bad_gamma_negative_channel', 'Gamma -1 in G', gch=3, meta=M(mx=2, gamma=[1, -1, 1], cmax=2))
    bad('bad_capmax_equal_capmin', 'HDRCapacityMax = HDRCapacityMin (must be greater)',
        meta=M(mx=2, cmin=1, cmax=1))
    bad('bad_capmax_below_capmin', 'HDRCapacityMax < HDRCapacityMin', meta=M(mx=2, cmin=2, cmax=1), profile='p3')
    bad('bad_capmin_negative', 'HDRCapacityMin < 0', meta=M(mx=2, cmin=-0.5, cmax=2))
    bad('bad_offset_sdr_negative', 'OffsetSDR < 0', meta=M(mx=2, osdr=-0.01, cmax=2))
    bad('bad_offset_hdr_negative_channel', 'OffsetHDR < 0 in G', gch=3,
        meta=M(mx=2, ohdr=[0.015625, -0.001, 0.015625], cmax=2), profile='p3')
    bad('bad_unparseable_max', 'GainMapMax "high" is not a Real', meta=M(mx='high', cmax=2))
    bad('bad_array_two_items', 'GainMapMax an array of 2 (1 or 3 allowed)', meta=M(mx=['2', '2.5'], cmax=2.5))
    bad('bad_boolean', 'BaseRenditionIsHDR "Maybe" is not a Boolean', meta=M(mx=2, cmax=2, brih='Maybe'))
    bad('bad_length_past_end', "the directory's Item:Length (and the MPF size) run past the end of the file",
        special='length_past_end')
    bad('bad_no_gainmap', 'hdrgm:Version and a directory with only the Primary item: no gain map at all, no MPF',
        special='no_gainmap', profile='p3')
    bad('bad_gainmap_not_jpeg', 'the GainMap item (directory and MPF agree) is not a JPEG', special='gm_garbage')
    return L


def _fill(n, kind):
    if not n:
        return b''
    pat = {'zero': b'\x00', 'junk': b'\xff\xd8\xff\xd9\x00GVG padding\x00',
           'trail': b'GVG trailing bytes, not declared anywhere. '}[kind]
    return (pat * (n // len(pat) + 1))[:n]


def headrooms_for(md, valid):
    hs = list(HEADROOMS)
    if valid:
        for e in (md['hdr_capacity_min'], md['hdr_capacity_max']):
            if e > 0:
                v = float('%.17g' % 2.0 ** e)
                if all(abs(v - h) > 1e-9 for h in hs):
                    hs.append(v)
    return sorted(hs)


def build_case(c, idx):
    seed = 1000 + 17 * idx
    W, H = c['w'], c['h']
    base = jpeg_bytes(make_scene(W, H, c['scene'], seed), W, H, SAMPLINGS[c['base_samp']], c['base_q'],
                      c['base_mode'], c['base_restart'], c['jfif'], c['exif'])
    fields = c['meta']
    md = intended(fields)
    special = c['special']
    gm = None
    if special != 'no_gainmap':
        gw, gh, ch = c['gw'], c['gh'], c['gch']
        samp = SAMPLINGS['grey'] if ch == 1 else SAMPLINGS[c['gm_samp']]
        g = jpeg_bytes(gain_rgb(gw, gh, ch, c['gpat'], seed), gw, gh, samp, c['gm_q'], c['gm_mode'],
                       c['gm_restart'], True, c['gm_exif'])
        segs = je.segment(0xE1, XMP_ID + gainmap_xmp(fields, c['gst']))
        if c['gm_icc']:
            segs += je.segment(0xE2, b'ICC_PROFILE\x00\x01\x01' + icc_profile('p3'))
        gm, _ = insert_after_app(g, segs)
        if special == 'gm_garbage':
            gm = _fill(1500, 'trail')
    glen = len(gm) if gm else 0
    glen_declared = glen + 4096 if special == 'length_past_end' else glen
    pad1, pad2 = c['pad_primary'], c['pad_gm']
    if c['items']:
        items = [list(it) for it in c['items']]
    else:
        items = [[('Semantic', 'Primary'), ('Mime', 'image/jpeg')]]
        if gm is not None:
            items.append([('Semantic', 'GainMap'), ('Mime', 'image/jpeg'), ('Length', '{GLEN}')])
    if pad1:
        items[0].append(('Padding', str(pad1)))
    if pad2:
        items[1].append(('Padding', str(pad2)))
    profile = je.segment(0xE2, b'ICC_PROFILE\x00\x01\x01' + icc_profile(c['profile']))

    def primary(plen, mpf):
        its = None
        if c['locate'] == 'directory':
            its = [[(k, v.replace('{PLEN}', str(plen)).replace('{GLEN}', str(glen_declared))) for k, v in it]
                   for it in items]
        segs = {'xmp': je.segment(0xE1, XMP_ID + primary_xmp(c['primary_version'], its, c['pst'])),
                'icc': profile, 'mpf': je.segment(0xE2, mpf) if mpf else b''}
        order = [segs[k] for k in c['seg_order']]
        out, pos = insert_after_app(base, b''.join(order))
        mpf_pos = pos + sum(len(segs[k]) for k in c['seg_order'][:c['seg_order'].index('mpf')])
        return out, mpf_pos

    plen = mpf_pos = 0
    for _ in range(8):
        gm_off = plen + pad1 + c['gap']
        mpf = None
        if gm is not None:
            mpf = mpf_body(c['mpf'], [(0x20030000, plen, 0), (0, glen_declared, gm_off - (mpf_pos + 8))])
        out, new_pos = primary(plen, mpf)
        if len(out) == plen and new_pos == mpf_pos:
            break
        plen, mpf_pos = len(out), new_pos
    else:
        raise RuntimeError('%s: layout did not settle' % c['name'])
    data = out
    if gm is not None:
        data += _fill(pad1, c['pad_fill']) + bytes(c['gap']) + gm + _fill(pad2, c['pad_fill'])
    data += _fill(c['trailing'], 'trail')

    feats = []
    if gm is not None:
        feats.append('%s map %dx%d of %dx%d' % ('1-channel' if c['gch'] == 1 else '3-channel', c['gw'], c['gh'],
                                                W, H))
    feats.append('%s base' % ('Display P3' if c['profile'] == 'p3' else 'sRGB'))
    if c['base_mode'] == 'prog':
        feats.append('progressive primary')
    if c['gm_mode'] == 'prog' and gm is not None:
        feats.append('progressive gain map')
    if c['base_restart'] or c['gm_restart']:
        feats.append('restart markers (primary %d, gain map %d MCUs)' % (c['base_restart'], c['gm_restart']))
    if c['base_samp'] != '444':
        feats.append('primary %s' % c['base_samp'])
    if pad1:
        feats.append('Item:Padding %d on the primary' % pad1)
    if pad2:
        feats.append('Item:Padding %d on the gain map' % pad2)
    if c['mpf'] != 'II':
        feats.append('MPF big-endian')
    feats += c['pst'].features('primary') + c['gst'].features('gain map') + list(c['features'])
    rec = {
        'file': '%02d_%s.jpg' % (idx + 1, c['name']),
        'width': W, 'height': H, 'profile': c['profile'],
        'gain_map_width': c['gw'] if gm is not None else None,
        'gain_map_height': c['gh'] if gm is not None else None,
        'gain_map_channels': c['gch'] if gm is not None else None,
        'gain_map_offset': gm_off if gm is not None else None,
        'gain_map_length': glen if gm is not None else None,
        'declared_length': glen_declared if gm is not None else None,
        'primary_length': plen,
        'metadata': {k: md[k] for k in ('gain_map_min', 'gain_map_max', 'gamma', 'offset_sdr', 'offset_hdr',
                                        'hdr_capacity_min', 'hdr_capacity_max', 'base_rendition_is_hdr')},
        'valid': c['valid'], 'why': c['why'], 'note': c['note'], 'locate': c['locate'],
        'mpf': {'present': gm is not None, 'byte_order': c['mpf'] if gm is not None else None},
        'xmp_fields': [[k, v] for k, v in fields] if special != 'no_gainmap' else None,
        'primary_version': c['primary_version'],
        'special': special,
        'headrooms': headrooms_for(md, c['valid']),
        'features': feats,
    }
    # self-consistency of the intent
    probs = problems(md)
    if c['valid']:
        if probs or c['primary_version'] != '1.0' or special:
            raise RuntimeError('%s meant valid, but: %s' % (c['name'], probs or special))
    elif not probs and not special and c['primary_version'] == '1.0':
        raise RuntimeError('%s meant invalid, but its metadata is fine' % c['name'])
    return data, rec


# ================================================================================================ reading back

def inspect(data, rec):
    """the file read back with this file's own parsers, compared with its record: a list of problems"""
    bad = []
    segs, frame, plen = jpeg_segments(data)
    if plen != rec['primary_length']:
        bad.append('primary length %d, recorded %d' % (plen, rec['primary_length']))
    if frame[:2] != (rec['width'], rec['height']):
        bad.append('primary frame %dx%d' % frame[:2])
    xmps = [b for m, p, b in segs if m == 0xE1 and bytes(b[:len(XMP_ID)]) == XMP_ID]
    iccs = [b for m, p, b in segs if m == 0xE2 and bytes(b[:12]) == b'ICC_PROFILE\x00']
    mpfs = [(p, b) for m, p, b in segs if m == 0xE2 and bytes(b[:4]) == b'MPF\x00']
    if len(iccs) != 1 or bytes(iccs[0][14:]) != icc_profile(rec['profile']):
        bad.append('ICC profile not the %s one' % rec['profile'])
    if len(xmps) != 1:
        return bad + ['%d XMP packets in the primary' % len(xmps)]
    props = xmp_props(bytes(xmps[0][len(XMP_ID):]))
    if props.get(_q('hdrgm', 'Version')) != rec['primary_version']:
        bad.append('primary hdrgm:Version %r' % props.get(_q('hdrgm', 'Version')))
    items = directory_items(props)
    off, ln = rec['gain_map_offset'], rec['gain_map_length']
    if rec['locate'] == 'directory':
        if not items or items[0].get('Semantic') != 'Primary':
            bad.append('directory has no Primary item first')
        else:
            pos, found = plen + int(items[0].get('Padding', '0')), None
            for it in items[1:]:
                if it.get('Semantic') == 'GainMap':
                    found = (pos, int(it['Length']))
                    break
                pos += int(it['Length']) + int(it.get('Padding', '0'))
            if 'Length' in items[0] and int(items[0]['Length']) != plen:
                bad.append('primary Item:Length %s, primary is %d' % (items[0]['Length'], plen))
            if (found is None) != (off is None):
                bad.append('directory gain map %r' % (found,))
            elif found and found != (off, rec['declared_length']):
                bad.append('directory says %r, recorded %r' % (found, (off, rec['declared_length'])))
            if found and items[-1].get('Padding') and found[0] + found[1] + int(items[-1]['Padding']) != len(data):
                bad.append("the last item's padding doesn't reach the end of the file")
    elif items is not None:
        bad.append('a directory in an MPF-only file')
    if rec['mpf']['present']:
        if len(mpfs) != 1:
            bad.append('%d MPF segments' % len(mpfs))
        else:
            mp_pos, body = mpfs[0]
            order, tags, ents = parse_mpf(bytes(body))
            if order != rec['mpf']['byte_order'] or tags[0xB000][2] != b'0100' or len(ents) != 2:
                bad.append('MPF header')
            elif ents[0][:3] != (0x20030000, plen, 0) or ents[1][:3] != (0, rec['declared_length'],
                                                                         off - (mp_pos + 8)):
                bad.append('MPF entries %r' % ents)
    elif mpfs:
        bad.append('an MPF segment where none was meant')
    if off is not None and rec['special'] != 'gm_garbage':
        gsegs, gframe, gend = jpeg_segments(data, off)
        if gend - off != ln:
            bad.append('gain map JPEG is %d bytes, recorded %d' % (gend - off, ln))
        if gframe != (rec['gain_map_width'], rec['gain_map_height'], rec['gain_map_channels']):
            bad.append('gain map frame %r' % (gframe,))
        gx = [b for m, p, b in gsegs if m == 0xE1 and bytes(b[:len(XMP_ID)]) == XMP_ID]
        gp = xmp_props(bytes(gx[0][len(XMP_ID):])) if len(gx) == 1 else {}
        pre = '{%s}' % NS['hdrgm']
        got = {k[len(pre):]: v for k, v in gp.items() if k.startswith(pre)}
        want = {k: v for k, v in rec['xmp_fields']}
        if got != want:
            bad.append('gain map XMP reads %r, written %r' % (got, want))
    return bad


# ================================================================================================ suite

def cmd_suite(a):
    out = a.outdir
    os.makedirs(out, exist_ok=True)
    for f in os.listdir(out):
        if f.endswith('.jpg') or f == 'cases.json':
            os.remove(os.path.join(out, f))
    recs = []
    for i, c in enumerate(all_cases()):
        data, rec = build_case(c, i)
        bad = inspect(data, rec)
        if bad:
            raise RuntimeError('%s: %s' % (rec['file'], '; '.join(bad)))
        with open(os.path.join(out, rec['file']), 'wb') as fh:
            fh.write(data)
        recs.append(rec)
    with open(os.path.join(out, 'cases.json'), 'w') as fh:
        json.dump(recs, fh, indent=1)
    nv = sum(r['valid'] for r in recs)
    print('%d files in %s (%d valid, %d invalid; %d located through MPF only), listed in cases.json; all read '
          'back as written' % (len(recs), out, nv, len(recs) - nv, sum(r['locate'] == 'mpf' for r in recs)))


# ================================================================================================ check

def mingw_bin():
    """When gcc isn't on PATH: MinGW's bin folder where winget puts WinLibs (docs/building.md), if it's there."""
    if shutil.which('gcc'):
        return None
    found = sorted(glob.glob(os.path.join(os.environ.get('LOCALAPPDATA', ''), 'Microsoft', 'WinGet', 'Packages',
                                          'BrechtSanders.WinLibs*', 'mingw64', 'bin')))
    return found[-1] if found else None


def ensure_gvg():
    if os.path.exists(GVG):
        return True
    env = dict(os.environ)
    if mingw_bin():
        env['PATH'] = mingw_bin() + os.pathsep + env.get('PATH', '')
    print('building gvg.exe ...')
    subprocess.run(['cmd', '/c', os.path.join(ROOT, 'build.bat')], cwd=ROOT, env=env)
    return os.path.exists(GVG)


def gvg_decode(src, out, *extra):
    if os.path.exists(out):
        os.remove(out)
    try:
        subprocess.run([GVG, '--decode', src, out] + list(extra), capture_output=True, timeout=120)
    except subprocess.TimeoutExpired:
        return None
    if not os.path.exists(out):
        return None
    with open(out, 'rb') as fh:
        d = fh.read()
    if len(d) < 12:
        return None
    w, h, depth = struct.unpack_from('<IIi', d)
    n = w * h * 4
    if depth == -16 and len(d) >= 12 + 2 * n:
        return w, h, depth, struct.unpack_from('<%de' % n, d, 12)
    if depth == 8 and len(d) >= 12 + n:
        return w, h, depth, d[12:12 + n]
    return w, h, depth, None


def axis(n, m):
    res = []
    for x in range(n):
        g = min(max((x + 0.5) * m / n - 0.5, 0.0), m - 1.0)
        x0 = int(math.floor(g))
        res.append((x0, min(x0 + 1, m - 1), g - x0))
    return res


def log_boosts(rec, gpx):
    """per base pixel, per channel: log_boost (spec: Display), from the decoded gain map samples"""
    W, H, gw, gh, ch = (rec['width'], rec['height'], rec['gain_map_width'], rec['gain_map_height'],
                        rec['gain_map_channels'])
    md = rec['metadata']
    mn, mx, gam = md['gain_map_min'], md['gain_map_max'], md['gamma']
    planes = [[gpx[4 * i + (c if ch == 3 else 0)] / 255.0 for i in range(gw * gh)] for c in range(3)]
    ax, ay = axis(W, gw), axis(H, gh)
    out = []
    for y in range(H):
        y0, y1, fy = ay[y]
        for x in range(W):
            x0, x1, fx = ax[x]
            lb = []
            for c in range(3):
                p = planes[c]
                r = ((p[y0 * gw + x0] * (1 - fx) + p[y0 * gw + x1] * fx) * (1 - fy) +
                     (p[y1 * gw + x0] * (1 - fx) + p[y1 * gw + x1] * fx) * fy)
                lr = r ** (1.0 / gam[c])
                lb.append(mn[c] * (1 - lr) + mx[c] * lr)
            out.append(lb)
    return out


def weight_of(md, H):
    w = (math.log2(H) - md['hdr_capacity_min']) / (md['hdr_capacity_max'] - md['hdr_capacity_min'])
    w = min(max(w, 0.0), 1.0)
    return 1.0 - w if md['base_rendition_is_hdr'] else w


def hdr_base(sdr, lbs, md, weight):
    """HDR = (SDR + offset_sdr) * exp2(log_boost * weight) - offset_hdr, per channel, in the base's primaries"""
    os_, oh = md['offset_sdr'], md['offset_hdr']
    return [[(s[c] + os_[c]) * 2.0 ** (lb[c] * weight) - oh[c] for c in range(3)] for s, lb in zip(sdr, lbs)]


def to_709(vals, M, clamp=False):
    if clamp:
        return [mvec(M, [t if t > 0 else 0.0 for t in v]) for v in vals]
    return [mvec(M, v) for v in vals]


def pixel_errors(out, exp):
    """per pixel the largest channel error in units of the tolerance (<= 1 passes); INF for a bad alpha, a NaN,
    or an 8-bit value where the expected one is outside 0..1"""
    px, depth = out[3], out[2]
    errs = []
    if depth == -16:
        for i, e in enumerate(exp):
            worst = 0.0
            for c in range(3):
                g = linear_of(px[4 * i + c])
                d = abs(g - e[c]) / max(TOL_REL * abs(e[c]), TOL_ABS)
                if not d <= worst:
                    worst = d if d == d else INF
            if not abs(px[4 * i + 3] - 1.0) <= 0.002:
                worst = INF
            errs.append(worst)
    else:
        for i, e in enumerate(exp):
            worst = 0.0
            for c in range(3):
                if e[c] < -TOL_ABS or e[c] > 1.0 + TOL_REL:
                    worst = INF
                    break
                code = srgb_oetf(min(max(e[c], 0.0), 1.0)) * 255.0
                worst = max(worst, abs(px[4 * i + c] - code) / 0.75)
            if px[4 * i + 3] != 255:
                worst = INF
            errs.append(worst)
    return errs


def describe(out, exp, i, W):
    px, depth = out[3], out[2]
    worst, txt = -1, ''
    for c in range(3):
        g = linear_of(px[4 * i + c]) if depth == -16 else EOTF8[px[4 * i + c]]
        d = abs(g - exp[i][c])
        if d > worst:
            worst = d
            txt = '(%d,%d) %s got %.5f want %.5f' % (i % W, i // W, 'RGB'[c], g, exp[i][c])
    if depth == -16 and not abs(px[4 * i + 3] - 1.0) <= 0.002:
        txt += ', alpha %.4f' % px[4 * i + 3]
    elif depth == 8 and px[4 * i + 3] != 255:
        txt += ', alpha %d' % px[4 * i + 3]
    return txt


def other_reading(rec, weight):
    md = rec['metadata']
    if md['base_rendition_is_hdr']:
        return 'sdr_brih'
    if any(v > 0 for v in md['gain_map_min']):
        return 'sdr_minpos'
    if weight == 0 and md['offset_sdr'] != md['offset_hdr']:
        return 'sdr_weight0'
    return None


def cmd_check(a):
    outdir = a.outdir
    with open(os.path.join(outdir, 'cases.json')) as fh:
        recs = json.load(fh)
    if a.only:
        recs = [r for r in recs if a.only in r['file']]
    if not ensure_gvg():
        print('FAIL no build\\gvg.exe, and building it failed')
        return 1
    tmp = tempfile.mkdtemp(prefix='gvg_gainmap_')
    tout = os.path.join(tmp, 'out.bin')
    fails = []
    checks = passed = 0
    files_ok = 0
    readings = {}
    hdr_files, hdr_px, hdr_max, view_hdr_px = set(), 0, 0.0, 0
    sanity = [0, 0]                    # (file, H) checks at weight 0 with equal offsets, and how many passed

    def fail(msg):
        fails.append(msg)
        print('FAIL ' + msg)

    for rec in recs:
        name = rec['file']
        path = os.path.join(outdir, name)
        with open(path, 'rb') as fh:
            data = fh.read()
        try:
            for p in inspect(data, rec):
                fail('%s: suite: %s' % (name, p))
        except (ValueError, KeyError, IndexError, TypeError, struct.error, ET.ParseError) as ex:
            fail('%s: suite: the file is not as cases.json says (%s)' % (name, ex))
        W, H = rec['width'], rec['height']
        base = gvg_decode(path, tout)
        if base is None or base[3] is None or base[:3] != (W, H, 8):
            fail('%s: gvg --decode gave %s' % (name, 'nothing' if base is None else '%dx%d depth %d' % base[:3]))
            continue
        bpx = base[3]
        sdr = [(EOTF8[bpx[4 * i]], EOTF8[bpx[4 * i + 1]], EOTF8[bpx[4 * i + 2]]) for i in range(W * H)]
        M = TO_709[rec['profile']]
        sdr709 = [mvec(M, s) for s in sdr]
        md = rec['metadata']
        lbs = None
        if rec['valid']:
            gpath = os.path.join(tmp, 'gainmap.jpg')
            try:
                cut = strip_app(data[rec['gain_map_offset']:rec['gain_map_offset'] + rec['gain_map_length']])
            except (ValueError, IndexError, struct.error) as ex:
                fail('%s: no gain map JPEG at the recorded offset (%s)' % (name, ex))
                continue
            with open(gpath, 'wb') as fh:
                fh.write(cut)
            g = gvg_decode(gpath, tout)
            gw, gh = rec['gain_map_width'], rec['gain_map_height']
            if g is None or g[3] is None or g[:3] != (gw, gh, 8):
                fail('%s: the gain map cut out: gvg --decode gave %s' %
                     (name, 'nothing' if g is None else '%dx%d depth %d' % g[:3]))
                continue
            lbs = log_boosts(rec, g[3])
        file_ok = True
        for Hr in rec['headrooms']:
            harg = '%.17g' % Hr
            checks += 1
            out = gvg_decode(path, tout, '--wide', harg)
            if out is None or out[3] is None or out[:2] != (W, H) or out[2] not in (8, -16):
                fail('%s H=%s: gvg --decode --wide gave %s' %
                     (name, harg, 'nothing' if out is None else '%dx%d depth %d' % out[:3]))
                file_ok = False
                continue
            if rec['valid']:
                weight = weight_of(md, Hr)
                hb = hdr_base(sdr, lbs, md, weight)
                exp = to_709(hb, M)
                neg = any(min(v) < -TOL_ABS for v in hb)
                alt0 = to_709(hb, M, clamp=True) if neg else None
                # above SDR white in the base's own primaries: the boost, not P3 colours outside BT.709
                above = [i for i, v in enumerate(hb) if max(v) > 1.0 + 1e-9]
                if above:
                    hdr_files.add(name)
                    hdr_px += len(above)
                    hdr_max = max(hdr_max, max(max(hb[i]) for i in above))
                tag = 'H=%s (weight %.4f)' % (harg, weight)
                is_sdr = weight == 0 and md['offset_sdr'] == md['offset_hdr']
            else:
                weight, exp, alt0, above = None, sdr709, None, []
                tag = 'H=%s (invalid: SDR)' % harg
                is_sdr = True
            sanity[0] += is_sdr
            if out[2] == -16:
                Mi = FROM_709[rec['profile']]
                view_hdr_px += sum(1 for i in range(W * H) if max(mvec(Mi, [linear_of(out[3][4 * i + c])
                                                                            for c in range(3)])) > 1.0 + 1e-3)
            errs = pixel_errors(out, exp)
            used0 = 0
            if alt0 is not None:
                e0 = pixel_errors(out, alt0)
                used0 = sum(1 for x, y in zip(errs, e0) if x > 1 >= y)
                errs = [min(x, y) for x, y in zip(errs, e0)]
            nbad = sum(1 for e in errs if e > 1)
            if nbad == 0:
                passed += 1
                if used0:
                    readings['clamp0'] = readings.get('clamp0', 0) + 1
                sanity[1] += is_sdr
                continue
            alt = other_reading(rec, weight) if rec['valid'] else None
            es = pixel_errors(out, sdr709) if (alt or rec['valid']) else None
            if alt and all(e <= 1 for e in es):
                passed += 1
                readings[alt] = readings.get(alt, 0) + 1
                print('note %s %s: matches the other reading (%s)' % (name, tag, alt))
                continue
            file_ok = False
            i = max(range(len(errs)), key=lambda k: errs[k])
            extra = []
            if out[2] == 8:
                extra.append('8-bit output')
            if rec['valid'] and all(e <= 1 for e in es):
                extra.append('output is the SDR picture')
            over = sum(1 for k in above if max(hb[k]) > Hr * 1.01)
            if over:
                extra.append('%d pixels expected more than 1%% above the headroom' % over)
            fail('%s %s: %d of %d pixels off; worst %s%s' % (name, tag, nbad, W * H, describe(out, exp, i, W),
                                                             ''.join('; ' + t for t in extra)))
        files_ok += file_ok
    nvalid = sum(r['valid'] for r in recs)
    print()
    print('%d files (%d valid, %d invalid), %d file x headroom checks: %d passed, %d failed; %d files passed at '
          'every headroom' % (len(recs), nvalid, len(recs) - nvalid, checks, passed, checks - passed, files_ok))
    print('reference sanity: %d checks whose expected picture is the SDR one (invalid files; weight 0 with equal '
          'offsets), %d passed' % tuple(sanity))
    print("HDR (values in the base's own primaries, so P3 colours outside BT.709 don't count): %d of %d valid "
          'files expect values above 1.0 (SDR white) at some headroom; %d pixel x headroom samples above 1.0, the '
          'largest %.3f; the viewer gave %d such samples' % (len(hdr_files), nvalid, hdr_px, hdr_max, view_hdr_px))
    for k, n in sorted(readings.items()):
        print('other reading accepted %d times: %s: %s' % (n, k, READINGS[k]))
    print('%d failed' % len(fails))
    try:
        for f in os.listdir(tmp):
            os.remove(os.path.join(tmp, f))
        os.rmdir(tmp)
    except OSError:
        pass
    return 1 if fails else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description='Ultra HDR gain map JPEG suite for GVG, and its checker.')
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('suite', help='write the test files and cases.json')
    p.add_argument('outdir', nargs='?', default=DEFAULT_OUT)
    p.set_defaults(fn=cmd_suite)
    p = sub.add_parser('check', help='run gvg on every file and compare with the reckoning')
    p.add_argument('outdir', nargs='?', default=DEFAULT_OUT)
    p.add_argument('--only', help='check only files whose name contains this')
    p.set_defaults(fn=cmd_check)
    a = ap.parse_args(argv)
    return a.fn(a) or 0


if __name__ == '__main__':
    sys.exit(main())
