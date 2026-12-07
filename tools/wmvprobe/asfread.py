# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Reads a video track's access units out of an ASF file: (data, presentation time in ms, key flag). For checking the
demuxer's view of a file and running its frames through compare_frames.py.

  python asfread.py FILE [FIRST COUNT]      lists them: time, key flag, size, first bytes
"""
import struct, sys

G_HEADER = bytes.fromhex('3026b2758e66cf11a6d900aa0062ce6c')
G_STREAM = bytes.fromhex('9107dcb7b7a9cf118ee600c00c205365')
G_FILE = bytes.fromhex('a1dcab8c47a9cf118ee400c00c205365')
G_VIDEO = bytes.fromhex('c0ef19bc4d5bcf11a8fd00805f5c442b')

def read(path):
    """(units, info): units a list of (data, ms, key) in file order; info {fourcc, width, height, config, preroll}."""
    d = open(path, 'rb').read()
    if d[:16] != G_HEADER:
        raise ValueError('not ASF')
    hsize = struct.unpack('<Q', d[16:24])[0]
    nobj = struct.unpack('<I', d[24:28])[0]
    at = 30
    info = {}
    stream = None
    packet_size = 0
    for _ in range(nobj):
        g, size = d[at:at + 16], struct.unpack('<Q', d[at + 16:at + 24])[0]
        if g == G_FILE:
            info['preroll'] = struct.unpack('<Q', d[at + 80:at + 88])[0]
            packet_size = struct.unpack('<I', d[at + 92:at + 96])[0]
        elif g == G_STREAM and d[at + 24:at + 40] == G_VIDEO:
            stream = d[at + 72] & 0x7f
            w = at + 78
            tlen = struct.unpack('<I', d[at + 64:at + 68])[0]
            info['width'], info['height'] = struct.unpack('<II', d[w + 15:w + 23])
            info['fourcc'] = d[w + 27:w + 31].decode('latin1')
            info['config'] = d[w + 51:w + tlen]
        at += size
    at = hsize + 50
    width = (0, 1, 2, 4)
    def field(k, p, t):
        n = width[t & 3]
        return (int.from_bytes(k[p:p + n], 'little'), p + n)
    objs, cur = [], {}
    while at + packet_size <= len(d):
        k = d[at:at + packet_size]
        at += packet_size
        p = 1 + (k[0] & 15) if k[0] & 0x80 else 0
        flags, prop = k[p], k[p + 1]
        p += 2
        length, p = field(k, p, flags >> 5)
        _, p = field(k, p, flags >> 1)
        pad, p = field(k, p, flags >> 3)
        end = packet_size
        if length and length < end:
            pad += end - length
        p += 6
        end -= pad
        count, lt = 1, 0
        multiple = flags & 1
        if multiple:
            count, lt = k[p] & 0x3f, k[p] >> 6
            p += 1
        for _i in range(count):
            key = k[p] >> 7
            number = k[p] & 0x7f
            p += 1
            obj, p = field(k, p, prop >> 4)
            off, p = field(k, p, prop >> 2)
            rlen, p = field(k, p, prop)
            rep = k[p:p + rlen]
            p += rlen
            if multiple:
                n, p = field(k, p, lt)
            else:
                n = end - p
            data = k[p:p + n]
            p += n
            if number != stream or rlen < 8:
                continue
            size, ms = struct.unpack('<II', rep[:8])
            if off == 0:
                cur = {'buf': bytearray(), 'ms': ms, 'key': key, 'size': size}
            if cur:
                cur['buf'] += data
                if len(cur['buf']) >= cur['size']:
                    objs.append((bytes(cur['buf']), cur['ms'] - info['preroll'], cur['key']))
                    cur = {}
    return objs, info

if __name__ == '__main__':
    units, info = read(sys.argv[1])
    print({k: (v.hex() if isinstance(v, bytes) else v) for k, v in info.items()}, len(units), 'units')
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 0
    count = int(sys.argv[3]) if len(sys.argv) > 3 else 30
    for i, (data, ms, key) in enumerate(units[first:first + count]):
        print(first + i, ms, 'key' if key else '   ', len(data), data[:6].hex())
