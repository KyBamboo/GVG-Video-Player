# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Interlaced VC-1 (WVC1, Advanced profile) from Windows' encoder: the header fields of its sequence header, entry point
and pictures, read from the access units, and what Windows' decoder makes of the stream. See interlace_survey.md.

  python vc1_interlace.py [--coding N] [--mode N] [--sample-flags] [--bff] [--bframes N] [--content pan|woven|still]
                          [--size WxH] [--frames N] [--kbps K] [--decode] [--prop GUID:PID:VALUE[:VT]] ...

--coding sets CODING (below): 0 progressive pictures, 1 interlaced frames, 2 field pairs, 3 frames or field pairs by
content, 4 progressive pictures or field pairs by content.

--mode is the MF_MT_INTERLACE_MODE of the encoder's input and output types (2 progressive, 3 upper field first, 4 lower
field first, 7 mixed; default 3). --sample-flags sets MFSampleExtension_Interlaced (and BottomFieldFirst with --bff) on
each input sample. Neither changes the stream once INTERLACED is on. Interlaced coding is switched on with the encoder
property INTERLACED (below) unless --no-interlaced.

The picture header is read as far as its quantizer (and BFRACTION, which follows the quantizer in interlaced frame B
pictures). What of it is checked against Windows, and how, is in interlace_survey.md.
"""
import sys
import numpy as np
import wmvlib as W, check_streams as S

# The encoder's property store keys (found by setting each of the store's keys in turn: interlace_survey.md).
# INTERLACED (VT_BOOL): allows interlaced input types and sets INTERLACE in the sequence header.
# CODING (VT_I4): how pictures are coded once INTERLACED is on: 0 progressive (the default), 1 interlaced frames, 2 field
# pairs, 3 frames or field pairs and 4 progressive or field pairs, chosen by content (5 and up, -1: as 0).
INTERLACED = ('56976073-06c3-4b3b-ad41-b7417fce8474', 26)
CODING = ('4e91bf89-665a-49da-bb94-88c550cfcd28', 61)

def unescape(b):
    """The bytes without emulation prevention (00 00 03 -> 00 00)."""
    out = bytearray()
    zeros = 0
    for x in b:
        if zeros >= 2 and x == 3:
            zeros = 0
            continue
        out.append(x)
        zeros = zeros + 1 if x == 0 else 0
    return bytes(out)

class Bits:
    def __init__(self, data):
        self.s = ''.join('{:08b}'.format(x) for x in data)
        self.p = 0
    def u(self, n):
        if self.p + n > len(self.s):
            raise EOFError
        v = int(self.s[self.p:self.p + n], 2) if n else 0
        self.p += n
        return v
    def u1(self):
        return self.u(1)

def units_of(au):
    """The parts of an access unit: (start code suffix, unescaped payload, offset in the unit). Data before any start code
    is a frame (0x0d)."""
    out = []
    starts = []
    i = au.find(b'\x00\x00\x01')
    while i >= 0:
        starts.append(i)
        i = au.find(b'\x00\x00\x01', i + 3)
    if not starts or starts[0] > 0:
        end = starts[0] if starts else len(au)
        out.append((0x0d, unescape(au[:end]), 0))
    for k, s in enumerate(starts):
        end = starts[k + 1] if k + 1 < len(starts) else len(au)
        if s + 4 <= len(au):
            out.append((au[s + 3], unescape(au[s + 4:end]), s))
    return out

def parse_seq(p):
    b = Bits(p)
    s = {}
    for name, n in (('profile', 2), ('level', 3), ('colordiff', 2), ('frmrtq', 3), ('bitrtq', 5), ('postprocflag', 1)):
        s[name] = b.u(n)
    s['max_w'] = (b.u(12) + 1) * 2
    s['max_h'] = (b.u(12) + 1) * 2
    for name in ('pulldown', 'interlace', 'tfcntrflag', 'finterpflag', 'reserved', 'psf'):
        s[name] = b.u1()
    s['display_ext'] = b.u1()
    if s['display_ext']:
        s['disp_w'] = b.u(14) + 1
        s['disp_h'] = b.u(14) + 1
        if b.u1():
            a = b.u(4)
            s['aspect'] = a if a != 15 else (b.u(8) + 1, b.u(8) + 1)
        if b.u1():
            if b.u1():
                s['framerate'] = ('exp', b.u(16))
            else:
                s['framerate'] = ('nr/dr', b.u(8), b.u(4))
        if b.u1():
            s['color'] = (b.u(8), b.u(8), b.u(8))
    s['hrd'] = b.u1()
    s['hrd_buckets'] = 0
    if s['hrd']:
        s['hrd_buckets'] = b.u(5)
        b.u(8)
        b.u(32 * s['hrd_buckets'])
    return s

def parse_entry(p, seq):
    b = Bits(p)
    e = {}
    for name, n in (('broken_link', 1), ('closed_entry', 1), ('panscan', 1), ('refdist_flag', 1), ('loopfilter', 1),
                    ('fastuvmc', 1), ('extended_mv', 1), ('dquant', 2), ('vstransform', 1), ('overlap', 1), ('quantizer', 2)):
        e[name] = b.u(n)
    b.u(8 * seq.get('hrd_buckets', 0))
    if b.u1():
        e['coded_w'] = (b.u(12) + 1) * 2
        e['coded_h'] = (b.u(12) + 1) * 2
    if e['extended_mv']:
        e['extended_dmv'] = b.u1()
    e['range_mapy'] = b.u(3) if b.u1() else None
    e['range_mapuv'] = b.u(3) if b.u1() else None
    return e

def parse_priv(priv):
    seq = entry = None
    for kind, p, _ in units_of(priv): # (a byte first, then the two behind start codes)
        if kind == 0x0f:
            seq = parse_seq(p)
        elif kind == 0x0e and seq:
            entry = parse_entry(p, seq)
    return seq, entry

PTYPES = ['P', 'B', 'I', 'BI', 'skip']
FPTYPES = ['I/I', 'I/P', 'P/I', 'P/P', 'B/B', 'B/BI', 'BI/B', 'BI/BI']
FCMS = ['progressive', 'frame', 'field']

def bfraction(b):
    short = ['1/2', '1/3', '2/3', '1/4', '3/4', '1/5', '2/5']
    long_ = ['3/5', '4/5', '1/6', '5/6', '1/7', '2/7', '3/7', '4/7', '5/7', '6/7', '1/8', '3/8', '5/8', '7/8']
    v = b.u(3)
    if v < 7:
        return short[v]
    v = b.u(4)
    return long_[v] if v < 14 else ('BI' if v == 15 else 'bad')

def pquant(b, h, entry, seq):
    h['pqindex'] = b.u(5)
    if h['pqindex'] <= 8:
        h['halfqp'] = b.u1()
    if entry['quantizer'] == 1: # (explicit, in each picture)
        h['pquantizer'] = b.u1()
    if seq['postprocflag']:
        h['postproc'] = b.u(2)

def parse_picture(p, seq, entry):
    """The picture header of a frame unit, as far as its (first field's) quantizer."""
    b = Bits(p)
    h = {}
    pos = h['pos'] = {} # where each field starts, in bits from the start of the unit
    def get(name, n):
        pos[name] = b.p
        h[name] = b.u(n)
        return h[name]
    try:
        fcm = 0
        if seq['interlace']:
            pos['fcm'] = b.p
            fcm = 0 if not b.u1() else 1 + b.u1()
        h['fcm'] = FCMS[fcm]
        if fcm == 2:
            h['fptype'] = FPTYPES[get('fptype', 3)]
            h['type'] = h['fptype']
        else:
            pos['ptype'] = b.p
            n = 0
            while n < 4 and b.u1():
                n += 1
            h['type'] = PTYPES[n]
        if seq['tfcntrflag']:
            get('tfcntr', 8)
        if seq['pulldown']:
            if not seq['interlace'] or seq['psf']:
                get('rptfrm', 2)
            else:
                get('tff', 1)
                get('rff', 1)
        if entry['panscan'] and b.u1():
            h['panscan'] = True
            return h # (the windows' count depends on the fields above: not followed)
        if h['type'] == 'skip':
            return h
        get('rndctrl', 1)
        if seq['interlace']:
            get('uvsamp', 1)
        if seq['finterpflag'] and fcm == 0:
            get('interpfrm', 1)
        if fcm == 2:
            ft = h['fptype']
            if entry['refdist_flag'] and FPTYPES.index(ft) < 4:
                pos['refdist'] = b.p
                r = b.u(2)
                if r == 3:
                    while b.u1():
                        r += 1
                h['refdist'] = r
            if FPTYPES.index(ft) >= 4 and ft != 'BI/BI':
                pos['bfraction'] = b.p
                h['bfraction'] = bfraction(b)
        elif h['type'] == 'B' and fcm == 0:
            pos['bfraction'] = b.p
            h['bfraction'] = bfraction(b)
        pos['pqindex'] = b.p
        pquant(b, h, entry, seq)
        if h['type'] == 'B' and fcm == 1:
            # in an interlaced frame B picture BFRACTION comes after the quantizer (interlace_survey.md)
            pos['bfraction'] = b.p
            h['bfraction'] = bfraction(b)
        h['header_bits'] = b.p
    except EOFError:
        h['eof'] = True
    return h

def describe(units, priv):
    """One dict for each access unit: its size, start codes, picture header, and with a field pair each field's size."""
    seq, entry = parse_priv(priv)
    out = []
    for u in units:
        d = {'size': len(u), 'codes': []}
        frame = None
        fields = []
        for kind, p, at in units_of(u):
            d['codes'].append('%02x' % kind)
            if kind == 0x0f:
                seq = parse_seq(p)
            elif kind == 0x0e:
                entry = parse_entry(p, seq)
            elif kind == 0x0d:
                frame = p
                fields.append(at)
            elif kind == 0x0c:
                fields.append(at)
        if frame is not None and len(u) > 0:
            d.update(parse_picture(frame, seq, entry))
        if len(fields) > 1:
            d['field_sizes'] = [fields[1] - fields[0], len(u) - fields[1]]
            d['field2_at'] = fields[1] # (the start code's offset in the unit)
            second = unescape(u[fields[1] + 4:fields[1] + 8])
            d['field2_bits'] = ''.join('{:08b}'.format(x) for x in second)[:16]
        out.append(d)
    return seq, entry, out

def woven(w, h, n, seed=1, speed=(2.5, 1.5), bottom_first=False):
    """n I420 frames of moving content with each field from its own time (2n pictures of S.pan, the earlier one in the
    top field, or the bottom with bottom_first)."""
    src = np.frombuffer(S.pan(w, h, 2 * n, seed=seed, speed=speed), dtype=np.uint8)
    cw, ch = (w + 1) // 2, (h + 1) // 2
    fs = w * h + 2 * cw * ch
    out = bytearray()
    for t in range(n):
        a = src[2 * t * fs:(2 * t + 1) * fs]
        b = src[(2 * t + 1) * fs:(2 * t + 2) * fs]
        if bottom_first:
            a, b = b, a
        for off, pw, ph in ((0, w, h), (w * h, cw, ch), (w * h + cw * ch, cw, ch)):
            pa = a[off:off + pw * ph].reshape(ph, pw).copy()
            pa[1::2] = b[off:off + pw * ph].reshape(ph, pw)[1::2]
            out += pa.tobytes()
    return bytes(out)

def still(w, h, n):
    one = S.pan(w, h, 1)
    return one * n

def setup(mode=3, sample_flags=False, bff=False):
    W.clear_attrs()
    if mode:
        W.set_attrs(W.ENC_IN, [(W.MF_MT_INTERLACE_MODE, mode)])
        W.set_attrs(W.ENC_OUT, [(W.MF_MT_INTERLACE_MODE, mode)])
    if sample_flags:
        W.set_attrs(W.ENC_SAMPLE, [(W.MF_SAMPLE_INTERLACED, 1), (W.MF_SAMPLE_BOTTOM_FIRST, 1 if bff else 0)])

def encode(frames, w, h, kbps=3000, mode=3, sample_flags=False, bff=False, bframes=0, interlaced=True, extra=(), coding=None):
    """Windows' encoder with interlaced coding switched on (and CODING set, if given): (units, keys, times, priv)."""
    setup(mode, sample_flags, bff)
    props = ([W.prop(INTERLACED[0], INTERLACED[1], 1, 11)] if interlaced else []) + list(extra)
    if coding is not None:
        props.append(W.prop(CODING[0], CODING[1], coding, 3))
    if bframes:
        props.append(W.prop(S.BFRAMES, -1, bframes))
    return W.encode('WVC1', frames, w, h, kbps=kbps, props=props)

def fmt(d):
    keys = ('fcm', 'type', 'tff', 'rff', 'rptfrm', 'rndctrl', 'uvsamp', 'interpfrm', 'refdist', 'bfraction', 'pqindex',
            'halfqp', 'field_sizes', 'field2_bits', 'eof', 'panscan')
    return '%7d %-12s %s' % (d['size'], ','.join(d['codes']), ' '.join('%s=%s' % (k, d[k]) for k in keys if k in d))

def field_match(dec, src, w, h):
    """How the decoded frame's lines compare to the source frame's: mean absolute difference over the even and odd lines."""
    y = dec[0].astype(int)[:h, :w]
    s = np.frombuffer(src[:w * h], dtype=np.uint8).reshape(h, w).astype(int)
    return np.abs(y[0::2] - s[0::2]).mean(), np.abs(y[1::2] - s[1::2]).mean()

if __name__ == '__main__':
    a = sys.argv[1:]
    def opt(name, default):
        return a[a.index(name) + 1] if name in a else default
    w, h = map(int, opt('--size', '320x240').split('x'))
    n = int(opt('--frames', '12'))
    kbps = int(opt('--kbps', '3000'))
    mode = int(opt('--mode', '3'))
    content = opt('--content', 'woven')
    bff = '--bff' in a
    frames = {'pan': lambda: S.pan(w, h, n), 'woven': lambda: woven(w, h, n, bottom_first=bff),
              'still': lambda: still(w, h, n)}[content]()
    extra = []
    for i, x in enumerate(a):
        if x == '--prop':
            f = a[i + 1].split(':')
            extra.append(W.prop(f[0], int(f[1]), int(f[2]), int(f[3]) if len(f) > 3 else 19))
    coding = opt('--coding', None)
    units, keys, times, priv = encode(frames, w, h, kbps, mode, '--sample-flags' in a, bff, int(opt('--bframes', '0')),
                                      '--no-interlaced' not in a, extra, None if coding is None else int(coding))
    seq, entry, pics = describe(units, priv)
    print('private data', priv.hex())
    print('sequence', seq)
    print('entry', entry)
    eflags, _ = W.flags(0)
    for i, d in enumerate(pics):
        print('%3d key=%d t=%-9d %s  flags %s' % (i, keys[i], times[i], fmt(d), eflags[i] if i < len(eflags) else ''))
    if '--decode' in a:
        dec, dtimes, fails, size = W.decode('WVC1', w, h, priv, units)
        dflags, dmode = W.flags(1)
        print('Windows decoded %d frames of %dx%d, %d failures, output interlace mode %d' % (len(dec), size[0], size[1], fails, dmode))
        fs = w * h + 2 * ((w + 1) // 2) * ((h + 1) // 2)
        order = sorted(range(len(dtimes)), key=lambda k: dtimes[k])
        for k in range(len(dec)):
            src = frames[k * fs:(k + 1) * fs]
            e, o = field_match(dec[k], src, w, h)
            zero = not dec[k][0].any()
            print('  out %2d t=%-6d flags %s  vs source frame %d: even lines %.2f, odd lines %.2f%s' % (
                k, dtimes[k], dflags[k] if k < len(dflags) else '', k, e, o, '  ALL ZERO' if zero else ''))
