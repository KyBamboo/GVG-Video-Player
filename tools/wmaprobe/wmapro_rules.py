# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The rules src/wmapro.c follows, measured from Windows' decoder (tools/wmaprobe).

  framing     Windows' encoder output: each packet's count of bits that
              finish the frame begun before equals what that frame still
              needed; a frame's last bit is 1 when the next frame begins in
              the packet it began in; the stream's last packet gives a count
              past its end
  header      a real frame with each of its first bits flipped in turn:
              which fields break it (the frame is dropped), which change
              nothing (the dynamic range gain), which scale it (the
              quantiser step and its modifiers)
  closing     a frame that sends nothing parses only with zeros or none
              and a 1 after its last subframe (then the 'another frame' bit)
  escapes     the coefficient escape's large value (8, 16, 24 or 31 bits)
              and run (none, 1-4, 4 on in log2(n) bits); the quantiser
              step's escape (-32 and 31, then 5-bit steps); the modifier
              widths; the extended header's fill bits
  fields      a channel that doesn't transmit still has its count of
              vector-coded coefficients, its modifier bit and its scale
              factors
  transforms  a stereo pair's matrix, its unflagged bands (181/128), a pair
              in a 5.1 stream (181/256), rotation matrices (3-5 channels,
              random rotations) against the construction and its rounding
              to 1/256, and a group member that doesn't transmit (it takes
              what the matrix gives it, scaled as its own)
  lfe         the LFE's highest kept bin per block size and rate, against
              (440 n + 3 (rate / 2) - 1) / rate, at least 4
  postproc    the post-processing matrix: each entry's value (-v / 8), that
              it covers the frame's output, and how it goes from one frame's
              matrix to the next
  timing      how much of the stream's start Windows leaves out (half the
              longest first subframe past the frame's half, or the start
              skip), and where the end skip counts from (half the longest
              last subframe before the frame's end)
  rates       frame length and band counts per sample rate and encode
              options (the frame parses with as many scale factors as
              src/wmapro.c has bands, and no other count)
Usage: wmapro_rules.py framing|header|closing|escapes|fields|transforms|lfe|postproc|timing|rates
"""
import math, os, random, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as w

N, RATE = 2048, 44100
NB = len(w.band_offsets(N, RATE)) - 1

def level(body, ch=0, b=5, offset=0, n=N):
    if not w.parses(body):
        return None
    return float(w.block(w.decode_frames([body]), offset, n, ch)[b] / w.UNIT * (N / n))

def framing():
    for want in ((44100, 2, 16, 128000), (48000, 2, 16, 192000), (44100, 6, 16, 256000), (96000, 2, 24, 384000)):
        t = w.find(*want)
        pk = w.encode(t, w.signal(t.rate, t.channels, 6, bits=t.bits))
        L = w.frame_len_field(t)
        ok = bad = more_ok = more_bad = 0
        owed = None
        last = None
        for i, k in enumerate(pk):
            b = w.bits_of(k)
            prev = int(b[6:6 + L], 2)
            if owed is not None:
                if prev == owed:
                    ok += 1
                else:
                    bad += 1
                    last = (i, prev, owed)
            at, owed = 6 + L + min(prev, len(b) - 6 - L), None
            while at + L <= len(b):
                n = int(b[at:at + L], 2)
                if not n:
                    break
                if at + n > len(b):
                    owed = at + n - len(b)
                    break
                more = b[at + n - 1]
                at += n
                nxt_starts_here = at + L <= len(b) and int(b[at:at + L], 2) != 0
                if i == len(pk) - 1:  # the stream's last packet: after its last frame, padding
                    break
                if (more == '1') == nxt_starts_here:
                    more_ok += 1
                else:
                    more_bad += 1
                if more == '0':
                    break
        print('%s: %d packets: the count of bits finishing the frame before is what it needed in %d, not in %d%s; '
              '"another frame" bit right in %d frames, wrong in %d' % (t, len(pk), ok, bad,
              ' (the last packet: %d against %d)' % (last[1], last[2]) if bad == 1 and last[0] == len(pk) - 1 else '',
              more_ok, more_bad))

def header():
    t = w.t44()
    pk = w.encode(t, w.signal(44100, 2, 3))
    real = [b for _, b in w.frames(t, pk)]
    L = w.frame_len_field(t)
    k = next(i for i, b in enumerate(real) if b[L:L + 2] == '10')  # a frame of one frame-long subframe per channel
    body = real[k][L:-1]
    base = lambda b: w.decode(t, w.packets(t, real[:k] + [w.frame(t, b), w.frame(t, real[k + 1][L:-1])], tail=1))
    y0 = base(body)
    names = ['tile: same layout', 'tile: frame-long', 'post-processing'] + ['dynamic range gain'] * 8 + \
            ['skip'] + ['extended header', 'reserved', 'channel transform', 'pair: mid/side', 'every band',
                        'transmit 0', 'transmit 1', 'vector counts'] + ['quantiser step'] * 6 + \
            ['modifier width'] * 3 + ['modifier 0', 'modifier 1']
    for i, name in enumerate(names):
        b = body[:i] + ('1' if body[i] == '0' else '0') + body[i + 1:]
        y = base(b)
        if len(y) != len(y0):
            what = 'the frame is dropped'
        else:
            d = np.abs(y - y0).max()
            what = 'no change' if d == 0 else 'decodes, largest change %.3g' % d
        print('bit %2d (%-18s): %s' % (i, name, what))

def closing():
    sub = '00' + '0' + '10' + '00'  # nothing transmitted
    hdr = '1' + '0' + '0' + '00000000' + '0'
    for tail in ('', '0', '1', '00', '01', '10', '11', '0001', '0' * 30 + '1', '101', '0010'):
        print('a frame that sends nothing, then %-3r before the "another frame" bit: %s' % (
            tail, 'parses' if w.parses(hdr + sub + tail) else 'dropped'))

def escapes():
    sub = lambda co, n=N, **kw: w.stereo_subframe(n, RATE, co=(co, ()), **kw)
    esc = w.code('coef0').by_value[(0, 0)]
    eob = w.code('coef0').by_value[(1, 0)]
    def raw(coef_bits, **kw):
        s = w.stereo_subframe(N, RATE, co=((), ()), **kw)
        s = s[:-len(w.coefs([], N))] + '0' + coef_bits
        b = w.stereo_frame([s])
        if not w.parses(b):
            return None
        c = w.block(w.decode_frames([b]), 0, N) / w.UNIT
        nz = list(np.nonzero(np.abs(c) > 1e-5 * np.abs(c).max())[0])
        return nz, [round(float(c[i]), 3) for i in nz]
    for pre, nbits in (('0', 8), ('10', 16), ('110', 24), ('111', 31)):
        print('escape, large value %-3s + %2d bits of 300: %s' % (pre, nbits, raw(esc + pre + format(300 % (1 << nbits), '0%db' % nbits) + '0' + '0' + eob)))
    for r in ('0', '1000', '1001', '1010', '1011', '110' + format(3, '011b'), '111'):
        print('escape run bits %-14s: %s' % (r, raw(esc + '0' + format(5, '08b') + r + '0' + eob)))
    for sb, expect in (('011111' + '00000', 31), ('011111' + '00011', 34), ('011111' + '11111' + '00010', 64),
                       ('100000' + '00000', -32), ('100000' + '00101', -37), ('011110', 30), ('100001', -31)):
        s = w.stereo_subframe(N, RATE, co=([(5, 1)], ()))
        at = s.index('1' + '0' * w.num_vec_bits(N) * 2) + 1 + 2 * w.num_vec_bits(N)
        s = s[:at] + sb + s[at + 6:]
        r = level(w.stereo_frame([s]))
        print('quantiser step bits %-16s: %s dB (expected %+d)' % (sb, None if r is None else round(20 * math.log10(abs(r)), 3), expect))
    for ml, mval in ((0, 1), (1, 2), (2, 3), (3, 8), (7, 100)):
        s = w.stereo_subframe(N, RATE, co=([(5, 1)], ()))
        at = s.index('1' + '0' * w.num_vec_bits(N) * 2) + 1 + 2 * w.num_vec_bits(N) + 6
        mod = format(ml, '03b') + '1' + (format(mval - 1, '0%db' % ml) if ml else '') + '0'
        s = s[:at] + mod + s[at + 5:]
        r = level(w.stereo_frame([s]))
        print('modifier width %d, channel 0 +%d: %s dB' % (ml, mval, None if r is None else round(20 * math.log10(abs(r)), 3)))
    for ext in ('1' + '01' + '0', '1' + '11' + '101', '1' + '00' + '0011' + '010' + '000', '1' + '00' + '0000' + '0'):
        s = w.stereo_subframe(N, RATE, co=([(5, 1)], ()))
        print('extended header %-16s: level %s' % (ext, level(w.stereo_frame([ext + s[1:]]))))

def fields():
    co = w.coefs([(5, 1)], N)
    flat = w.dpcm([0] * NB)
    for nv in (1, 2):
        for mods in (1, 2):
            for sfs in (1, 2):
                s = '000' + '10' + '10' + '1' + '0' * w.num_vec_bits(N) * nv + '000000' + '000' + '0' * mods + \
                    flat * sfs + co
                print('channel 1 not transmitting: %d vector count(s), %d modifier bit(s), %d scale factor set(s): %s' % (
                    nv, mods, sfs, 'parses' if w.parses(w.stereo_frame([s])) else 'dropped'))

def transforms():
    s = w.stereo_subframe(N, RATE, transmit=(1, 1), co=([(5, 1)], [(5, 2)]), ms=True)
    y = w.decode_frames([w.stereo_frame([s])])
    print('stereo pair, levels 1 and 2, every band: outputs %.4f %.4f (1 - 2, 1 + 2)' % (
        w.block(y, 0, N, 0)[5] / w.UNIT, w.block(y, 0, N, 1)[5] / w.UNIT))
    s = s.replace('000' + '01' + '11', '000' + '00' + '11', 1)  # mid/side with band flags (all 0)
    at = s.index('00' + '11') + 1
    s2 = '000' + '00' + '0' * NB + '11' + s[len('000' + '00' + '11'):]
    y = w.decode_frames([w.stereo_frame([s2])])
    print('stereo pair, no band flagged: outputs %.4f %.4f (times 181/128 = %.4f)' % (
        w.block(y, 0, N, 0)[5] / w.UNIT, w.block(y, 0, N, 1)[5] / w.UNIT, 181 / 128))
    s3 = w.stereo_subframe(N, RATE, transmit=(1, 0), co=([(5, 1)], ()), ms=True)
    y = w.decode_frames([w.stereo_frame([s3])])
    print('stereo pair, channel 1 not transmitting: outputs %.4f %.4f (it takes what the matrix gives it)' % (
        w.block(y, 0, N, 0)[5] / w.UNIT, w.block(y, 0, N, 1)[5] / w.UNIT))
    # 5.1: a pair and rotation matrices
    t6 = w.Made(48000, 6)
    silent = '1' + '0' + '0' + '00000000' + '0' + '000' + '1' * 6 + '0' + '0' * 6 + '1'
    def column(group, kind, k, rot=(), signs=()):
        s = '1' + '0' + '0' + '00000000' + '0' + '000' + ''.join('1' if c in group else '0' for c in range(6))
        m = len(group)
        s += ('0' if kind == 'ms' else '10') if m == 2 else ('11' + ''.join(format(r, '06b') for r in rot) +
                                                               ''.join(map(str, signs)))
        s += '1'
        rest = [c for c in range(6) if c not in group]
        s += ('1' * len(rest) + '0') if len(rest) > 2 else ('10' if len(rest) == 2 else '')
        s += '1' * 6 + '1' + '0' * w.num_vec_bits(N) * 6 + '000000' + '000' + '0' * 6 + w.dpcm([0] * 26) * 6
        for c in range(6):
            s += w.coefs([(0, 1)] if c == k else [], N)
        y = w.decode(t6, w.packets(t6, [w.frame(t6, silent), w.frame(t6, s + '1'), w.frame(t6, silent),
                                        w.frame(t6, silent)], tail=1))
        return [float(w.block(y, 0, N, ch=c)[0] / w.UNIT) for c in range(6)]
    c = column([0, 1], 'ms', 0)
    print('5.1, a pair (0, 1): from channel 0: %.5f %.5f (181/256 = %.5f)' % (c[0], c[1], 181 / 256))
    rng = random.Random(5)
    worst = [0, 0]
    for trial in range(6):
        m = rng.choice((3, 4, 5))
        rot = [rng.randrange(64) for _ in range(m * (m - 1) // 2)]
        signs = [rng.randrange(2) for _ in range(m)]
        M = np.array([column(list(range(m)), 'x', j, rot, signs)[:m] for j in range(m)]).T
        A = np.zeros((m, m))
        for i in range(m):
            A[i, i] = 1 if signs[i] else -1
        off = 0
        for i in range(1, m):
            for x in range(i):
                a = rot[off + x] * math.pi / 64
                for y_ in range(i + 1):
                    v1, v2 = A[x, y_], A[i, y_]
                    A[x, y_], A[i, y_] = v1 * math.sin(a) - v2 * math.cos(a), v1 * math.cos(a) + v2 * math.sin(a)
            off += i
        worst[0] = max(worst[0], np.abs(M - A).max())
        worst[1] = max(worst[1], np.abs(M - np.floor(A * 256 + 0.5) / 256).max())
    print('rotation matrices (6 random, 3-5 channels): against the construction %.4f, rounded to 1/256 %.2g' % tuple(worst))

def lfe():
    for rate in (44100, 48000, 96000):
        t = w.Made(rate, 6)
        F = w.frame_len(rate)
        silent = '1' + '0' + '0' + '00000000' + '0' + '000' + '1' * 6 + '0' + '0' * 6 + '1'
        row = []
        for k in range(5):
            n = F >> k
            nb = len(w.band_offsets(n, rate)) - 1
            def kept(b):
                sizes = [n] * (F // n)
                s = w.tile_code(sizes, F) + '0' + '00000000' + '0'
                for i in range(len(sizes)):
                    s += '000' + '1' * 6 + '0' + '000100' + '1' + '0' * w.num_vec_bits(n) * 6 + '000000' + '000' + '0' * 6
                    s += (w.dpcm([0] * nb) if i == 0 else '0') * 6 + w.coefs([(b, 1)] if i == 0 else [], n)
                y = w.decode(t, w.packets(t, [w.frame(t, silent), w.frame(t, s + '1')] + [w.frame(t, silent)] * 3, tail=1))
                return float(np.sum(y[:, 3] ** 2)) > 1e-14
            cut = next(b for b in range(n) if not kept(b))
            rule = max(4, min(n, (440 * n + 3 * (rate >> 1) - 1) // rate))
            row.append('%d: %d (%d)' % (n, cut, rule))
        print('%6d Hz: the LFE keeps bins below (src/wmapro.c): %s' % (rate, ', '.join(row)))

def postproc():
    co = lambda ch: w.coefs([(5, 1)], N)
    def fr(pp, both=False):
        s = '000' + '10' + ('11' if both else '10') + '1' + '0' * w.num_vec_bits(N) * 2 + '000000' + '000' + '00'
        s += w.dpcm([0] * NB) * 2 + w.coefs([(5, 1)], N) + (w.coefs([(9, 1)], N) if both else '')
        return '1' + '0' + pp + '00000000' + '0' + s + '1'
    M = lambda m: '11' + ''.join(format(x, '04b') for x in m)
    ref = w.decode_frames([fr('0', True)] * 5)
    rng = random.Random(9)
    worst = 0
    for trial in range(6):
        m = [rng.randrange(16) for _ in range(4)]
        y = w.decode_frames([fr('0', True), fr('0', True), fr(M(m), True), fr('0', True), fr('0', True)])
        seg = slice(2 * N, 3 * N)
        A, *_ = np.linalg.lstsq(ref[seg], y[seg], rcond=None)
        pred = np.array([[-(v - 16 if v >= 8 else v) / 8 for v in m[:2]], [-(v - 16 if v >= 8 else v) / 8 for v in m[2:]]])
        worst = max(worst, np.abs(A.T - pred).max())
    print('random matrices on the frame\'s output: fitted against -v/8 (row = output channel): %.2g' % worst)
    plain = w.decode_frames([fr('0')] * 5)
    y = w.decode_frames([fr(M([3, 12, 15, 4])), fr(M([0, 12, 9, 1])), fr('0'), fr('0')])
    for t_ in (0, 1024, 2048, 3072, 4096, 6144):
        r = plain[t_, 0]
        print('   sample %4d: channel 0 %+.4f of its input, channel 1 %+.4f' % (t_, y[t_, 0] / r, y[t_, 1] / r))
    print('   (frame 1: -3/8 and 1/8; frame 2 goes from those to 0 and 7/8 across its output; frame 3: none)')

def timing():
    t = w.t44()
    for first in (2048, 1024, 512, 256, 128):
        sizes = [first] + [n for n in (1024, 512, 256, 128) if n < first][:0]
        rest = 2048 - first
        while rest:
            n = min(first, rest)
            sizes.append(n)
            rest -= n
        subs = [w.stereo_subframe(n, RATE, transmit=(0, 0)) for n in sizes]
        b = w.stereo_frame(subs, sizes)
        y = w.decode(t, w.packets(t, [w.frame(t, b)] + [w.frame(t, w.SILENT)] * 4, tail=1))
        print('first subframe %4d: Windows gives %d samples from 5 frames (5 x 2048 less %d: half the frame and half '
              'the first subframe is %d)' % (first, len(y), 5 * 2048 - len(y), 1024 + first // 2))
    for want in ((44100, 2, 16, 128000), (48000, 2, 16, 192000), (44100, 6, 16, 256000)):
        tt = w.find(*want)
        for secs in (1.1, 1.37, 1.61):
            x = w.signal(tt.rate, tt.channels, secs, bits=tt.bits)
            pk = w.encode(tt, x)
            ref = w.decode(tt, pk)
            fs = w.frames(tt, pk)
            L = w.frame_len_field(tt)
            import wmapro_model as model
            f = model.Fmt(tt.rate, tt.channels, tt.bits, tt.flags, tt.block_align)
            d = model.Decoder(f)
            for _, bb in fs:
                d.frame(bb[L:])
            F = f.frame_len
            last = max(s[-1] for s in d.subs)
            expect = len(fs) * F - F - d.skip[1] + (F - last) // 2
            print('%s %.2f s: Windows %d samples, input %d; frames x F - F - end skip + (F - longest last)/2 = %d' % (
                tt, secs, len(ref), len(x), expect))

def rates():
    for rate, flags in ((8000, 0xe0), (11025, 0xe0), (16000, 0xe0), (22050, 0xe0), (32000, 0xe0), (44100, 0xe0),
                        (48000, 0xe0), (88200, 0xe0), (96000, 0xe0), (192000, 0xe0), (44100, 0xe2), (44100, 0xe4),
                        (44100, 0xe6)):
        t = w.Made(rate, 2, flags)
        F = w.frame_len(rate, flags)
        nb = len(w.band_offsets(F, rate)) - 1
        hits = []
        for k in range(nb - 3, nb + 4):
            s = '000' + '10' + '10' + '1' + '0' * w.num_vec_bits(F) * 2 + '000000' + '000' + '00'
            s += w.dpcm([0] * k) * 2 + w.coefs([(1, 1)], F)
            b = w.tile_code([F], F) + '0' + '00000000' + '0' + s + '1'
            silent = '1' + '0' + '0' + '00000000' + '0' + '000' + '10' + '00' + '1'
            y = w.decode(t, w.packets(t, [w.frame(t, silent), w.frame(t, b)] + [w.frame(t, silent)] * 2, tail=1))
            y0 = w.decode(t, w.packets(t, [w.frame(t, silent)] * 4, tail=1))
            if len(y) == len(y0):
                hits.append(k)
        print('%6d Hz, options 0x%02x: frame %d (src/wmapro.c), its bands: the frame parses with %s scale factors '
              '(src/wmapro.c: %d)' % (rate, flags, F, hits, nb))

if __name__ == '__main__':
    what = sys.argv[1] if len(sys.argv) > 1 else ''
    funcs = {'framing': framing, 'header': header, 'closing': closing, 'escapes': escapes, 'fields': fields,
             'transforms': transforms, 'lfe': lfe, 'postproc': postproc, 'timing': timing, 'rates': rates}
    if what not in funcs:
        sys.exit(__doc__)
    funcs[what]()
