# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Video packets (resync markers): random I, P and B frames (intra_check, pcheck, bcheck) cut into packets at random
macroblocks, some with the header extension (mp4vlib.video_packet). Windows against the model (within its IDCT's 1),
and ours against the model exactly.

What it settled:
- the marker: I 17 bits, P 16 + f_code, B 16 + the larger f_code. With both of a B VOP's f_codes 1, an 18-bit marker
  (a minimum of 18 that some descriptions give) loses Windows from there on; --b18 writes those, which ours takes too.
  --delta D makes every marker D bits longer, which Windows doesn't take;
- no prediction across a packet's start: DC/AC from other packets as from outside, vector candidates in other
  packets counted as outside, B frames' vector predictors starting again;
- Windows looks for a marker in a B VOP only before a macroblock it reads bits for: one starting at a macroblock that
  is skipped by its co-located one is found before the next coded one, and two in a row with only such macroblocks
  between them lose it (an empty packet, which no encoder has reason to write). So packets here don't start there.

video_check.py [seed] [count] [--b18] [--delta D]"""
import sys
import numpy as np
import bcheck, intra_check, mp4vlib, pcheck, pfr
from mp4vlib import Vol, vos_vo_vol, decode, ours


def packets(rng, count, avoid=(), p=0.25):
    return {i: bool(rng.random() < 0.3) for i in range(1, count) if rng.random() < p and i not in avoid}


def main():
    opt = lambda name, default: sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default
    args = [a for i, a in enumerate(sys.argv[1:], 1) if not a.startswith('--') and sys.argv[i - 1] != '--delta']
    rng = np.random.default_rng(int(args[0]) if args else 1)
    n = int(args[1]) if len(args) > 1 else 30
    delta, b18 = int(opt('--delta', 0)), '--b18' in sys.argv
    base = mp4vlib.resync_length
    mp4vlib.resync_length = lambda kind, f=1, b=1: (max(base(kind, f, b), 18) if b18 and kind == 'B' else base(kind, f, b)) + delta
    win_ok = ours_ok = 0
    for t in range(n):
        w, h = 16 * int(rng.integers(2, 7)), 16 * int(rng.integers(2, 5))
        mw, mh = w // 16, h // 16
        kind = 'B' if b18 else ['I', 'P', 'B'][t % 3]
        v = Vol(w, h, resync_disable=False)
        if kind == 'I':
            fr = intra_check.random_frame(rng, w, h)
            fr.v = v
            fr.packets = packets(rng, mw * mh)
            units, model, tol, pk = [fr.encode()], [fr.picture], 1, fr.packets
        else:
            b = vos_vo_vol(v)
            ref = pfr.iframe(v, pfr.tiles(rng, w, h), b)
            residual = bool(rng.random() < 0.5)
            pf = pcheck.random_p(rng, v, residual and kind == 'P')
            if kind == 'P':
                pf.packets = pk = packets(rng, mw * mh)
                units, model, tol = [b.bytes(), pf.encode(ref)], [ref, pf.picture], 1 if residual else 0
            else:
                trd = int(rng.integers(2, 6))
                trb = int(rng.integers(1, trd))
                pf.time = trd
                up = pf.encode(ref)
                bf = bcheck.random_b(rng, v, pf, trb, trd, residual)
                if b18:
                    bf.fcode_f = bf.fcode_b = 1
                    for row in bf.mbs:  # vectors within f_code 1's range
                        for m in row:
                            m['fmv'] = tuple(int(np.clip(x, -32, 31)) for x in m['fmv'])
                            m['bmv'] = tuple(int(np.clip(x, -32, 31)) for x in m['bmv'])
                skipped = {my * mw + mx for my in range(mh) for mx in range(mw) if pf.mbs[my][mx]['kind'] == 'skip'}
                bf.packets = pk = packets(rng, mw * mh, skipped)
                units, model, tol = [b.bytes(), up, bf.encode(ref, pf.picture)], [ref, bf.picture, pf.picture], 1 if residual else 0
        win, *_ = decode(units, w, h)
        wgood = len(win) == len(model) and all(int(np.abs(a[i].astype(int) - m[i]).max()) <= tol for a, m in zip(win, model) for i in range(3))
        try:
            got, damaged, size = ours(units)
        except RuntimeError as e:
            got, damaged = [], str(e)
        ogood = len(got) == len(model) and all((g[i].astype(int) == m[i]).all() for g, m in zip(got, model) for i in range(3))
        win_ok += wgood
        ours_ok += ogood
        if not ogood or (not wgood and not (delta or b18)):
            print('%s %dx%d, packets at %s: Windows %s (%d frames), ours %s (%d frames, %s damaged)' %
                  (kind, w, h, sorted(pk), 'as the model' if wgood else 'differs', len(win),
                   'as the model' if ogood else 'differs', len(got), damaged))
    print('markers %s%+d bits: Windows as the model %d of %d, ours %d of %d' %
          ('(B 18) ' if b18 else '', delta, win_ok, n, ours_ok, n))


if __name__ == '__main__':
    main()
