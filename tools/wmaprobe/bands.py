# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Exponent bands and coefficient limits of every block size (tools/wmaprobe).

For each block size of a format:
  - the band count: a block with B flat exponents and one coefficient parses
    cleanly (that coefficient alone, then silence) only for the right B;
  - the coefficient limit: a coefficient placed by an escape at position k
    needs no end-of-block code after it only at the last position (one short
    and the next block's bits are read as coefficients, one past is an error);
  - the band sizes: exponents rising by one per band and a level-1
    coefficient at every bin up to the limit read each bin's band back
    (10^(1/16) apart); a band index missing in between would be a band of no
    size (none are).
Bands above the last one seen (past the limit) hold no coefficients and are
listed as count only. The formats measured use code table A (and at 16 kHz
noise coding, which is always on there, with no band of it used).
Usage: bands.py [--out DIR] [RATE CHANNELS BITRATE FLAGS ...]
  (default: the formats src/wma_tables.h was made from) -> results/bands_RATE.json
"""
import json, math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmalib as w

FORMATS = [(44100, 2, 128000, 0x0f), (48000, 2, 128000, 0x0f), (32000, 2, 64000, 0x17), (22050, 2, 48000, 0x17),
           (16000, 2, 32000, 0x17), (8000, 2, 16000, 0x17)]

def measure(fmt):
    c = fmt.codes()
    F = fmt.frame_len
    res = {}
    for k in range(fmt.nb_sizes):
        n = fmt.n(k)

        noise = '0' * len(fmt.high_bands(k))  # noise coding on: no band of it used

        def go(exps, coef):
            blocks = w.frames_of(fmt, {'size': k, 'coded': (1, 0), 'gain': 60, 'noise': noise, 'exps': exps,
                                       'coef': coef})
            pcm = w.run(fmt, blocks)
            cc = w.block_coefs(fmt, pcm, blocks, 0)
            end = F // 2 - n // 2 + 2 * n  # the block's last sample
            # (on a damaged frame the decoder may also cut its output short)
            return cc, float(np.abs(pcm[end:]).max()) if len(pcm) > end + F else 1.0

        def clean(cc, after, where):  # (noise coding adds about 2% of a level-1 coefficient everywhere)
            nz = np.nonzero(np.abs(cc) > (0.2 if fmt.noise else 1e-4) * np.abs(cc).max())[0] if np.abs(cc).max() > 0 else []
            return list(nz) == [where] and after == 0

        counts = [nb for nb in range(3, 30) if clean(*go([36] * nb, c.coef(1, 1) + c.eob), 1)]
        if len(counts) != 1:
            print('  %d: band counts that parse %s (not one)' % (n, counts))
            continue
        nb = counts[0]
        top = None
        for pos in range(n - 1, int(n * 0.8), -1):
            if clean(*go([36] * nb, c.escape(fmt, 60, 1, pos)), pos):
                top = pos
                break
        ncoef = top + 1
        cc, _ = go([36 + j for j in range(nb)], c.coef(0, 1) * (ncoef - 1) + c.eob)
        unit = fmt.unit(k)
        idx = [round(nb - 1 + 16 * math.log10(cc[i] / unit)) for i in range(ncoef - 1)]
        sizes, gaps = [], []
        cur, run = idx[0], 0
        if cur != 0:
            gaps.append(0)
        for v in idx:
            if v == cur:
                run += 1
                continue
            if v != cur + 1:
                gaps.append(cur + 1)
            sizes.append(run)
            cur, run = v, 1
        sizes.append(n - sum(sizes))  # the last band seen runs to the block's end
        res[n] = {'count': nb, 'bands': sizes, 'coefs': ncoef, 'last_band': cur, 'gaps': gaps}
        print('  %4d: %2d bands, %d seen %s, %d coefficients%s' % (
            n, nb, len(sizes), sizes, ncoef, ', MISSING BANDS %s' % gaps if gaps else ''))
    return res

if __name__ == '__main__':
    args = sys.argv[1:]
    out = w.results_dir(args)
    rest = [a for a in args if not a.startswith('--') and (args.index(a) == 0 or args[args.index(a) - 1] != '--out')]
    formats = [tuple(int(x, 0) for x in rest[i:i + 4]) for i in range(0, len(rest), 4)] if rest else FORMATS
    for f in formats:
        fmt = w.Format(*f)
        print(fmt, '(code table %s%s)' % (fmt.table, ', noise coding' if fmt.noise else ''))
        res = measure(fmt)
        json.dump({'rate': fmt.rate, 'channels': fmt.channels, 'bitrate': fmt.bitrate, 'flags': fmt.flags,
                   'frame_len': fmt.frame_len, 'blocks': res}, open(os.path.join(out, 'bands_%d.json' % fmt.rate), 'w'))
