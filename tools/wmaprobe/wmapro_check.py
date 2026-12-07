# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's WMA Pro decoder against Windows' (tools/wmaprobe): build/wmaprotest.dll and Windows' decoder on the same packets.

  types    every type Windows' encoder offers (the low bit rate ones excepted: lbr6.py and lbr7.py check those)
           on a 2-second test signal: each channel's SNR, the lengths, damaged frames
  crafted  random crafted streams (random subframe layouts, aligned or not, coefficients, mid/side, post-processing
           matrices) at every encode option's setting, sample rates from 8 to 192 kHz, and 1, 2, 5, 6 and 8 channels
  music    real music through Windows' encoder at 128, 192 and 256 kbit/s: --dir DIR (default the user's Music
           folder), --count N tracks, 30 s each; only counts and statistics are printed, never names
Usage: wmapro_check.py types|crafted|music [--dir DIR] [--count N]
"""
import math, os, random, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as w

def compare(t, pk):
    ref = w.decode(t, pk)
    y, dmg = w.ours(t, pk)
    return min(w.snr(ref, y)) if len(ref) and len(y) else -999, len(y), len(ref), dmg

def types():
    rows = []
    for t in w.types():
        if t.adv:
            continue
        x = w.signal(t.rate, t.channels, 2, bits=t.bits, seed=t.index + 3)
        s, ny, nr, dmg = compare(t, w.encode(t, x))
        ok = s > 110 and ny == nr and not dmg
        rows.append((ok, s))
        if not ok:
            print('%s: ours %d / Windows %d samples, %d damaged, lowest channel SNR %.1f dB' % (t, ny, nr, dmg, s),
                  flush=True)
    print('%d types: %d the same (every channel above 110 dB, same length, nothing damaged); lowest SNR %.1f dB, '
          'median %.1f dB' % (len(rows), sum(ok for ok, _ in rows), min(s for _, s in rows),
                              sorted(s for _, s in rows)[len(rows) // 2]))

def crafted_frame(rate, ch, flags, rng, aligned=True, post=False):
    F = w.frame_len(rate, flags)
    lmax = (flags & 0x38) >> 3
    sizes_ok = [F >> i for i in range(lmax + 1)]
    sizes, at = [], 0
    while at < F:
        n = rng.choice([n for n in sizes_ok if at + n <= F and (at % n == 0 or not aligned)])
        sizes.append(n)
        at += n
    s = w.tile_code(sizes, F, 1 << lmax)
    if ch > 1:
        if post and rng.random() < 0.5:
            s += '11' + ''.join(format(rng.randrange(16), '04b') for _ in range(ch * ch))
        else:
            s += '0'
    if flags & 0x80:
        s += format(rng.randrange(256), '08b')
    s += '0'
    for idx, n in enumerate(sizes):
        nb = len(w.band_offsets(n, rate)) - 1
        s += '000' if ch > 1 else '00'
        if ch == 2:
            s += '01' if rng.random() < 0.5 else '10'
        elif ch > 2:
            s += '1' * ch + '0'
        s += '1' * ch + '1' + '0' * w.num_vec_bits(n) * ch + format(rng.randrange(-8, 8) & 63, '06b')
        if ch > 1:
            s += '000' + '0' * ch
        for c in range(ch):
            s += w.dpcm([0] * nb) if idx == 0 else '0'
        for c in range(ch):
            co, b = [], 0
            while True:
                b += rng.randrange(0, 40)
                if b >= n:
                    break
                co.append((b, rng.choice((1, -1, 2, -3, 5))))
                b += 1
            s += w.coefs(co, n)
    return s + '1'

def crafted():
    cases = [(44100, 2, f) for f in (0xe0, 0x60, 0x58, 0x50, 0x48, 0x40, 0xe2, 0xe4, 0xe6)] + \
            [(r, 2, 0xe0) for r in (8000, 11025, 16000, 22050, 24000, 32000, 88200, 96000, 192000)] + \
            [(48000, c, 0xe0) for c in (1, 5, 6, 8)]
    bad = 0
    for rate, ch, flags in cases:
        for aligned, post in ((True, False), (False, False), (True, True)):
            if post and ch < 2:
                continue
            t = w.Made(rate, ch, flags)
            rng = random.Random(rate + ch + flags)
            fs = [w.frame(t, crafted_frame(rate, ch, flags, rng, aligned, post)) for _ in range(6)]
            fs += [w.frame(t, crafted_frame(rate, ch, flags, random.Random(99), aligned, False))] * 2
            try:
                s, ny, nr, dmg = compare(t, w.packets(t, fs, tail=1))
            except RuntimeError as e:
                print('%-38s Windows refuses it: %s' % (t, e))
                break
            ok = s > 110 and ny == nr and not dmg
            bad += not ok
            print('%-38s %-9s %-14s ours %6d / Windows %6d samples, %d damaged, lowest SNR %.1f dB%s' % (
                t, 'aligned' if aligned else 'unaligned', 'post-processing' if post else '', ny, nr, dmg, s,
                '' if ok else '  <-- NOT THE SAME'), flush=True)
    print('%d not the same' % bad)

def music(args):
    d = args[args.index('--dir') + 1] if '--dir' in args else os.path.join(os.path.expanduser('~'), 'Music')
    count = int(args[args.index('--count') + 1]) if '--count' in args else 10
    files = []
    for dp, dn, fn in os.walk(d):
        files += [os.path.join(dp, f) for f in fn if f.lower().endswith(('.mp3', '.m4a', '.flac', '.wav', '.wma'))]
    random.seed(7)
    pick = random.sample(files, min(count, len(files)))
    snrs, unread = [], 0
    for path in pick:
        x = w.read_file(path, 44100, 2, 30)
        if x is None or len(x) < 44100:
            unread += 1
            continue
        for kb in (128000, 192000, 256000):
            t = w.find(44100, 2, 16, kb)
            snrs.append(compare(t, w.encode(t, x)))
    print('%d tracks (%d unreadable), %d streams: lowest SNR %.1f dB, median %.1f; lengths the same in %d, '
          'damaged frames in %d' % (len(pick), unread, len(snrs), min(s for s, *_ in snrs),
                                    sorted(s for s, *_ in snrs)[len(snrs) // 2], sum(a == b for _, a, b, _ in snrs),
                                    sum(1 for *_, dm in snrs if dm)))

if __name__ == '__main__':
    what = sys.argv[1] if len(sys.argv) > 1 else ''
    if what == 'types':
        types()
    elif what == 'crafted':
        crafted()
    elif what == 'music':
        music(sys.argv[2:])
    else:
        sys.exit(__doc__)
