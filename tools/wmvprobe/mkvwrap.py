# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Puts an ASF file's video into a minimal Matroska file (V_MS/VFW/FOURCC), for testing that path."""
import struct, sys

import asfread as A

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

units, info = A.read(sys.argv[1])
bmih = struct.pack('<IiiHH4sIiiII', 40 + len(info['config']), info['width'], info['height'], 1, 24, info['fourcc'].encode(), 0, 0, 0, 0, 0) + info['config']
ebml = el(b'\x1a\x45\xdf\xa3', uint(b'\x42\x86', 1) + uint(b'\x42\xf7', 1) + uint(b'\x42\xf2', 4) + uint(b'\x42\xf3', 8) + el(b'\x42\x82', b'matroska') + uint(b'\x42\x87', 4) + uint(b'\x42\x85', 2))
dur = max(m for _, m, _ in units) + 33
inf = el(b'\x15\x49\xa9\x66', uint(b'\x2a\xd7\xb1', 1000000) + el(b'\x44\x89', struct.pack('>f', float(dur))) + el(b'\x4d\x80', b'wrap') + el(b'\x57\x41', b'wrap'))
video = el(b'\xe0', uint(b'\xb0', info['width']) + uint(b'\xba', info['height']))
track = el(b'\xae', uint(b'\xd7', 1) + uint(b'\x73\xc5', 1) + uint(b'\x83', 1) + el(b'\x86', b'V_MS/VFW/FOURCC') + el(b'\x63\xa2', bmih) + video)
tracks = el(b'\x16\x54\xae\x6b', track)
clusters = b''
for i in range(0, len(units), 30):
    group = units[i:i + 30]
    base = min(m for _, m, _ in group)
    body = uint(b'\xe7', base)
    for data, ms, key in group:
        body += el(b'\xa3', b'\x81' + struct.pack('>h', ms - base) + (b'\x80' if key else b'\x00') + data)
    clusters += el(b'\x1f\x43\xb6\x75', body)
seg = el(b'\x18\x53\x80\x67', inf + tracks + clusters)
open(sys.argv[2], 'wb').write(ebml + seg)
print('wrote', sys.argv[2], len(units), 'frames', info['fourcc'])
