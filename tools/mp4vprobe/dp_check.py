# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Data partitioning: random I frames (intra_check) and P frames with residuals (pcheck) in the partitioned layout
(mp4vlib.Parts, enc and penc with a data-partitioned layer), with the normal or the reversible tables, in one video
packet or several. Windows against the model (within its IDCT's 1); ours too once it reads them.

Hypotheses: an I packet's first part has each macroblock's mcbpc, dquant and DC differences, then the DC marker
(110 1011 0000 0000 0001), then every ac_pred_flag and cbpy, then the blocks' coefficients; a P packet's first part
each macroblock's not_coded, mcbpc and vectors, then the motion marker (1 1111 0000 0000 0001), then ac_pred_flag
(intra), cbpy, dquant and intra DC differences, then the coefficients.

With --dcthr, random intra_dc_vlc_thr (the DC coded with the coefficients, in the third part, when the quant before
the macroblock's dquant reaches the threshold); --plain the same frames without partitioning (the models' dc_thr).

dp_check.py [seed] [count] [--ours] [--dcthr] [--plain]"""
import sys
import numpy as np
import intra_check, pcheck, pfr, video_check
from mp4vlib import Vol, vos_vo_vol, decode, ours


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    rng = np.random.default_rng(int(args[0]) if args else 1)
    n = int(args[1]) if len(args) > 1 else 24
    with_ours = '--ours' in sys.argv
    res = {}
    for t in range(n):
        w, h = 16 * int(rng.integers(2, 6)), 16 * int(rng.integers(2, 5))
        mw, mh = w // 16, h // 16
        kind = 'IP'[t % 2]
        reversible, packets = bool(t // 2 % 2), bool(t // 4 % 2)
        v = Vol(w, h, data_partitioned='--plain' not in sys.argv, reversible=reversible and '--plain' not in sys.argv,
                resync_disable=not packets)
        if kind == 'I':
            fr = intra_check.random_frame(rng, w, h)
            for row in fr.mbs:  # realistic sizes (Windows' IDCT overflows near the limits)
                for m in row:
                    for L in m['blocks']:
                        L[1:] = np.clip(L[1:], -20, 20)
            fr.v = v
            fr.dc_thr = int(rng.integers(0, 8)) if '--dcthr' in sys.argv else 0
            fr.packets = video_check.packets(rng, mw * mh) if packets else {}
            units, model, tol = [fr.encode()], [fr.picture], 1
        else:
            b = vos_vo_vol(v)
            ref = pfr.iframe(v, pfr.tiles(rng, w, h), b)
            pf = pcheck.random_p(rng, v, True)
            pf.dc_thr = int(rng.integers(0, 8)) if '--dcthr' in sys.argv else 0
            pf.packets = video_check.packets(rng, mw * mh) if packets else {}
            units, model, tol = [b.bytes(), pf.encode(ref)], [ref, pf.picture], 1
        name = '%s%s%s' % (kind, ' reversible' if reversible else '', ' packets' if packets else '')
        win, *_ = decode(units, w, h)
        good = len(win) == len(model) and all(int(np.abs(a[i].astype(int) - m[i]).max()) <= tol for a, m in zip(win, model) for i in range(3))
        r = res.setdefault(name, [0, 0, 0])
        r[0] += 1
        r[1] += good
        if not good:
            print('%s %dx%d: Windows %s (%d frames)' % (name, w, h, 'differs' if len(win) == len(model) else 'short', len(win)))
        if with_ours:
            try:
                got, damaged, size = ours(units)
            except RuntimeError as e:
                got = []
            r[2] += len(got) == len(model) and all((g[i].astype(int) == m[i]).all() for g, m in zip(got, model) for i in range(3))
    for name, (count, win, o) in sorted(res.items()):
        print('%-22s Windows as the model %d of %d%s' % (name, win, count, (', ours %d' % o) if with_ours else ''))


if __name__ == '__main__':
    main()
