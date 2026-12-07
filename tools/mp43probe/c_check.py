# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's MPEG-4 v3 decoding (src/wmv8.c's version 3, through build/wmv8test.dll) against Windows' decoder and the model
on random sequences: a key frame from m3key.Model3 (with the trailer now and then), then P frames from m3p.PModel3,
every option at random.

    py -3.11 c_check.py [count] [seed]

Each picture of ours must be Windows' exactly (and the model's)."""
import ctypes, os, random, sys
import numpy as np
import m3lib as M3, m3key as K3, m3p as P3
import w7lab as K

DLL = ctypes.CDLL(os.path.join(os.path.dirname(os.path.dirname(M3.HERE)), 'build', 'wmv8test.dll'))
DLL.w8_decode.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p,
                          ctypes.POINTER(ctypes.c_int32), ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t,
                          ctypes.POINTER(ctypes.c_int32)]
MP43 = 0x3334504d


def ours(units, w, h):
    data = b''.join(units)
    sizes = (ctypes.c_int32 * len(units))(*[len(u) for u in units])
    fs = w * h * 3 // 2
    cap = fs * (len(units) + 1)
    out = np.zeros(cap, np.uint8)
    info = (ctypes.c_int32 * 2)()
    r = DLL.w8_decode(MP43, w, h, b'', 0, data, sizes, len(units), out.ctypes.data_as(ctypes.c_void_p), cap, info)
    frames = []
    for i in range(max(r, 0)):
        f = out[i * fs:(i + 1) * fs]
        frames.append((f[:w * h].reshape(h, w), f[w * h:w * h + fs // 6].reshape(h // 2, w // 2),
                       f[w * h + fs // 6:].reshape(h // 2, w // 2)))
    return frames, list(info)


def sequence(rng, mbw, mbh):
    """Random units and the model's pictures."""
    frames = rng.randrange(0, 5)
    slice_code = rng.randrange(23, 23 + mbh)
    rows = mbh // (slice_code - 22)
    P3.PModel3.slice_rows = rows if rows < mbh else 0
    q0 = rng.randrange(1, 32)
    im = K3.Model3(mbw, mbh, q0, rng, acpred_odds=rng.random(), coded_odds=rng.random(), max_codes=rng.randrange(1, 9),
                   esc_odds=rng.choice([0, 0.1, 0.3]), slice_rows=P3.PModel3.slice_rows, resets=('dc', 'ac'),
                   rl=rng.randrange(3), rl_chroma=rng.randrange(3), dc=rng.randrange(2))
    # now and then the trailer (frame rate, bit rate, rounding flag): with the flag, the P frames' rounding alternates
    flip = rng.random() < 0.5
    trailer = rng.choice(['', M3.trailer(flip)])
    flip = flip and trailer != ''
    units = [K.L.to_bytes(M3.i_header(q=q0, slice_code=slice_code, rl=im.rl, rl_chroma=im.rl_chroma, dc=im.dct) +
                          im.frame_bits() + trailer)]
    want, prev = [im.planes], im.planes
    for j in range(frames):
        q = rng.randrange(1, 32)
        a, b = sorted((rng.random(), rng.random()))
        pm = P3.PModel3(prev, mbw, mbh, q, rng, j & 1 if flip else 0, rl=rng.randrange(3), mv_table=rng.randrange(2),
                        use_skip=rng.randrange(2), dc_table=rng.randrange(2), esc_odds=rng.choice([0, 0.1, 0.3]),
                        odds=(a, b - a, 1 - b), coded_odds=rng.random(), max_codes=rng.randrange(1, 8),
                        inside=rng.random() < 0.5 and mbw > 1 and mbh > 1, vrange=rng.choice([4, 12, 40]))  # (inside
                        # a picture one macroblock across, no vector fits: the model would look for one forever)
        units.append(K.L.to_bytes(M3.p_header(q=q, skip=pm.use_skip, rl=pm.rl, dc=pm.dc_table, mv=pm.mv_table) +
                                  pm.frame_bits()))
        want.append(pm.planes)
        prev = pm.planes
    P3.PModel3.slice_rows = 0
    return units, want


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    bad = {'windows': 0, 'model': 0}
    for t in range(n):
        mbw, mbh = rng.randrange(1, 7), rng.randrange(1, 6)
        units, want = sequence(rng, mbw, mbh)
        w, h = 16 * mbw, 16 * mbh
        mine, info = ours(units, w, h)
        theirs, fails, rd = M3.decode(units, w, h)
        for name, other in (('windows', theirs), ('model', want)):
            same = len(mine) == len(other) and all(np.array_equal(a[i], b[i]) for a, b in zip(mine, other) for i in range(3))
            if not same:
                bad[name] += 1
                if bad[name] <= 3:
                    first = next((j for j, (a, b) in enumerate(zip(mine, other)) if any(not np.array_equal(a[i], b[i])
                                                                                         for i in range(3))), None)
                    print('sequence %d (%dx%d, %d pictures): ours differs from %s (%d vs %d pictures, first at %s)' % (
                        t, w, h, len(units), name, len(mine), len(other), first))
    print('%d sequences: ours equal to Windows in %d, to the model in %d' % (n, n - bad['windows'], n - bad['model']))
    sys.exit(1 if bad['windows'] else 0)


if __name__ == '__main__':
    main()
