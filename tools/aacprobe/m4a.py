# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Raw AAC access units into an .m4a (MP4 with one audio track), for the player's HE-AAC tests.

write(path, units, asc, rate, channels): one sample per access unit, all in one chunk; the sample entry's rate and
the track's timescale are the core rate (as encoders write implicitly signalled HE-AAC), the AudioSpecificConfig
goes into the esds as given.
"""
import struct

def box(kind, *parts):
    body = b''.join(parts)
    return struct.pack('>I4s', 8 + len(body), kind) + body

def full(kind, version, flags, *parts):
    return box(kind, struct.pack('>I', version << 24 | flags), *parts)

def descriptor(tag, body):
    n = len(body)
    size = bytes([0x80 | (n >> 21) & 0x7f, 0x80 | (n >> 14) & 0x7f, 0x80 | (n >> 7) & 0x7f, n & 0x7f])
    return bytes([tag]) + size + body

def esds(asc, bitrate):
    dsi = descriptor(0x05, asc)
    dcd = descriptor(0x04, bytes([0x40, 0x15]) + (0).to_bytes(3, 'big') + struct.pack('>II', bitrate, bitrate) + dsi)
    sl = descriptor(0x06, b'\x02')
    return full(b'esds', 0, 0, descriptor(0x03, struct.pack('>HB', 1, 0) + dcd + sl))

def write(path, units, asc, rate, channels):
    n = len(units)
    duration = n * 1024
    sizes = [len(u) for u in units]
    bitrate = int(sum(sizes) * 8 * rate / max(duration, 1))
    mp4a = box(b'mp4a', b'\0' * 6, struct.pack('>H', 1), b'\0' * 8, struct.pack('>HHHH', channels, 16, 0, 0),
               struct.pack('>I', min(rate, 65535) << 16), esds(asc, bitrate))
    stsd = full(b'stsd', 0, 0, struct.pack('>I', 1), mp4a)
    stts = full(b'stts', 0, 0, struct.pack('>III', 1, n, 1024))
    stsc = full(b'stsc', 0, 0, struct.pack('>IIII', 1, 1, n, 1))
    stsz = full(b'stsz', 0, 0, struct.pack('>II', 0, n), b''.join(struct.pack('>I', s) for s in sizes))
    ftyp = box(b'ftyp', b'M4A ', struct.pack('>I', 0), b'M4A mp42isom')
    def moov(chunk_offset):
        stco = full(b'stco', 0, 0, struct.pack('>II', 1, chunk_offset))
        stbl = box(b'stbl', stsd, stts, stsc, stsz, stco)
        minf = box(b'minf', full(b'smhd', 0, 0, b'\0' * 4),
                   box(b'dinf', full(b'dref', 0, 0, struct.pack('>I', 1), full(b'url ', 0, 1))), stbl)
        mdhd = full(b'mdhd', 0, 0, struct.pack('>IIII', 0, 0, rate, duration), struct.pack('>HH', 0x55c4, 0))
        hdlr = full(b'hdlr', 0, 0, b'\0' * 4, b'soun', b'\0' * 12, b'SoundHandler\0')
        mdia = box(b'mdia', mdhd, hdlr, minf)
        tkhd = full(b'tkhd', 0, 3, struct.pack('>IIIII', 0, 0, 1, 0, duration * 1000 // rate), b'\0' * 8,
                    struct.pack('>HHHH', 0, 0, 0x0100, 0),
                    struct.pack('>9I', 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000), struct.pack('>II', 0, 0))
        mvhd = full(b'mvhd', 0, 0, struct.pack('>IIII', 0, 0, 1000, duration * 1000 // rate),
                    struct.pack('>IH', 0x10000, 0x100), b'\0' * 10,
                    struct.pack('>9I', 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000), b'\0' * 24,
                    struct.pack('>I', 2))
        return box(b'moov', mvhd, box(b'trak', tkhd, mdia))
    head = len(ftyp) + len(moov(0)) + 8
    data = b''.join(units)
    with open(path, 'wb') as f:
        f.write(ftyp + moov(head) + struct.pack('>I4s', 8 + len(data), b'mdat') + data)
