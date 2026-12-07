# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's decoder (build/vc1test.dll) against Windows' on the same access units: the first differing frame and where."""
import ctypes, os, sys
import numpy as np
import wmvlib as W

_t = None

def ours(tag, w, h, priv, units):
    """GVG's frames: a list of (y, u, v), and how many were damaged."""
    global _t
    if _t is None:
        _t = ctypes.CDLL(os.environ.get('VC1TEST_DLL', os.path.join(W.BUILD, 'vc1test.dll')))
        _t.vt_decode.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p,
                                 ctypes.POINTER(ctypes.c_int32), ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t,
                                 ctypes.POINTER(ctypes.c_int32)]
    data = b''.join(units)
    sizes = (ctypes.c_int32 * max(len(units), 1))(*[len(u) for u in units])
    cw, ch = (w + 1) // 2, (h + 1) // 2
    fsize = w * h + 2 * cw * ch
    out = np.zeros(fsize * (len(units) + 2), dtype=np.uint8)
    info = (ctypes.c_int32 * 4)()
    r = _t.vt_decode(W.fourcc(tag), w, h, priv, len(priv), data, sizes, len(units), out.ctypes.data_as(ctypes.c_void_p),
                     out.size, info)
    if r < 0:
        raise RuntimeError('vt_decode: %d' % r)
    frames = []
    for i in range(r):
        f = out[i * fsize:(i + 1) * fsize]
        frames.append((f[:w * h].reshape(h, w), f[w * h:w * h + cw * ch].reshape(ch, cw), f[w * h + cw * ch:].reshape(ch, cw)))
    return frames, info[0]

def probe(tag, w, h, priv, units, frame):
    """What each macroblock of an anchor frame held (a probes build): a list by macroblock, and rnd, mode, pq, tt."""
    ours(tag, w, h, priv, units[:0])
    _t.vt_probe(frame)
    ours(tag, w, h, priv, units)
    info = (ctypes.c_int32 * 4)()
    _t.vt_probe_data.restype = ctypes.POINTER(ctypes.c_int16)
    d = _t.vt_probe_data(info)
    mbw, mbh = (w + 15) // 16, (h + 15) // 16
    out = []
    for k in range(mbw * mbh):
        o = d[k * 32:k * 32 + 32]
        out.append(dict(skip=o[0], four=o[1], intra=o[2:8], pat=o[8:14], split=o[14:20], mv=[tuple(o[20 + 2 * i:22 + 2 * i]) for i in range(4)], cmv=tuple(o[28:30]), way=o[30], direct=o[31]))
    return out, list(info)

def decode_index(units, max_b, display):
    """Which access unit is the frame shown at this position, when frames are shown in display order."""
    order, held = [], None
    for i, u in enumerate(units):
        bits = '{:08b}'.format(u[0])
        kind = 'P' if bits[2] == '1' else ('I' if not max_b or bits[3] == '1' else 'B')
        if kind == 'B' or not max_b:
            order.append(i)
        else:
            if held is not None:
                order.append(held)
            held = i
    if held is not None:
        order.append(held)
    return order[display] if display < len(order) else display

def diff_mbs(a, b, w, h, limit=12):
    """Macroblocks where two frames differ: (x, y, luma samples, chroma samples, largest difference)."""
    out = []
    for my in range((h + 15) // 16):
        for mx in range((w + 15) // 16):
            ya = a[0][my * 16:my * 16 + 16, mx * 16:mx * 16 + 16].astype(int) - b[0][my * 16:my * 16 + 16, mx * 16:mx * 16 + 16].astype(int)
            cu = a[1][my * 8:my * 8 + 8, mx * 8:mx * 8 + 8].astype(int) - b[1][my * 8:my * 8 + 8, mx * 8:mx * 8 + 8].astype(int)
            cv = a[2][my * 8:my * 8 + 8, mx * 8:mx * 8 + 8].astype(int) - b[2][my * 8:my * 8 + 8, mx * 8:mx * 8 + 8].astype(int)
            n = np.count_nonzero(ya)
            m = np.count_nonzero(cu) + np.count_nonzero(cv)
            if n or m:
                out.append((mx, my, n, m, max(np.abs(ya).max(), np.abs(cu).max(), np.abs(cv).max())))
    return out

def compare(tag, w, h, priv, units, verbose=True):
    """Number of frames compared and of those identical; prints the first difference."""
    a, _, fails, _ = W.decode(tag, w, h, priv, units)
    b, damaged = ours(tag, w, h, priv, units)
    same = 0
    first = None
    for i in range(min(len(a), len(b))):
        if all(np.array_equal(a[i][c], b[i][c]) for c in range(3)):
            same += 1
        elif first is None:
            first = i
    if verbose:
        print('%d frames from Windows (%d failures), %d from GVG (%d damaged), %d identical' % (len(a), fails, len(b), damaged, same))
    if first is not None and verbose:
        for c in range(3):
            d = np.abs(a[first][c].astype(int) - b[first][c].astype(int))
            if d.max():
                ys, xs = np.nonzero(d)
                print('  frame %d plane %d: %d samples differ, max %d, first at x %d y %d (MB %d, %d): Windows %d, GVG %d' % (
                    first, c, len(ys), d.max(), xs[0], ys[0], xs[0] // (16 if c == 0 else 8), ys[0] // (16 if c == 0 else 8),
                    a[first][c][ys[0], xs[0]], b[first][c][ys[0], xs[0]]))
    return min(len(a), len(b)), same
