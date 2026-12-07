# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Where WMA 1 differs from WMA 2, measured from Windows' decoder (tools/wmaprobe).

WMA 1 frames (format 0x160, a frame-long block to a packet) are built as the
WMA 2 probes build superframes, and each finding is printed next to the rule
src/wma.c follows (wmalib.Format states it):

  bands    the exponent band count (the count that makes a frame parse
           cleanly) and each band's bins (all coded bins at level 1, one
           band's exponent 8 lower: its bins come out at 10^(-8/16)), at
           eleven rates; and whether the last band's exponent counts in the
           maximum when the band holds no coded bins (raised by 8, every bin
           drops by 10^(-8/16) if it does)
  first    the first exponent's width: odd values in 2 to 8 bits, then a
           band 8 higher; only the right width parses with band 0 at 10^(-8/16)
  limit    the first and last bins a coefficient can be coded at (an escape
           to bin B, with or without an end of block after it) with VLC or
           LSP exponents and with or without noise coding; and whether the
           bins below the first are silent or noise
  scale    a level-1 coefficient's size against block size and gain
  align    stereo: whether channel 1's coefficients start where channel 0's
           end or on the frame's next byte
  noise    the high bands: each noise flag alone set, which bins fill with
           noise, at six rates
Usage: wma1.py bands|first|limit|scale|align|noise
"""
import math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmalib as w

def fmt1(rate, ch, bitrate, flags=0x01):
    return w.Format(rate, ch, bitrate, flags, version=1)

def clean_after(fmt, pcm):
    return len(pcm) >= 3 * fmt.frame_len and float(np.abs(pcm[2 * fmt.frame_len:3 * fmt.frame_len]).max()) == 0

def three(fmt, nb, nh, first=21):
    """Whether a frame with nb flat exponents, nh noise flags and levels 1 at the first coded bin and 3 and 9 past it
    parses cleanly."""
    c = fmt.codes()
    b = {'size': 0, 'coded': (1,), 'gain': 60, 'noise': '0' * nh, 'exps': [first] * nb,
         'coef': c.coef(0, 1) + c.coef(2, 1) + c.coef(5, 1) + c.eob}
    pcm = w.run(fmt, [b])
    if not clean_after(fmt, pcm):
        return False
    cc = w.block_coefs(fmt, pcm, [b], 0, scale=fmt.unit(0))
    s = fmt.coef_start
    nz = list(np.nonzero(np.abs(cc) > 0.3)[0])
    return nz == [s, s + 3, s + 9] and all(abs(cc[i] - 1) < 0.1 for i in nz)

def bands():
    for rate in (8000, 11025, 12000, 16000, 22050, 23980, 23990, 24000, 32000, 44100, 48000):
        fmt = fmt1(rate, 1, 2 * rate)
        pb, nh = len(fmt.bands(0)), len(fmt.high_bands(0))
        counts = [nb for nb in range(pb - 3, pb + 4) if three(fmt, nb, nh)]
        c = fmt.codes()
        cs, ce = fmt.coef_start, fmt.coef_end(0)
        coef = ''.join(c.coef(0, 1) for _ in range(ce - cs))  # level 1 at every coded bin, which ends the block
        ours, pos = [], 0
        for s in fmt.bands(0):
            ours.append((max(pos, cs), min(pos + s, ce) - 1))
            pos += s
        nb = counts[0] if len(counts) == 1 else pb
        got, empty = [], 0
        for j in range(nb):
            exps = [20] * nb
            exps[j] = 12
            b = {'size': 0, 'coded': (1,), 'gain': 60, 'noise': '0' * nh, 'exps': exps, 'coef': coef}
            pcm = w.run(fmt, [b])
            cc = w.block_coefs(fmt, pcm, [b], 0, scale=fmt.unit(0))[cs:ce]
            low = np.nonzero(np.abs(cc - 10 ** -0.5) < 0.12)[0] + cs
            ok = len(low) + int(np.sum(np.abs(cc - 1) < 0.12)) == ce - cs
            got.append((int(low[0]), int(low[-1])) if len(low) and ok else None if ok else 'unclean')
            empty += got[-1] is None
        same = [g for g, o in zip(got, ours) if g is not None] == [o for o in ours if o[0] <= o[1]][:len(
            [g for g in got if g is not None])]
        line = '%5d Hz, %4d-bin blocks: %d bands parse (src/wma.c: %d); band bins %s src/wma.c\'s' % (
            rate, fmt.n(0), nb if len(counts) == 1 else -1, pb, 'as' if same else 'NOT as')
        if empty:  # bands without coded bins: does the last one's exponent count in the maximum?
            exps = [20] * (nb - 1) + [28]
            b = {'size': 0, 'coded': (1,), 'gain': 60, 'noise': '0' * nh, 'exps': exps, 'coef': coef}
            pcm = w.run(fmt, [b])
            m = float(np.median(w.block_coefs(fmt, pcm, [b], 0, scale=fmt.unit(0))[cs:ce]))
            line += '; %d band(s) past the coded bins, the last one\'s exponent %s in the maximum (bins at %.3f)' % (
                empty, 'counts' if abs(m - 10 ** -0.5) < 0.05 else 'does not count', m)
        print(line)

def first():
    for rate in (8000, 22050, 44100):
        fmt = fmt1(rate, 1, 2 * rate)
        nb, nh = len(fmt.bands(0)), len(fmt.high_bands(0))
        c = fmt.codes()
        widths = []
        for width in range(2, 9):
            ok = True
            for v in ((1 << width) - 1, (1 << (width - 1)) + 1):  # odd: a misread can't end in a zero bit
                b = {'size': 0, 'coded': (1,), 'gain': 60, 'noise': '0' * nh,
                     'expbits': format(v, '0%db' % width) + w.SF[8 + 60] + w.SF[60] * (nb - 2),
                     'coef': c.coef(0, 1) + c.eob}
                pcm = w.run(fmt, [b])
                cc = w.block_coefs(fmt, pcm, [b], 0, scale=fmt.unit(0))
                nz = list(np.nonzero(np.abs(cc) > 0.1)[0])
                if not clean_after(fmt, pcm) or nz != [fmt.coef_start] or abs(cc[nz[0]] - 10 ** -0.5) > 0.03:
                    ok = False
                    break
            if ok:
                widths.append(width)
        print('%5d Hz: the first exponent parses in %s bits (src/wma.c: 5)' % (rate, widths))

def limit():
    for rate, br, flags in ((44100, 64000, 0x01), (44100, 16000, 0x01), (44100, 64000, 0x00), (44100, 16000, 0x00),
                            (16000, 16000, 0x01), (22050, 64000, 0x01)):
        fmt = fmt1(rate, 1, br, flags)
        nh = len(fmt.high_bands(0))
        c = fmt.codes()
        cs, ce = fmt.coef_start, fmt.coef_end(0)
        exps = {'expbits': '0' * 37} if fmt.lsp else {'exps': [20] * len(fmt.bands(0))}
        def coefs(coef):
            b = dict(exps, size=0, coded=(1,), gain=60, noise='0' * nh, coef=coef)
            pcm = w.run(fmt, [b])
            return clean_after(fmt, pcm), w.block_coefs(fmt, pcm, [b], 0)
        # the floor a coefficient must stand above: ten times the noise of the same frame without coefficients
        # (smoothed over 17 bins), or without noise coding a ten-thousandth of the largest
        _, quiet = coefs(c.eob)
        local = np.sqrt(np.convolve(quiet ** 2, np.ones(17) / 17, mode='same'))
        def parses(B, eob):
            ok, cc = coefs(c.escape(fmt, 60, 20, B - cs) + (c.eob if eob else ''))
            floor = 10 * local if fmt.noise else 1e-4 * np.abs(cc).max()
            return ok and list(np.nonzero(np.abs(cc) > floor)[0]) == [B]
        last = [B for B in range(fmt.ncoef(0) - 6, fmt.ncoef(0) + 2) if parses(B, True)]
        alone = [B for B in range(fmt.ncoef(0) - 6, fmt.ncoef(0) + 2) if parses(B, False)]
        below = w.rms(quiet[:cs]) / fmt.unit(0)
        print('%-42s %s%s: the first coefficient lands at bin %s (src/wma.c: %d); the last codable bin %s, and the one '
              'that needs no end of block %s (src/wma.c: %d); bins below the first: %s' % (
                  fmt, 'LSP' if fmt.lsp else 'VLC', ', noise' if fmt.noise else '',
                  cs if parses(cs, True) else 'NOT %d' % cs, cs, last[-1] if last else None, alone, ce - 1,
                  'noise' if below > 1e-6 else 'silent'))

def scale():
    for rate in (8000, 22050, 44100):
        fmt = fmt1(rate, 1, 2 * rate)
        nh = len(fmt.high_bands(0))
        c = fmt.codes()
        n = fmt.n(0)
        for gain in (40, 60, 80):
            b = {'size': 0, 'coded': (1,), 'gain': gain, 'noise': '0' * nh, 'exps': [20] * len(fmt.bands(0)),
                 'coef': c.coef(5, 1) + c.eob}
            pcm = w.run(fmt, [b])
            v = w.block_coefs(fmt, pcm, [b], 0)[fmt.coef_start + 5] / (10 ** (gain / 20) / 32768)
            print('%5d Hz, %4d-bin blocks, gain %d: a level-1 coefficient is %.6f / sqrt(n/2) = %.6f / (n/2)' % (
                rate, n, gain, v * math.sqrt(n / 2), v * n / 2))

def align():
    fmt = fmt1(44100, 2, 128000)
    c = fmt.codes()
    nb = len(fmt.bands(0))
    out = []
    for k in range(1, 9):
        c0 = c.coef(0, 1) * k + c.eob
        c1 = c.coef(2, 1) + c.eob
        res = []
        for padded in (True, False):
            b = {'size': 0, 'coded': (1, 1), 'ms': 0, 'gain': 60, 'exps': [20] * nb, 'exps2': [20] * nb}
            if padded:  # wmalib starts channel 1 on a byte, as src/wma.c reads it
                b.update(coef=c0, coef2=c1)
            else:
                b.update(coef=c0 + c1, coef2='')
            pcm = w.run(fmt, [b])
            a0 = w.block_coefs(fmt, pcm, [b], 0, ch=0, scale=fmt.unit(0))
            a1 = w.block_coefs(fmt, pcm, [b], 0, ch=1, scale=fmt.unit(0))
            s = fmt.coef_start
            ok = clean_after(fmt, pcm) and list(np.nonzero(np.abs(a0) > 0.3)[0]) == list(range(s, s + k)) and \
                list(np.nonzero(np.abs(a1) > 0.3)[0]) == [s + 2]
            res.append(ok)
        # where channel 0's coefficients end: the header and channel 0's exponents (channel 1 left out, so nothing
        # pads), channel 1's exponents, channel 0's coefficients
        bits = len(w.block_bits(fmt, dict(b, coded=(1, 0), coef=c0), 0, first=True)) + len(w.exp_bits(b['exps2'],
                                                                                                    version=1))
        out.append('channel 0 ends at bit %d: %s' % (bits, 'on the next byte' if res == [True, False] else
                                                     'right after' if res == [False, True] else
                                                     'either' if all(res) else 'NEITHER'))
    print('stereo, channel 1\'s coefficients parse when they start (src/wma.c: on the next byte):\n  ' +
          '\n  '.join(out))

def noise():
    for rate, br in ((16000, 16000), (22050, 20000), (24000, 96000), (24000, 16000), (32000, 16000), (44100, 16000)):
        fmt = fmt1(rate, 1, br)
        hb = fmt.high_bands(0)
        c = fmt.codes()
        got = []
        for j in range(len(hb)):
            flags = ''.join('1' if i == j else '0' for i in range(len(hb)))
            b = {'size': 0, 'coded': (1,), 'gain': 60, 'noise': flags + format(60 + 19, '07b'),
                 'exps': [20] * len(fmt.bands(0)), 'coef': c.eob}
            pcm = w.run(fmt, [b])
            cc = w.block_coefs(fmt, pcm, [b], 0, scale=fmt.unit(0))
            loud = np.nonzero(np.abs(cc) > 0.3)[0]
            got.append((int(loud[0]), int(loud[-1]) - int(loud[0]) + 1) if clean_after(fmt, pcm) and len(loud) else
                       None)
        # noise fills a band but not every bin of it comes out above the threshold: compare where they lie
        same = all(g and g[0] >= a and g[0] + g[1] <= a + s and g[1] > s / 2 for g, (a, s) in zip(got, hb))
        print('%-42s high bands (first bin, size) %s; the noisy bins of each flag: %s, %s' % (
            fmt, hb, got, 'within them' if same else 'NOT within them'))

if __name__ == '__main__':
    what = sys.argv[1] if len(sys.argv) > 1 else ''
    funcs = {'bands': bands, 'first': first, 'limit': limit, 'scale': scale, 'align': align, 'noise': noise}
    if what not in funcs:
        sys.exit(__doc__)
    funcs[what]()
