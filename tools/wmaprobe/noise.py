# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA noise coding, measured from Windows' decoder (tools/wmaprobe).

  hgain    walks the code of the noise bands' level differences: two noise
           bands, the first's level in 7 bits, the second's as a codeword; a
           prefix is a codeword when the frame then decodes cleanly (the
           coded bins keep their small noise) and the second band's level is
           a whole number of dB from the first's -> results/hgain.json
  layout   the high bands of every block size: how many flag bits make a
           frame parse cleanly, against the layout src/wma.c computes
  levels   how loud the noise is and what it scales with
Usage: noise.py hgain|layout|levels [--out DIR]
"""
import json, math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmalib as w

def v7(v):
    return format(v + 19, '07b')  # a channel's first noise level: 7 bits, less 19 (dB)

FMT = w.Format(44100, 2, 32000)  # code table C, noise coding, high bands 819-884-1116-1440-1864 in a long block

def flat(fmt, k):
    return [36] * len(fmt.bands(k))

def regions(cc, edges):
    return [w.rms(cc[a:b]) for a, b in zip(edges[:-1], edges[1:])]

# ---------------------------------------------------------------------------

def hgain(out):
    fmt, c = FMT, FMT.codes()
    u = fmt.unit(0)
    edges = [0, 819, 884, 1116, 1440, 1864]

    def levels(noise):
        b = {'size': 0, 'coded': (1, 0), 'gain': 60, 'noise': noise, 'exps': flat(fmt, 0), 'coef': c.eob}
        return regions(w.block_coefs(fmt, w.run(fmt, [b]), [b], 0, scale=u), edges)

    base = w.db(levels('0100' + v7(0))[2])  # the second band alone, at level 0
    print('second band alone at level 0: %.2f dB' % base)
    codes, probes = {}, [0]

    def walk(p):
        if len(p) > 16:
            return
        if p:
            probes[0] += 1
            r = levels('1100' + v7(20) + p)
            if all(abs(r[i] / 0.0204 - 1) < 0.25 for i in (0, 3, 4)) and r[1] > 0 and r[2] > 0:
                d = w.db(r[2]) - (base + 20)  # against the second band at the first one's level
                if abs(d - round(d)) < 0.05 and abs(d) < 40:
                    codes[p] = int(round(d))
                    return
        walk(p + '0')
        walk(p + '1')

    walk('')
    kraft = sum(2.0 ** -len(k) for k in codes)
    print('%d codewords (differences %d to %d), Kraft sum %.4f, %d decodes' % (
        len(codes), min(codes.values()), max(codes.values()), kraft, probes[0]))
    json.dump(codes, open(os.path.join(out, 'hgain.json'), 'w'))

# ---------------------------------------------------------------------------

LAYOUT_FORMATS = [(44100, 2, 32000, 0x1f), (44100, 2, 20000, 0x0f), (48000, 2, 24000, 0x1f), (32000, 2, 32000, 0x1f),
                  (22050, 2, 20000, 0x1f), (22050, 2, 16000, 0x1f), (16000, 2, 16000, 0x1f), (16000, 2, 24000, 0x1f),
                  (11025, 2, 12000, 0x0f), (8000, 2, 8000, 0x0f), (8000, 2, 10000, 0x0f), (22050, 1, 16000, 0x0f)]

def layout(out):
    for f in LAYOUT_FORMATS:
        fmt = w.Format(*f)
        c = fmt.codes()
        line = []
        for k in range(fmt.nb_sizes):
            pred = fmt.high_bands(k)
            found = []
            for nh in range(12):
                blocks = w.frames_of(fmt, {'size': k, 'coded': (1,) + (0,) * (fmt.channels - 1), 'gain': 60,
                                           'noise': '0' * nh, 'exps': flat(fmt, k), 'coef': c.coef(0, 1) + c.eob})
                cc = w.block_coefs(fmt, w.run(fmt, blocks), blocks, 0, scale=fmt.unit(k))
                if abs(cc[0] - 1) < 0.1 and np.abs(cc[1:]).max() < 0.1:
                    found.append(nh)
            line.append('%d: %s%s' % (fmt.n(k), found, '' if found == [len(pred)] else ' (expected %d)' % len(pred)))
        print('%-34s from %4.0f Hz, high bands %s' % (fmt, fmt.rate * 0.5 * fmt.high, '; '.join(line)))

# ---------------------------------------------------------------------------

def levels(out):
    fmt, c = FMT, FMT.codes()
    hg = w.hgain_code()
    four = '1111' + v7(0) + hg[0] * 3  # all four high bands as noise at level 0

    def frames(k, count=12, **kw):
        b = {'size': k, 'coded': (1, 0), 'gain': 60, 'noise': '0' * len(fmt.high_bands(k)), 'exps': flat(fmt, k),
             'coef': c.eob}
        b.update(kw)
        per = fmt.frame_len // fmt.n(k)
        blocks = []
        for i in range(count * per):
            blocks.append(dict(b) if i % per == 0 else dict(b, exps=None))
        return blocks

    def gather(blocks, k, lo, hi, ch=0, gain=60):
        pcm = w.run(fmt, blocks, tail=1)
        x = [w.block_coefs(fmt, pcm, blocks, i, ch, scale=fmt.unit(k, gain))[lo:hi] for i in range(len(blocks))]
        return np.concatenate(x)

    print('Noise in coded bins with no coefficient (level 0), in units of a level-1 coefficient:')
    x = gather(frames(0), 0, 0, 1864)
    print('  RMS %.5f, peak %.5f, kurtosis %.2f over %d bins (a triangle over +-0.05 has 0.0204, 0.05, 2.40)' % (
        w.rms(x), np.abs(x).max(), np.mean(x ** 4) / np.mean(x ** 2) ** 2, len(x)))
    print('Noise bands at level 0 (flat exponents), in units of a level-1 coefficient at gain 60:')
    for k in range(fmt.nb_sizes):
        hb = fmt.high_bands(k)
        for gain in (60, 30):
            blocks = frames(k, 6, gain=gain, noise=four)
            x = gather(blocks, k, hb[0][0], fmt.ncoef(k), gain=gain) * 10 ** ((gain - 60) / 20)
            print('  block %4d, gain %d: RMS %.6f (0.0204 / 0.02 / 1000 = 0.00102: the gain does not enter)' % (
                fmt.n(k), gain, w.rms(x)))
    print('A noise band scaled by sqrt(P / Plast), P a band\'s mean square exponent, Plast the last noise band\'s:')
    e = flat(fmt, 0)
    e[-1] = 44  # the exponent band holding high band 3 (and the bins above the limit) 10 dB up
    hbe = [819, 884, 1116, 1440, 1864]
    for label, noise in (('band 0 alone', '1000' + v7(0)), ('bands 0 and 3', '1001' + v7(0) + hg[0]),
                         ('bands 0 and 2', '1010' + v7(0) + hg[0])):
        blocks = frames(0, 4, exps=e, noise=noise)
        pcm = w.run(fmt, blocks, tail=1)
        x = np.array([w.block_coefs(fmt, pcm, blocks, i, scale=fmt.unit(0)) for i in range(len(blocks))])
        r = [w.db(w.rms(x[:, a:b])) for a, b in zip(hbe[:-1], hbe[1:])]
        print('  %-14s high bands at %s dB' % (label, ' '.join('%.1f' % v for v in r)))
    print('  (band 0 is 10 dB below the largest exponent: alone -70 dB; with band 3 as the last -80; with band 2,')
    print('   as low as itself, -70 again)')
    print('Each channel\'s first level is 7 bits (not a difference from the other channel\'s):')
    for label, vals in (('7 bits', v7(0) + v7(10)), ('difference', v7(0) + hg[10])):
        b = {'size': 0, 'coded': (1, 1), 'gain': 60, 'exps': flat(fmt, 0), 'noise': '1000' + '0001' + vals,
             'coef': c.coef(0, 1) + c.eob, 'coef2': c.coef(0, 1) + c.eob}
        pcm = w.run(fmt, [b])
        r = [w.db(w.rms(w.block_coefs(fmt, pcm, [b], 0, ch, scale=fmt.unit(0))[1440:1864])) for ch in (0, 1)]
        print('  %-10s channel 1\'s band 3 at %.1f dB (level 10: -50)' % (label, r[1]))
    print('A noise band\'s bins leave the coefficients\' run positions (band 0, 65 bins, as noise):')
    for pos, eob in ((1797, True), (1798, False), (1799, False)):  # the last position needs no end of block
        b = {'size': 0, 'coded': (1, 0), 'gain': 60, 'exps': flat(fmt, 0), 'noise': '1000' + v7(0),
             'coef': c.escape(fmt, 60, 20, pos) + (c.eob if eob else '')}
        cc = w.block_coefs(fmt, w.run(fmt, [b]), [b], 0, scale=fmt.unit(0) * 20)
        big = [int(i) for i in np.nonzero(np.abs(cc) > 0.5)[0]]
        print('  run position %d: coefficient at bin %s' % (pos, big or 'none (the frame is damaged)'))
    print('Above the limit: noise at the exponent of the last bin below it (32 kHz: a band edge at 1984):')
    f32 = w.Format(32000, 2, 32000)
    nb = len(f32.bands(0))
    for raised in (nb - 1, nb - 2):
        e = [36] * nb
        e[raised] = 44
        b = {'size': 0, 'coded': (1, 0), 'gain': 60, 'exps': e, 'noise': '00', 'coef': f32.codes().eob}
        cc = w.block_coefs(f32, w.run(f32, [b]), [b], 0, scale=f32.unit(0))
        print('  exponent band %d raised: bins 1864-1984 %.4f, 1984-2048 %.4f' % (raised, w.rms(cc[1864:1984]),
                                                                                    w.rms(cc[1984:2048])))
    print('  (0.020 at the largest exponent, 0.0063 10 dB below: both follow band %d, which holds bin 1863)' % (nb - 2))
    print('Mid/side: the two channels\' noise is independent (L and R each get both):')
    cs = FMT.codes(side=True)
    for ms in (1, 0):
        blocks = frames(0, 6, coded=(1, 1), ms=ms, noise='0001' + '0001' + v7(0) + v7(0), coef2=cs.eob if ms else c.eob)
        r = [w.rms(gather(blocks, 0, 0, 1440, ch)) for ch in (0, 1)]
        print('  mid/side %d: coded bins L %.4f R %.4f (sqrt 2 x 0.0204 = 0.0289 with mid/side)' % (ms, r[0], r[1]))
    print('LSP exponents: the noise is twice as strong (8 kHz mono 5 kbit/s):')
    f8 = w.Format(8000, 1, 5000, 0x26)
    bits, book = w.lsp_book()
    codes = [1 << (b - 1) for b in bits]
    curve = lsp_curve(book, codes, f8.frame_len)
    blocks = [{'size': 0, 'coded': (1,), 'gain': 60, 'noise': '0' * len(f8.high_bands(0)),
               'expbits': ''.join(format(cc, '0%db' % b) for cc, b in zip(codes, bits)), 'coef': f8.codes().eob}] * 12
    pcm = w.run(f8, blocks, tail=1)
    x = np.array([w.block_coefs(f8, pcm, blocks, i, scale=f8.unit(0)) for i in range(12)])
    nc = f8.ncoef(0)
    print('  coded bins %.4f, above the limit %.4f of the exponent (0.0408: a triangle over +-0.1)' % (
        w.rms(x[:, :nc] / curve[:nc]), w.rms(x[:, nc:] / curve[nc - 1])))

def lsp_curve(book, codes, n):
    x = [book[i][c] for i, c in enumerate(codes)]
    wc = np.cos(np.arange(n) * np.pi / n)
    a = np.prod([(wc - v) ** 2 for v in x[0::2]], axis=0)
    b = np.prod([(wc - v) ** 2 for v in x[1::2]], axis=0)
    e = ((1 + wc) * a + (1 - wc) * b) ** -0.25
    return e / e.max()

if __name__ == '__main__':
    args = sys.argv[1:]
    what = args[0] if args and not args[0].startswith('--') else 'levels'
    {'hgain': hgain, 'layout': layout, 'levels': levels}[what](w.results_dir(args))
