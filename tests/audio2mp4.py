# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Wrap an AC-3 or E-AC-3 stream into MP4 (test tool).

For checking our MP4 reader's ac-3 and ec-3 tracks (ETSI TS 102 366
Annex F) against Media Foundation decoding the original file:
  gvg --compare --audio OUT.mp4 --ref-file IN.ac3

One access unit (an independent frame with the substreams after it) per
sample, all in one chunk; dac3 or dec3 from the first unit.
Usage: audio2mp4.py IN.ac3|IN.eac3 OUT.mp4
"""
import struct, sys
from audio2mkv import ac3_units

def box(kind, *parts):
    body = b''.join(parts)
    return struct.pack('>I4s', 8 + len(body), kind) + body

def full(kind, version, flags, *parts):
    return box(kind, struct.pack('>I', version << 24 | flags), *parts)

def bits(fields):
    """(value, width) pairs packed MSB first into whole bytes."""
    v = n = 0
    for x, w in fields:
        v, n = v << w | x, n + w
    n8 = (n + 7) // 8
    return (v << (n8 * 8 - n)).to_bytes(n8, 'big')

def specific(f, deps, kbps):
    if not f['eac3']:  # F.4 AC3SpecificBox
        return box(b'dac3', bits([(f['fscod'], 2), (f['bsid'], 5), (f['bsmod'], 3), (f['acmod'], 3),
                                  (f['lfe'], 1), (f['rate_code'], 5), (0, 5)]))
    # F.6 EC3SpecificBox: one independent substream; its dependents' channels
    # aren't described (chan_loc 0), which our reader doesn't need.
    return box(b'dec3', bits([(kbps, 13), (0, 3), (f['fscod'], 2), (f['bsid'], 5), (0, 1), (0, 1), (f['bsmod'], 3),
                              (f['acmod'], 3), (f['lfe'], 1), (0, 3), (min(deps, 15), 4)] +
                             ([(0, 9)] if deps else [(0, 1)])))

def main():
    src, dst = sys.argv[1], sys.argv[2]
    units = ac3_units(open(src, 'rb').read())
    f, deps = units[0][2], units[0][3]
    rate, n = f['rate'], units[0][1]
    channels = [2, 1, 2, 3, 3, 4, 4, 5][f['acmod']] + f['lfe']
    total = sum(s for _, s, _, _ in units)
    kbps = round(len(units[0][0]) * 8 * rate / n / 1000)
    entry = box(b'ec-3' if f['eac3'] else b'ac-3',
                bytes(6) + struct.pack('>H', 1) + bytes(8) + struct.pack('>HH', min(channels, 2), 16) + bytes(4) +
                struct.pack('>I', rate << 16), specific(f, deps, kbps))
    sizes = [len(u) for u, _, _, _ in units]
    stbl_wo_stco = (full(b'stsd', 0, 0, struct.pack('>I', 1), entry) +
                    full(b'stts', 0, 0, struct.pack('>III', 1, len(units), n)) +
                    full(b'stsc', 0, 0, struct.pack('>IIII', 1, 1, len(units), 1)) +
                    full(b'stsz', 0, 0, struct.pack('>II', 0, len(units)), b''.join(struct.pack('>I', s) for s in sizes)))

    def moov(chunk_offset):
        stbl = box(b'stbl', stbl_wo_stco, full(b'stco', 0, 0, struct.pack('>II', 1, chunk_offset)))
        minf = box(b'minf', full(b'smhd', 0, 0, bytes(4)),
                   box(b'dinf', full(b'dref', 0, 0, struct.pack('>I', 1), full(b'url ', 0, 1))), stbl)
        mdia = box(b'mdia', full(b'mdhd', 0, 0, struct.pack('>IIII', 0, 0, rate, total), struct.pack('>HH', 0x55c4, 0)),
                   full(b'hdlr', 0, 0, bytes(4), b'soun', bytes(12), b'audio2mp4\0'), minf)
        matrix = struct.pack('>9I', 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000)
        tkhd = full(b'tkhd', 0, 3, struct.pack('>IIIII', 0, 0, 1, 0, total * 1000 // rate), bytes(8),
                    struct.pack('>hhhH', 0, 0, 0x100, 0), matrix, struct.pack('>II', 0, 0))
        mvhd = full(b'mvhd', 0, 0, struct.pack('>IIII', 0, 0, 1000, total * 1000 // rate),
                    struct.pack('>IH', 0x10000, 0x100), bytes(10), matrix, bytes(24), struct.pack('>I', 2))
        return box(b'moov', mvhd, box(b'trak', tkhd, mdia))

    ftyp = box(b'ftyp', b'isom', struct.pack('>I', 0x200), b'isomiso2mp41')
    head = ftyp + moov(0)
    data = b''.join(u for u, _, _, _ in units)
    out = ftyp + moov(len(head) + 8) + struct.pack('>I4s', 8 + len(data), b'mdat') + data
    open(dst, 'wb').write(out)
    print('%d units of %d samples, %d Hz, %d channels, %.3f s' % (len(units), n, rate, channels, total / rate))

if __name__ == '__main__':
    main()
