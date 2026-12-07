# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Checks GVG's Microsoft MPEG-4 v2 and v1 decoding (src/wmv8.c's versions 2 and 1) through the player's own path,
gvg --compare.

    py -3.11 tests/msmpeg4_v12_check.py OUTDIR [--mf]

The clips come from tools/mp42probe's models (random key and P frames, every option the formats have, with the
pictures Windows' MPEG-4 decoder was found to make of such frames), in AVI (v2 as MP42 and DIV2, v1 as MPG4 and MP41)
and Matroska (V_MS/VFW/FOURCC). Every frame of ours must be the model's exactly, from the start and after a seek to
the second key frame (whose slice code differs from the first one's, which v2 keeps). With --mf, Windows' decoder
(Media Foundation's AVI reader and its MPEG-4 decoder) decodes the MP42 and MPG4 AVIs too, and must agree exactly."""
import os, random, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path[:0] = [HERE, os.path.join(ROOT, 'tools', 'mp42probe')]
import h263_check as HC  # (its container writers and readers)
import m2lib as M2, m2key as K, m2p as P


def clip(seed, mbw, mbh, plan, version):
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
            rows = rows if rows < mbh else 0
            m = K.Key2(mbw, mbh, q, rng, acpred_odds=0.5, coded_odds=0.7, max_codes=6, esc_odds=0.1, slice_rows=rows,
                       version=version)
            units.append(K.i_header(q, sc, version) + m.frame_bits())
        else:
            m = P.P2(prev, mbw, mbh, q, rng, slice_rows=rows, version=version, use_skip=rng.randrange(2),
                     esc_odds=0.1, odds=(0.2, 0.65, 0.15), coded_odds=0.6, max_codes=5, inside=rng.random() < 0.5,
                     vrange=rng.choice([4, 12, 32]))
            if version == 1:
                m.use_skip = 1
            units.append(P.p_header(q, m.use_skip, version, False) + m.frame_bits())
        keys.append(kind == 'I')
        want.append([np.asarray(p, dtype=np.uint8) for p in m.planes])
        prev = m.planes
    return [M2.to_bytes(u) for u in units], keys, want


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if not args:
        sys.exit(__doc__)
    folder = args[0]
    os.makedirs(folder, exist_ok=True)
    mf = '--mf' in sys.argv
    plan = 'IPPPPPIPPP'
    w, h = 176, 144
    fails = 0
    second_key = plan.index('I', 1)
    for version, fourccs in ((2, ('MP42', 'DIV2')), (1, ('MPG4', 'MP41'))):
        units, keys, want = clip(version, 11, 9, plan, version)
        files = []
        for fourcc in fourccs:
            path = os.path.join(folder, fourcc.lower() + '.avi')
            HC.avi(path, units, keys, w, h, fourcc)
            files.append(path)
        path = os.path.join(folder, fourccs[0].lower() + '.mkv')
        HC.mkv(path, units, keys, [int(i * 1001 / 30 + 0.5) for i in range(len(units))], w, h, fourccs[0])
        files.append(path)
        for path in files:
            got, err = HC.ours(path, len(want) + 4)
            good = got is not None and len(got) == len(want) and all(HC.same(a, b) for a, b in zip(got, want))
            sg, _ = HC.ours(path, len(want), start=second_key * 1001 / 30000 + 0.001)
            sgood = sg is not None and len(sg) == len(want) - second_key and all(
                HC.same(a, b) for a, b in zip(sg, want[second_key:]))
            print('%-9s %2d frames: %s%s' % (os.path.basename(path), len(want), 'all exact' if good else
                                             'WRONG (%s frames; %s)' % (len(got) if got else 0,
                                                                        (err.strip().splitlines() or ['?'])[-1]),
                                             ', and after a seek' if sgood else ', but NOT after a seek'))
            fails += not (good and sgood)
        if mf:
            theirs = HC.windows(files[0], len(want))
            ok = theirs is not None and len(theirs) == len(want) and all(HC.same(a, b) for a, b in zip(theirs, want))
            print('Windows   %s: %s' % (fourccs[0], 'every frame the same as ours' if ok else
                                        'DIFFERS (%s frames)' % (len(theirs) if theirs else 0)))
            fails += not ok
    print('all clips pass' if not fails else '%d checks FAIL' % fails)
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
