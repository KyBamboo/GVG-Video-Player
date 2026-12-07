# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walk WMA's run/level codes out of Windows' decoder (tools/wmaprobe).

Each probe is one frame-long block whose coefficients are the bits under
test, between silent blocks. Starting from the empty prefix, a prefix is
  - a run/level codeword when, followed by either sign bit and then the same
    junk, the two decodes differ in exactly one coefficient, the lowest one
    there, by opposite values: its position is the run, its size the level
    (in units of the first, shortest codeword, which is level 1);
  - the end of the block when the block comes out silent whatever follows;
  - the escape when a level (in the gain's width, 9 bits at gain 60) and a
    position in plain bits after it give that coefficient;
and otherwise both of its extensions are tried. A complete code has a Kraft
sum of exactly 1.

The six codes, measured in the formats below (the bit rate chooses them; the
side code serves channel 1 of mid/side blocks): results/codes_a0.json ...
Usage: codes.py [--out DIR] [--only a0,c1]
"""
import json, os, random, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmalib as w

TABLES = {  # name: (bit rate, channel); 44.1 kHz stereo
    'a0': (128000, 0), 'a1': (128000, 1), 'b0': (48000, 0), 'b1': (48000, 1), 'c0': (36000, 0), 'c1': (36000, 1)}
JUNK = ''.join(random.Random(7).choice('01') for _ in range(64))

def walk_code(bitrate, ch):
    fmt = w.Format(44100, 2, bitrate)
    nb = len(fmt.bands(0))
    probes = [0]

    def go(bits):
        probes[0] += 1
        b = {'size': 0, 'coded': (1, 0) if ch == 0 else (0, 1), 'ms': ch, 'gain': 60, 'exps': [36] * nb,
             'coef': bits if ch == 0 else '', 'coef2': bits if ch == 1 else ''}
        pcm = w.run(fmt, [b])
        # (mid/side: with only the side coded, channel 0 carries it as it is)
        return w.coefs_at(pcm, 0, fmt.frame_len), float(np.abs(pcm[:fmt.frame_len]).max())

    def diff_one(a, b):
        tol = 1e-3 * max(np.abs(a).max(), np.abs(b).max(), 1e-30)  # float output: good to about 1e-6
        d = np.nonzero(np.abs(a - b) > tol)[0]
        if len(d) != 1:
            return None
        k = int(d[0])
        if abs(a[k] + b[k]) > 1e-3 * abs(a[k]) or abs(a[k]) <= tol:
            return None
        return k, float(a[k])

    codes, notes, unit = {}, {}, [None]
    eob = [None]

    def walk(p):
        if len(p) > 26:
            notes[p] = 'too deep'
            return
        if p and eob[0] is None and len(p) <= 10:
            if go(p + '0' + JUNK)[1] == 0 and go(p + '1' + JUNK)[1] == 0:
                eob[0] = p
                codes[p] = 'eob'
                return
        x = diff_one(go(p + '0' + JUNK)[0], go(p + '1' + JUNK)[0]) if p else None
        if x:
            if unit[0] is None:
                unit[0] = abs(x[1])
            level = abs(x[1]) / unit[0]
            codes[p] = [x[0], int(round(level))]
            if abs(level - round(level)) > 0.01:
                notes[p] = 'level %.3f' % level
            return
        if len(p) >= 3:  # the escape: level 5, at position 37
            head = p + format(5, '0%db' % w.gain_bits(60)) + format(37, '0%db' % fmt.frame_bits)
            x = diff_one(go(head + '0' + JUNK)[0], go(head + '1' + JUNK)[0])
            if x and x[0] == 37 and unit[0] and abs(abs(x[1]) / unit[0] - 5) < 0.01:
                codes[p] = 'escape'
                return
        walk(p + '0')
        walk(p + '1')

    sys.setrecursionlimit(10000)
    walk('')
    return codes, notes, probes[0]

if __name__ == '__main__':
    args = sys.argv[1:]
    out = w.results_dir(args)
    only = w.opt(args, '--only', ','.join(TABLES)).split(',')
    for name in only:
        bitrate, ch = TABLES[name]
        codes, notes, probes = walk_code(bitrate, ch)
        kraft = sum(2.0 ** -len(c) for c in codes)
        json.dump({'bitrate': bitrate, 'channel': ch, 'codes': codes, 'notes': notes},
                  open(os.path.join(out, 'codes_%s.json' % name), 'w'), indent=0)
        lv = [v for v in codes.values() if isinstance(v, list)]
        print('%s (%d bit/s, %s): %d codewords, max run %d, max level %d, Kraft sum %.6f, %d decodes%s' % (
            name, bitrate, 'side' if ch else 'main', len(codes), max(v[0] for v in lv), max(v[1] for v in lv), kraft,
            probes, ', notes: %s' % notes if notes else ''))
