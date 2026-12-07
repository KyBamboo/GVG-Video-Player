# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The measurements behind interlace_survey.md: which settings make Windows' VC-1 encoder code interlaced pictures, what
it makes, and what Windows' decoder does with it, including with header bits changed by hand.

  python interlace_checks.py [settings] [coding] [content] [flip] [bframes] [gop] [sizes] [layout]   (all by default)
"""
import sys, collections
import numpy as np
import wmvlib as W, check_streams as S
import vc1_interlace as V

W_, H_ = 320, 240

def hist(pics):
    return dict(collections.Counter('%s %s' % (d.get('fcm'), d.get('type')) for d in pics))

def zero(f):
    return not f[0].any()

def settings():
    """Input type interlace modes, sample flags, and INTERLACED on and off: accepted or not, what the headers say."""
    fr = V.woven(W_, H_, 6)
    for interlaced in (False, True):
        for mode in (0, 2, 3, 4, 5, 7):
            for sf in (None, 'tff', 'bff'):
                if sf and mode in (0, 2):
                    continue
                try:
                    units, keys, times, priv = V.encode(fr, W_, H_, 3000, mode=mode, sample_flags=sf is not None,
                                                        bff=sf == 'bff', interlaced=interlaced, coding=2 if interlaced else None)
                except RuntimeError as e:
                    print('INTERLACED %d mode %d sample flags %-4s: %s' % (interlaced, mode, sf, e))
                    continue
                seq, entry, pics = V.describe(units, priv)
                print('INTERLACED %d mode %d sample flags %-4s: priv %s.. interlace %d, %s, tff %s' % (
                    interlaced, mode, sf, priv[:1].hex(), seq['interlace'], hist(pics), sorted({d.get('tff') for d in pics}, key=str)))

def coding():
    """CODING from 0 to 8 (and -1), INTERLACED on: what each makes, and whether streams for different values are the same."""
    fr = V.woven(W_, H_, 6)
    seen = {}
    for c in (-1, 0, 1, 2, 3, 4, 5, 6, 8):
        try:
            units, keys, times, priv = V.encode(fr, W_, H_, 3000, coding=c)
        except RuntimeError as e:
            print('CODING %d: %s' % (c, e))
            continue
        seq, entry, pics = V.describe(units, priv)
        k = b''.join(units)
        same = seen.get(k)
        seen.setdefault(k, c)
        print('CODING %2d: %d units, %s%s' % (c, len(units), hist(pics), '' if same is None else ', same bytes as CODING %d' % same))

def content():
    """Whether the encoder chooses between frame and field coding by content at any CODING value: still, panning and
    woven pictures."""
    for name, fr in (('still', V.still(W_, H_, 8)), ('pan', S.pan(W_, H_, 8)), ('woven', V.woven(W_, H_, 8)),
                     ('woven fast', V.woven(W_, H_, 8, speed=(9, 7)))):
        for c in (0, 1, 2, 3, 4):
            units, keys, times, priv = V.encode(fr, W_, H_, 2000, coding=c)
            seq, entry, pics = V.describe(units, priv)
            print('%-10s CODING %d: %s, %d bytes' % (name, c, hist(pics), sum(map(len, units))))
    # content that changes: still, then woven, then panning, at the adaptive values
    fr = V.still(W_, H_, 6) + V.woven(W_, H_, 6, speed=(9, 7)) + S.pan(W_, H_, 6)
    for c in (3, 4):
        for nb in (0, 1):
            units, keys, times, priv = V.encode(fr, W_, H_, 3000, coding=c, bframes=nb)
            seq, entry, pics = V.describe(units, priv)
            out, dt, fails, _ = W.decode('WVC1', W_, H_, priv, units)
            print('still/woven/pan CODING %d B %d: %s; Windows %d frames, %d failures, %d all zero' % (
                c, nb, ' '.join('%s:%s' % (d.get('fcm', '?')[:2], d.get('type')) for d in pics), len(out), fails, sum(map(zero, out))))

def flip_bit(u, bit):
    """The unit with one bit of its first bytes changed (header bits: no emulation prevention bytes there)."""
    assert b'\x00\x00\x03' not in u[:bit // 8 + 3]
    b = bytearray(u)
    b[bit // 8] ^= 0x80 >> (bit % 8)
    return bytes(b)

def flip():
    """Each header field changed in every picture that has it, through Windows' decoder: frames out, all-zero frames,
    which frames change, and the flags on the samples out. pqindex+4 is its last bit, bfraction+k its bits."""
    for c, nb in ((0, 0), (1, 0), (2, 0), (0, 1), (1, 1), (2, 1)):
        fr = V.woven(W_, H_, 6)
        units, keys, times, priv = V.encode(fr, W_, H_, 3000, coding=c, bframes=nb)
        seq, entry, pics = V.describe(units, priv)
        ref, _, fails, _ = W.decode('WVC1', W_, H_, priv, units)
        rflags, rmode = W.flags(1)
        print('CODING %d, B %d (%s): Windows %d frames, flags %s, output mode %d' % (c, nb, hist(pics), len(ref), sorted(set(rflags)), rmode))
        for field in ('tff', 'rff', 'rndctrl', 'uvsamp', 'pqindex', 'pqindex+4', 'bfraction+0', 'bfraction+1', 'bfraction+2'):
            name, _, k = field.partition('+')
            if not any(name in d['pos'] for d in pics):
                continue
            mod = [flip_bit(u, d['pos'][name] + int(k or 0)) if name in d['pos'] else u for u, d in zip(units, pics)]
            out, _, fails, _ = W.decode('WVC1', W_, H_, priv, mod)
            fl, _ = W.flags(1)
            changed = [i for i in range(min(len(out), len(ref))) if any(not np.array_equal(out[i][k], ref[i][k]) for k in range(3))]
            print('   %-8s changed: %d frames, %d all zero, %d failures, frames differing %s, flags %s' % (
                field, len(out), sum(map(zero, out)), fails, changed, sorted(set(fl))))
            if field == 'tff' and c == 2 and out:
                # a field pair with TFF changed: is the first (I) field now in the other lines?
                a, b = ref[0][0].astype(int), out[0][0].astype(int)
                print('      frame 0: new even lines vs old odd %.2f, new odd vs old even %.2f, even vs even %.2f' % (
                    np.abs(b[0::2] - a[1::2]).mean(), np.abs(b[1::2] - a[0::2]).mean(), np.abs(b[0::2] - a[0::2]).mean()))
            if field == 'tff' and c == 1 and out:
                print('      pixels the same as without the change: %s' % (not changed))

def bframes():
    """B frames with each CODING: picture types, BFRACTION, REFDIST, and the order and times Windows gives them."""
    for c in (0, 1, 2):
        for nb in (1, 2):
            fr = V.woven(W_, H_, 13)
            units, keys, times, priv = V.encode(fr, W_, H_, 3000, coding=c, bframes=nb)
            seq, entry, pics = V.describe(units, priv)
            print('CODING %d, B frames %d: priv %s.., %s' % (c, nb, priv[:1].hex(), hist(pics)))
            for i, d in enumerate(pics):
                print('   %2d t=%-8d %s' % (i, times[i], V.fmt(d)))
            out, dt, fails, _ = W.decode('WVC1', W_, H_, priv, units)
            fs = W_ * H_ * 3 // 2
            errs = ['%.1f' % np.mean(V.field_match(out[k], fr[k * fs:(k + 1) * fs], W_, H_)) for k in range(min(len(out), 13))]
            print('   Windows: %d frames, %d failures, %d all zero, times %s, error by frame %s' % (
                len(out), fails, sum(map(zero, out)), dt, errs))

def gop():
    """Key frames every 4 frames: what a later key frame is (I/I or I/P), and whether the units carry headers."""
    for c in (1, 2):
        fr = V.woven(W_, H_, 10)
        units, keys, times, priv = V.encode(fr, W_, H_, 3000, coding=c, extra=[W.prop(S.GOP, -1, 4)])
        seq, entry, pics = V.describe(units, priv)
        print('CODING %d, GOP 4:' % c)
        for i, d in enumerate(pics):
            print('   %2d key=%d %s' % (i, keys[i], V.fmt(d)))
        out, dt, fails, _ = W.decode('WVC1', W_, H_, priv, units)
        print('   Windows: %d frames, %d failures, %d all zero' % (len(out), fails, sum(map(zero, out))))
        k = [i for i in range(len(units)) if keys[i]]
        if len(k) > 1: # from the second key frame on, alone
            out2, _, fails2, _ = W.decode('WVC1', W_, H_, priv, units[k[1]:])
            same = sum(all(np.array_equal(a[j], b[j]) for j in range(3)) for a, b in zip(out[k[1]:], out2))
            print('   from unit %d on: %d frames, %d all zero, %d the same as from the start' % (k[1], len(out2), sum(map(zero, out2)), same))

def sizes():
    """Frame sizes, including field heights that aren't whole macroblock rows."""
    for (w, h) in ((176, 144), (320, 240), (352, 288), (720, 480), (720, 576), (1280, 720), (1920, 1080), (322, 242), (100, 76)):
        fr = V.woven(w, h, 4)
        for c in (1, 2):
            try:
                units, keys, times, priv = V.encode(fr, w, h, 8000, coding=c)
            except RuntimeError as e:
                print('%dx%d CODING %d: %s' % (w, h, c, e))
                continue
            seq, entry, pics = V.describe(units, priv)
            out, dt, fails, size = W.decode('WVC1', w, h, priv, units)
            fs = w * h + 2 * ((w + 1) // 2) * ((h + 1) // 2)
            err = np.mean([np.mean(V.field_match(out[k], fr[k * fs:(k + 1) * fs], w, h)) for k in range(min(len(out), 4))]) if out else -1
            print('%dx%d CODING %d: seq %dx%d, coded %s, %s, Windows %d frames of %dx%d, %d all zero, mean error %.2f' % (
                w, h, c, seq['max_w'], seq['max_h'], (entry.get('coded_w'), entry.get('coded_h')), hist(pics), len(out),
                size[0], size[1], sum(map(zero, out)), err))

def layout():
    """How Windows lays the decoded fields out: woven top-first and bottom-first sources, against the source's lines and
    against the source's lines swapped over."""
    for bff in (False, True):
        fr = V.woven(W_, H_, 6, bottom_first=bff)
        for c in (1, 2):
            units, keys, times, priv = V.encode(fr, W_, H_, 6000, coding=c, sample_flags=True, bff=bff, mode=4 if bff else 3)
            seq, entry, pics = V.describe(units, priv)
            out, dt, fails, size = W.decode('WVC1', W_, H_, priv, units)
            fl, m = W.flags(1)
            fs = W_ * H_ * 3 // 2
            r = []
            for k in range(len(out)):
                s = np.frombuffer(fr[k * fs:k * fs + W_ * H_], dtype=np.uint8).reshape(H_, W_).astype(int)
                y = out[k][0].astype(int)
                r.append('%.1f/%.1f' % (np.abs(y - s).mean(), np.abs(y[0::2] - s[1::2]).mean()))
            print('%s source, CODING %d: tff %s, %d frames %dx%d, flags %s, mode %d; error as is / with lines swapped: %s' % (
                'bottom-first' if bff else 'top-first', c, sorted({d.get('tff') for d in pics}, key=str), len(out), size[0],
                size[1], sorted(set(fl)), m, ' '.join(r)))

OPTIONS = { # other store keys found to change the headers with interlaced coding on (setting each in turn)
    'extended_dmv': (('4e91bf89-665a-49da-bb94-88c550cfcd28', 47), 1, 3),
    'dquant': (('4e91bf89-665a-49da-bb94-88c550cfcd28', 67), 1, 3),
    'closed_entry': (('4e91bf89-665a-49da-bb94-88c550cfcd28', 63), 1, 11),
    'headers_in_units': (('4e91bf89-665a-49da-bb94-88c550cfcd28', 84), 2, 19),
}

def options():
    """Those keys with interlaced frames and field pairs, B frames and key frames every 4: the headers, the start codes
    in the units, and whether Windows decodes it."""
    for name, ((g, pid), val, vt) in OPTIONS.items():
        for c in (1, 2):
            fr = V.woven(W_, H_, 9)
            try:
                units, keys, times, priv = V.encode(fr, W_, H_, 3000, coding=c, bframes=1,
                                                    extra=[W.prop(g, pid, val, vt), W.prop(S.GOP, -1, 4)])
            except RuntimeError as e:
                print('%s CODING %d: %s' % (name, c, e))
                continue
            seq, entry, pics = V.describe(units, priv)
            out, dt, fails, size = W.decode('WVC1', W_, H_, priv, units)
            print('%s CODING %d: entry %s; %s; units %s; Windows %d frames of %dx%d, %d all zero' % (
                name, c, {k: v for k, v in entry.items() if v}, hist(pics),
                ' '.join('%s%s' % (d.get('type'), '[%s]' % ','.join(d['codes'])) for d in pics), len(out), size[0], size[1],
                sum(map(zero, out))))

def escape(raw):
    """Emulation prevention put back: 03 after two zero bytes before a byte of 3 or less."""
    out = bytearray()
    zeros = 0
    for x in raw:
        if zeros >= 2 and x <= 3:
            out.append(3)
            zeros = 0
        out.append(x)
        zeros = zeros + 1 if x == 0 else 0
    return bytes(out)

def as_progressive(units, priv):
    """A stream of progressive pictures in an interlaced sequence (CODING 0) rewritten as a progressive sequence: INTERLACE
    cleared, and each picture's FCM bit and UVSAMP taken out (TFF and RFF become RPTFRM, the same 2 bits)."""
    i = priv.find(b'\x00\x00\x01\x0f') + 4
    p = bytearray(priv)
    p[i + 5] &= ~0x40 # INTERLACE: bit 41 of the sequence header
    seq, entry = V.parse_priv(bytes(p))
    assert seq['interlace'] == 0
    _, _, pics = V.describe(units, priv)
    out = []
    for u, d in zip(units, pics):
        if d['fcm'] != 'progressive' or b'\x00\x00\x01' in u:
            raise ValueError('not a lone progressive picture')
        bits = V.Bits(V.unescape(u)).s
        drop = {d['pos']['fcm'], d['pos']['uvsamp']} if 'uvsamp' in d['pos'] else {d['pos']['fcm']}
        bits = ''.join(c for k, c in enumerate(bits) if k not in drop)
        bits += '0' * (-len(bits) % 8)
        out.append(escape(bytes(int(bits[k:k + 8], 2) for k in range(0, len(bits), 8))))
    return out, bytes(p)

def gvg():
    """GVG's decoder (build/vc1test.dll) on interlaced streams as they are, and on CODING 0 streams rewritten as progressive
    ones (as_progressive), against Windows' decoder on the stream as it was."""
    import compare_frames as C
    for c in (0, 1, 2):
        fr = V.woven(W_, H_, 6)
        units, keys, times, priv = V.encode(fr, W_, H_, 3000, coding=c)
        try:
            b, damaged = C.ours('WVC1', W_, H_, priv, units)
            print('CODING %d as it is: GVG %d frames, %d damaged' % (c, len(b), damaged))
        except RuntimeError as e:
            print('CODING %d as it is: GVG refuses it (%s)' % (c, e))
    for nb in (0, 1, 2):
        fr = V.woven(W_, H_, 10)
        units, keys, times, priv = V.encode(fr, W_, H_, 3000, coding=0, bframes=nb)
        a, _, _, _ = W.decode('WVC1', W_, H_, priv, units)
        pu, pp = as_progressive(units, priv)
        a2, _, _, _ = W.decode('WVC1', W_, H_, pp, pu)
        b, damaged = C.ours('WVC1', W_, H_, pp, pu)
        same = lambda x, y: sum(all(np.array_equal(f[k], g[k]) for k in range(3)) for f, g in zip(x, y))
        print('CODING 0, B %d, rewritten as progressive: Windows %d frames (%d the same as the interlaced original), '
              'GVG %d (%d damaged, %d the same as Windows on the original)' % (nb, len(a2), same(a, a2), len(b), damaged, same(a, b)))

CHECKS = {'settings': settings, 'coding': coding, 'content': content, 'flip': flip, 'bframes': bframes, 'gop': gop,
          'sizes': sizes, 'layout': layout, 'options': options, 'gvg': gvg}

if __name__ == '__main__':
    for name in (sys.argv[1:] or list(CHECKS)):
        print('==', name, flush=True)
        CHECKS[name]()
