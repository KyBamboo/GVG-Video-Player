# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Checks GVG's Microsoft MPEG-4 v3 ("DivX 3") decoding (src/wmv8.c's version 3) through the player's own path,
gvg --compare.

    py -3.11 tests/mp43_check.py OUTDIR [--mf]

The clips come from tools/mp43probe's models (random key and P frames, every option the format has, with the
pictures Windows' MPEG-4 v3 decoder was found to make of such frames), in AVI (as MP43 and as DIV3) and Matroska
(V_MS/VFW/FOURCC). Every frame of ours must be the model's exactly, from the start and after a seek to the second key
frame (whose slice code differs from the first one's, which the decoder keeps). With --mf, Windows' decoder (Media Foundation's AVI reader and its MPEG-4 v3 decoder) decodes the MP43 AVI too,
and must agree exactly."""
import os, random, struct, subprocess, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
sys.path[:0] = [HERE, os.path.join(ROOT, 'tools', 'mp43probe'), os.path.join(ROOT, 'tools', 'wmv8probe')]
import h263_check as HC  # (its container writers and readers)
import m3lib as M3, m3key as K3, m3p as P3
import w7lab as K


def clip(seed, mbw, mbh, plan):
    """Units (bytes), key flags and the model's pictures for a plan of 'I'/'P' frames."""
    rng = random.Random(seed)
    units, keys, want = [], [], []
    prev, first_sc = None, None
    for kind in plan:
        q = rng.randrange(2, 24)
        if kind == 'I':
            sc = rng.randrange(23, 23 + min(mbh, 4))
            first_sc = first_sc or sc  # (Windows keeps the first key frame's slice count; so does ours)
            rows = mbh // (first_sc - 22)
            P3.PModel3.slice_rows = rows if rows < mbh else 0
            m = K3.Model3(mbw, mbh, q, rng, acpred_odds=0.5, coded_odds=0.7, max_codes=6, esc_odds=0.1,
                          slice_rows=P3.PModel3.slice_rows, resets=('dc', 'ac'), rl=rng.randrange(3),
                          rl_chroma=rng.randrange(3), dc=rng.randrange(2))
            units.append(K.L.to_bytes(M3.i_header(q=q, slice_code=sc, rl=m.rl, rl_chroma=m.rl_chroma, dc=m.dct) +
                                      m.frame_bits()))
        else:
            m = P3.PModel3(prev, mbw, mbh, q, rng, 0, rl=rng.randrange(3), mv_table=rng.randrange(2),
                           use_skip=rng.randrange(2), dc_table=rng.randrange(2), esc_odds=0.1, odds=(0.2, 0.65, 0.15),
                           coded_odds=0.6, max_codes=5, inside=rng.random() < 0.5, vrange=rng.choice([4, 12, 40]))
            units.append(K.L.to_bytes(M3.p_header(q=q, skip=m.use_skip, rl=m.rl, dc=m.dc_table, mv=m.mv_table) +
                                      m.frame_bits()))
        keys.append(kind == 'I')
        want.append([np.asarray(p, dtype=np.uint8) for p in m.planes])
        prev = m.planes
    P3.PModel3.slice_rows = 0
    return units, keys, want


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if not args:
        sys.exit(__doc__)
    folder = args[0]
    os.makedirs(folder, exist_ok=True)
    mf = '--mf' in sys.argv
    plan = 'IPPPPPIPPP'
    units, keys, want = clip(1, 11, 9, plan)  # 176x144
    w, h = 176, 144
    files = []
    for name, fourcc in (('mp43.avi', 'MP43'), ('div3.avi', 'DIV3')):
        path = os.path.join(folder, name)
        HC.avi(path, units, keys, w, h, fourcc)
        files.append(path)
    path = os.path.join(folder, 'div3.mkv')
    HC.mkv(path, units, keys, [int(i * 1001 / 30 + 0.5) for i in range(len(units))], w, h, 'DIV3')
    files.append(path)
    fails = 0
    second_key = plan.index('I', 1)
    for path in files:
        got, err = HC.ours(path, len(want) + 4)
        good = got is not None and len(got) == len(want) and all(HC.same(a, b) for a, b in zip(got, want))
        sg, _ = HC.ours(path, len(want), start=second_key * 1001 / 30000 + 0.001)
        sgood = sg is not None and len(sg) == len(want) - second_key and all(HC.same(a, b) for a, b in zip(sg, want[second_key:]))
        print('%-9s %2d frames: %s%s' % (os.path.basename(path), len(want), 'all exact' if good else
                                         'WRONG (%s frames; %s)' % (len(got) if got else 0, (err.strip().splitlines() or ['?'])[-1]),
                                         ', and after a seek' if sgood else ', but NOT after a seek'))
        fails += not (good and sgood)
    if mf:
        theirs = HC.windows(files[0], len(want))
        ok = theirs is not None and len(theirs) == len(want) and all(HC.same(a, b) for a, b in zip(theirs, want))
        print('Windows   %s' % ('every frame the same as ours' if ok else 'DIFFERS (%s frames)' % (len(theirs) if theirs else 0)))
        fails += not ok
    print('all clips pass' if not fails else '%d checks FAIL' % fails)
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
