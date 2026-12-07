# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's MPEG-4 v1 and v2 decoding (src/wmv8.c's versions 1 and 2, through build/wmv8test.dll) against Windows'
decoder and the models on random sequences: a key frame from m2key.Key2, then P frames from m2p.P2, every option at
random (sizes, quantisers, slices, skip bits, intra macroblocks, AC prediction, escapes, vectors to the limits).

    py -3.11 c_check.py [count] [seed] [version]

Each picture of ours must be Windows' exactly (and the model's)."""
import ctypes, os, random, sys
import numpy as np
import m2lib as M2, m2key as K, m2p as P

DLL = ctypes.CDLL(os.path.join(os.path.dirname(os.path.dirname(M2.HERE)), 'build', 'wmv8test.dll'))
DLL.w8_decode.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p,
                          ctypes.POINTER(ctypes.c_int32), ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t,
                          ctypes.POINTER(ctypes.c_int32)]
FOURCC = {1: 0x3447504d, 2: 0x3234504d}
TAG = {1: 'MPG4', 2: 'MP42'}


def ours(units, w, h, version):
    data = b''.join(units)
    sizes = (ctypes.c_int32 * len(units))(*[len(u) for u in units])
    fs = w * h * 3 // 2
    cap = fs * (len(units) + 1)
    out = np.zeros(cap, np.uint8)
    info = (ctypes.c_int32 * 2)()
    r = DLL.w8_decode(FOURCC[version], w, h, b'', 0, data, sizes, len(units), out.ctypes.data_as(ctypes.c_void_p), cap,
                      info)
    frames = []
    for i in range(max(r, 0)):
        f = out[i * fs:(i + 1) * fs]
        frames.append((f[:w * h].reshape(h, w), f[w * h:w * h + fs // 6].reshape(h // 2, w // 2),
                       f[w * h + fs // 6:].reshape(h // 2, w // 2)))
    return frames


def sequence(rng, mbw, mbh, version):
    """Random units (bit strings) and the model's pictures; a second key frame now and then."""
    frames = rng.randrange(0, 6)
    slice_code = rng.randrange(23, 23 + mbh)
    rows = mbh // (slice_code - 22)
    rows = rows if rows < mbh else 0
    units, want, prev = [], [], None
    for j in range(frames + 1):
        q = rng.randrange(1, 32)
        if j == 0 or rng.random() < 0.1:  # (later key frames: the first one's slices, as Windows keeps them)
            m = K.Key2(mbw, mbh, q, rng, acpred_odds=rng.random(), coded_odds=rng.random(),
                       max_codes=rng.randrange(1, 10), esc_odds=rng.choice([0, 0.1, 0.3]), slice_rows=rows,
                       dc_range=rng.choice([4, 20, 60]), version=version)
            units.append(K.i_header(q, slice_code if j == 0 else rng.randrange(23, 23 + mbh), version) + m.frame_bits())
        else:
            a, b = sorted((rng.random(), rng.random()))
            m = P.P2(prev, mbw, mbh, q, rng, slice_rows=rows, version=version, use_skip=rng.randrange(2),
                     esc_odds=rng.choice([0, 0.1, 0.3]), odds=(a, b - a, 1 - b), coded_odds=rng.random(),
                     max_codes=rng.randrange(1, 8), vrange=rng.choice([2, 8, 32]), acpred_odds=rng.random(),
                     dc_range=rng.choice([4, 20, 60]))
            if version == 1:
                m.use_skip = 1  # (v1: a skip bit on every macroblock)
            units.append(P.p_header(q, m.use_skip, version, False) + m.frame_bits())
        want.append(m.planes)
        prev = m.planes
    return [M2.to_bytes(u) for u in units], want


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    versions = [int(sys.argv[3])] if len(sys.argv) > 3 else [1, 2]
    bad = 0
    for version in versions:
        res = {'windows': 0, 'model': 0}
        for t in range(n):
            mbw, mbh = rng.randrange(1, 7), rng.randrange(1, 6)
            units, want = sequence(rng, mbw, mbh, version)
            w, h = 16 * mbw, 16 * mbh
            mine = ours(units, w, h, version)
            theirs, fails, rd = M2.decode(units, w, h, TAG[version])
            for name, other in (('windows', theirs), ('model', want)):
                same = len(mine) == len(other) and all(np.array_equal(a[i], b[i]) for a, b in zip(mine, other)
                                                       for i in range(3))
                if not same:
                    res[name] += 1
                    if res[name] <= 3:
                        first = next((j for j, (a, b) in enumerate(zip(mine, other))
                                      if any(not np.array_equal(a[i], b[i]) for i in range(3))), None)
                        print('v%d sequence %d (%dx%d, %d pictures): ours differs from %s (%d vs %d pictures, first at %s)'
                              % (version, t, w, h, len(units), name, len(mine), len(other), first))
        print('v%d: %d sequences: ours equal to Windows in %d, to the model in %d' % (
            version, n, n - res['windows'], n - res['model']))
        bad += res['windows']
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
