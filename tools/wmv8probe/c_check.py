# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's WMV 7 and 8 decoder (build\\wmv8test.dll, src/wmv8.c) against Windows': every decode the model checks make
(w8lib.decode) is run through both, picture by picture; the checks' own verdicts (model against Windows) print as
usual. At the end: how many sequences and pictures ours got exactly right.

  python c_check.py [quick]
"""
import ctypes, os, sys
import numpy as np
import w8lib as L

DLL = ctypes.CDLL(os.path.join(os.path.dirname(os.path.dirname(L.HERE)), 'build', 'wmv8test.dll'))
DLL.w8_decode.restype = ctypes.c_int
DLL.w8_decode.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p,
                          ctypes.POINTER(ctypes.c_int32), ctypes.c_int, ctypes.c_char_p, ctypes.c_size_t,
                          ctypes.POINTER(ctypes.c_int32)]


def ours(tag, w, h, priv, units):
    fourcc = int.from_bytes(tag.encode(), 'little')
    sizes = (ctypes.c_int32 * len(units))(*[len(u) for u in units])
    cw, ch = (w + 1) // 2, (h + 1) // 2
    fs = w * h + 2 * cw * ch
    cap = fs * max(1, len(units))
    out = ctypes.create_string_buffer(cap)
    info = (ctypes.c_int32 * 2)()
    n = DLL.w8_decode(fourcc, w, h, bytes(priv), len(priv), b''.join(units), sizes, len(units), out, cap, info)
    raw = np.frombuffer(out.raw, np.uint8)
    pics = []
    for i in range(max(n, 0)):
        f = raw[i * fs:(i + 1) * fs]
        pics.append((f[:w * h].reshape(h, w), f[w * h:w * h + cw * ch].reshape(ch, cw), f[w * h + cw * ch:].reshape(ch, cw)))
    return pics, n, list(info)


STATS = dict(sequences=0, exact=0, pictures=0, pictures_exact=0, shown=0)
ORIG = L.decode


def compare(tag, w, h, priv, units):
    fr, fails = ORIG(tag, w, h, priv, units)
    mine, n, info = ours(tag, w, h, priv, units)
    STATS['sequences'] += 1
    good = len(mine) == len(fr)
    first = None
    for j, (a, b) in enumerate(zip(fr, mine)):
        STATS['pictures'] += 1
        d = [np.argwhere(a[i].astype(int) != b[i]) for i in range(3)]
        if any(len(x) for x in d):
            good = False
            if first is None:
                first = 'picture %d: %s' % (j, ', '.join('plane %d %d samples, first %s' % (i, len(x), x[0].tolist())
                                                        for i, x in enumerate(d) if len(x)))
        else:
            STATS['pictures_exact'] += 1
    if good:
        STATS['exact'] += 1
    elif STATS['shown'] < 6:
        STATS['shown'] += 1
        print('   ours differs (%s %dx%d, %d units; Windows %d pictures, ours %d, damaged %d): %s' % (
            tag, w, h, len(units), len(fr), len(mine), info[0], first or 'picture count'))
    return fr, fails


L.decode = compare


def report(name):
    print('%s: ours exact in %d of %d sequences (%d of %d pictures)' % (
        name, STATS['exact'], STATS['sequences'], STATS['pictures_exact'], STATS['pictures']), flush=True)
    for k in STATS:
        STATS[k] = 0


def encoder_streams(n=24):
    """Windows' encoder's own streams (WMV 7 and 8, several sizes and bit rates, a moving picture): ours against
    Windows' decoder, picture by picture (WMV 8 at low rates and sizes makes X8 key frames)."""
    for tag in ('WMV1', 'WMV2'):
        for w, h in ((176, 144), (320, 240), (352, 288), (640, 480), (200, 120)):
            for kbps in (40, 300, 2000):
                units, keys, times, priv = L.encode(tag, L.ramp(w, h, n), w, h, kbps, (30, 1))
                fr, fails = ORIG(tag, w, h, priv, units)
                mine, k, info = ours(tag, w, h, priv, units)
                same = sum(1 for a, b in zip(fr, mine) if all((a[i] == b[i]).all() for i in range(3)))
                note = ' (X8 frames: %d, the frames after them dropped)' % info[1] if info[1] else ''
                print('  %s %dx%d %4d kbps: %d units (%d key), Windows %d pictures, ours %d, %d the same%s' % (
                    tag, w, h, kbps, len(units), sum(keys), len(fr), len(mine), same, note), flush=True)


def x8_frames(n=30):
    """X8 key frames: x8model's random frames (every table, the quantisation matrix half the time, zero-residual blocks,
    DC levels to 150) through ours and Windows', loop filter off and on, quantisers 1 to 31."""
    import random
    import x8model as M, x8lab as X, w8lab as E
    M.HYP['dc_tables'] = list(range(8))
    M.HYP['bit0_odds'] = 0.5
    cfg = [(64, 48, 9, 0), (64, 48, 9, 1), (80, 64, 6, 1), (48, 32, 12, 0), (96, 48, 13, 1), (64, 64, 17, 1),
           (112, 48, 22, 0), (64, 48, 31, 1), (176, 144, 10, 1), (48, 96, 26, 1),
           (64, 48, 1, 1), (80, 48, 2, 0), (64, 64, 3, 1), (96, 48, 4, 1), (64, 48, 5, 0), (112, 64, 1, 0)]
    for k, (w, h, q, loop) in enumerate(cfg):
        rng = random.Random(500 + k)
        priv = E.settings(loop=loop)
        for i in range(n):
            m = M.X8Model(w, h, q, rng=rng, odds=dict(zero=0.1, dc_span=150), loop=bool(loop))
            m.run()
            X.frame(m.bits, q, w, h, priv=priv)
        report('X8 %dx%d q %d loop %d' % (w, h, q, loop))


def encoder_x8(n=12):
    """Windows' encoder's WMV 8 streams at low rates and sizes (where it makes X8 key frames), several pictures each:
    each stream's key frame (X8 or not, its quantiser) and whether ours is Windows' in every picture."""
    import w8lab as E
    tot = same_streams = x8n = 0
    qs = {}
    for w, h in ((176, 144), (160, 120), (128, 96), (240, 176), (320, 240), (352, 288), (200, 120), (480, 272)):
        for kbps in (12, 20, 30, 45, 70, 110):
            for seed in (1, 2):
                units, keys, times, priv = L.encode('WMV2', L.ramp(w, h, n, seed), w, h, kbps, (30, 1))
                b = L.bits_of(units[0])
                sw = E.switches(priv)
                q = int(b[8:13], 2)
                x8 = b[0] == '0' and sw['j'] and b[13] == '1'
                fr, fails = ORIG('WMV2', w, h, priv, units)
                mine, k, info = ours('WMV2', w, h, priv, units)
                same = sum(1 for a, c in zip(fr, mine) if all((a[i] == c[i]).all() for i in range(3)))
                tot += 1
                same_streams += same == len(fr) == len(mine)
                if x8:
                    x8n += 1
                    qs[q] = qs.get(q, 0) + 1
                if same != len(fr) or len(fr) != len(mine):
                    print('  %dx%d %d kbps seed %d: key frame %s q %d: Windows %d pictures, ours %d, %d the same' % (
                        w, h, kbps, seed, 'X8' if x8 else 'plain', q, len(fr), len(mine), same), flush=True)
    print('encoder WMV 8 streams: %d of %d the same in every picture; %d with an X8 key frame (quantisers %s)' % (
        same_streams, tot, x8n, dict(sorted(qs.items()))))


if __name__ == '__main__' and len(sys.argv) > 1 and sys.argv[1] == 'encoder':
    encoder_streams()
elif __name__ == '__main__' and len(sys.argv) > 1 and sys.argv[1] == 'encoder_x8':
    encoder_x8()
elif __name__ == '__main__' and len(sys.argv) > 1 and sys.argv[1] == 'x8':
    x8_frames(int(sys.argv[2]) if len(sys.argv) > 2 else 30)
elif __name__ == '__main__':
    quick = len(sys.argv) > 1 and sys.argv[1] == 'quick'
    import w7frame as WF, w7pframe as P7, w8frame as F8, w8pframe as P8
    n = 20 if quick else 1
    WF.check(300 // n, 1, mbw=5, mbh=4, everything=True, verbose=0)
    report('WMV 7 key frames')
    P7.check(60 // max(1, n // 4), 21, everything=True, verbose=0)
    P7.check(40 // max(1, n // 4), 31, everything=True, slices=True, verbose=0)
    report('WMV 7 P frames')
    F8.check(200 // n, 8, mbw=5, mbh=4, everything=True, sw=dict(loop=1), verbose=0)
    report('WMV 8 key frames')
    P8.check(60 // max(1, n // 4), 28, everything=True, verbose=0)
    P8.check(60 // max(1, n // 4), 33, everything=True, verbose=0)
    report('WMV 8 P frames')
