# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writes Windows' encoder's interlaced VC-1 (WVC1) into a minimal Matroska file (V_MS/VFW/FOURCC, as mkvwrap.py), for
trying the player's own path on it (gvg --compare FILE --ref mf, or playing it).

  python interlace_file.py OUT.mkv [--coding 1|2] [--bframes N] [--size WxH] [--frames N] [--content woven|pan]
"""
import struct, sys
import vc1_interlace as V, check_streams as S

def vint(n):
    for k in range(1, 9):
        if n < (1 << (7 * k)) - 1:
            return ((1 << (7 * k)) | n).to_bytes(k, 'big')
    raise ValueError

def el(idb, data):
    return idb + vint(len(data)) + data

def uint(idb, v):
    n = max(1, (v.bit_length() + 7) // 8)
    return el(idb, v.to_bytes(n, 'big'))

def write(path, units, priv, w, h, frame_ms=40, times=None):
    """times: each unit's presentation time in 100 ns (the encoder's), else one frame after another."""
    bmih = struct.pack('<IiiHH4sIiiII', 40 + len(priv), w, h, 1, 24, b'WVC1', 0, 0, 0, 0, 0) + priv
    ebml = el(b'\x1a\x45\xdf\xa3', uint(b'\x42\x86', 1) + uint(b'\x42\xf7', 1) + uint(b'\x42\xf2', 4) + uint(b'\x42\xf3', 8) + el(b'\x42\x82', b'matroska') + uint(b'\x42\x87', 4) + uint(b'\x42\x85', 2))
    dur = len(units) * frame_ms
    inf = el(b'\x15\x49\xa9\x66', uint(b'\x2a\xd7\xb1', 1000000) + el(b'\x44\x89', struct.pack('>f', float(dur))) + el(b'\x4d\x80', b'gvg') + el(b'\x57\x41', b'gvg'))
    video = el(b'\xe0', uint(b'\xb0', w) + uint(b'\xba', h))
    track = el(b'\xae', uint(b'\xd7', 1) + uint(b'\x73\xc5', 1) + uint(b'\x83', 1) + el(b'\x86', b'V_MS/VFW/FOURCC') + el(b'\x63\xa2', bmih) + video)
    tracks = el(b'\x16\x54\xae\x6b', track)
    clusters = b''
    ms = [int(t // 10000) for t in times] if times else [i * frame_ms for i in range(len(units))]
    for i in range(0, len(units), 30):
        group = units[i:i + 30]
        base = min(ms[i:i + 30])
        body = uint(b'\xe7', base)
        for k, u in enumerate(group):
            t = ms[i + k] - base
            # (a key frame: the first, and where the encoder put the entry point; simple blocks in decode order)
            key = (i + k) == 0 or b'\x00\x00\x01\x0e' in u[:64]
            body += el(b'\xa3', b'\x81' + struct.pack('>h', t) + bytes([0x80 if key else 0x00]) + u)
        clusters += el(b'\x1f\x43\xb6\x75', body)
    seg = el(b'\x18\x53\x80\x67', inf + tracks + clusters)
    open(path, 'wb').write(ebml + seg)

if __name__ == '__main__':
    a = sys.argv[1:]
    opt = lambda n, d: a[a.index(n) + 1] if n in a else d
    out = a[0]
    w, h = [int(x) for x in opt('--size', '320x240').split('x')]
    n = int(opt('--frames', '30'))
    fr = S.pan(w, h, n) if opt('--content', 'woven') == 'pan' else V.woven(w, h, n)
    units, keys, times, priv = V.encode(fr, w, h, 3000, coding=int(opt('--coding', '2')), bframes=int(opt('--bframes', '1')))
    write(out, units, priv, w, h, times=times)
    import pickle
    pickle.dump((units, priv, w, h), open(out + '.units', 'wb'))  # (what was written, for checking a decode of it)
    print('wrote', out, len(units), 'frames; times (ms)', [int(t // 10000) for t in times][:8])
