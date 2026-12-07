# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's DV decoder (src/dv.c, through build/dvtest.dll) on random frames (dvenc.py: every block random, bits
overflowing through all three passes): it must equal the model (dvac.py's exact transform) to the sample, and
Windows within its fixed-point transform's 2 (frame_check.py's chroma conversion for Windows' 4:2:2).

    py -3.11 c_check.py [frames] [seed]"""
import ctypes, os, random, sys
import numpy as np
import dvlib as D, dvenc as E, frame_check as FC

DLL = ctypes.CDLL(os.path.join(D.ROOT, 'build', 'dvtest.dll'))
DLL.dt_decode.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                          ctypes.POINTER(ctypes.c_int32)]


def ours(frame):
    """(Y, Cr, Cb) in the format's own sampling, the segments in trouble, info."""
    pal = len(frame) >= 144000
    h = 576 if pal else 480
    y = np.zeros((h, 720), np.uint8)
    cb = np.zeros(h * 360, np.uint8)
    cr = np.zeros(h * 360, np.uint8)
    info = (ctypes.c_int32 * 5)()
    r = DLL.dt_decode(frame, len(frame), y.ctypes.data_as(ctypes.c_void_p), cb.ctypes.data_as(ctypes.c_void_p),
                      cr.ctypes.data_as(ctypes.c_void_p), info)
    cw, ch = (180, h) if info[1] else (360, h // 2)
    return (y, cr[:cw * ch].reshape(ch, cw), cb[:cw * ch].reshape(ch, cw)), r, list(info)


def dvcpro(frame):
    """A 625/50 frame marked DVCPRO (application ID 001 in every header block)."""
    out = bytearray(frame)
    for s in range(12):
        off = s * 150 * 80
        out[off + 4] = 0xF8 | 1
        for b in (5, 6, 7):
            out[off + b] = 0x78 | 1
    return bytes(out)


def main():
    a = sys.argv[1:]
    n = int(a[0]) if a else 3
    rng = random.Random(int(a[1]) if len(a) > 1 else 1)
    fails = 0
    for kind in ('NTSC', 'PAL', 'DVCPRO'):
        pal = kind != 'NTSC'
        for t in range(n):
            f, want, _ = E.random_frame(pal, rng, ncodes=(0, rng.choice([4, 10, 16])), keep=FC.in_range,
                                        c411=kind != 'PAL')
            if kind == 'DVCPRO':
                f = dvcpro(f)
            exp = E.planes(pal, want, c411=kind != 'PAL')
            mine, bad, info = ours(f)
            model = [int(np.abs(m.astype(int) - e).max()) for m, e in zip(mine, exp)]
            got = D.decode([f], pal)[0]
            c411 = kind != 'PAL'
            wy = int(np.abs(got[0].astype(int) - mine[0].astype(int)).max())
            wcr = int(np.abs(got[2].astype(int) - FC.windows_chroma(not c411, mine[1].astype(int))).max())
            wcb = int(np.abs(got[1].astype(int) - FC.windows_chroma(not c411, mine[2].astype(int))).max())
            ok = max(model) == 0 and max(wy, wcr, wcb) <= FC.TOL and bad == 0
            fails += not ok
            print('%-6s frame %d: ours against the model: luma %d, Cr %d, Cb %d; against Windows: %d, %d, %d; '
                  'segments in trouble %d%s' % (kind, t, model[0], model[1], model[2], wy, wcr, wcb, bad,
                                                '' if ok else '  <-- NOT'))
    print('all frames as they should be' if not fails else '%d frames NOT' % fails)
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
