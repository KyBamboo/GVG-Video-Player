# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""An AVIF still's AV1 data (its primary item, its av1C's sequence header) as an IVF video of n frames: HDR video
for tests out of HDR AVIF test files (run_tests.ps1 makes build\\testmedia\\hdr_pq.ivf from Netflix's PQ one).

Usage: avif_to_ivf.py IN.avif OUT.ivf [FRAMES]
"""
import struct, sys


def boxes(d, start, end):
    i = start
    while i + 8 <= end:
        size, kind = struct.unpack('>I4s', d[i:i + 8])
        hdr = 8
        if size == 1:
            size = struct.unpack('>Q', d[i + 8:i + 16])[0]
            hdr = 16
        elif size == 0:
            size = end - i
        yield kind.decode('latin-1'), i + hdr, i + size
        i += size


def find(d, start, end, kind):
    for k, s, e in boxes(d, start, end):
        if k == kind:
            return s, e
    return None


src, dst, frames = sys.argv[1], sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 30
d = open(src, 'rb').read()
ms, me = find(d, 0, len(d), 'meta')
ms += 4  # (a full box)
ps, pe = find(d, ms, me, 'pitm')
primary = struct.unpack('>H', d[ps + 4:ps + 6])[0]
ls, le = find(d, ms, me, 'iloc')
ver = d[ls]
p = ls + 4
osz, lsz = d[p] >> 4, d[p] & 15
bsz, isz = d[p + 1] >> 4, (d[p + 1] & 15 if ver in (1, 2) else 0)
p += 2
count = struct.unpack('>H' if ver < 2 else '>I', d[p:p + (2 if ver < 2 else 4)])[0]
p += 2 if ver < 2 else 4
rd = lambda n: (int.from_bytes(d[p:p + n], 'big') if n else 0)
data = None
for _ in range(count):
    item = int.from_bytes(d[p:p + (2 if ver < 2 else 4)], 'big'); p += 2 if ver < 2 else 4
    if ver in (1, 2):
        p += 2  # construction method
    p += 2  # data reference index
    base = rd(bsz); p += bsz
    ext = struct.unpack('>H', d[p:p + 2])[0]; p += 2
    chunks = []
    for _ in range(ext):
        if ver in (1, 2) and isz:
            p += isz
        off = rd(osz); p += osz
        ln = rd(lsz); p += lsz
        chunks.append(d[base + off:base + off + ln])
    if item == primary:
        data = b''.join(chunks)
# its av1C (the first in ipco: these files have one picture)
prs, pre = find(d, ms, me, 'iprp')
cs, ce = find(d, prs, pre, 'ipco')
avs, ave = find(d, cs, ce, 'av1C')
config_obus = d[avs + 4:ave]
w = h = 0
iss = find(d, cs, ce, 'ispe')
if iss:
    w, h = struct.unpack('>II', d[iss[0] + 4:iss[0] + 12])
tu = b'\x12\x00' + config_obus + data  # temporal delimiter, sequence header, the frame
out = bytearray(b'DKIF' + struct.pack('<HH4sHHIIII', 0, 32, b'AV01', w, h, 30, 1, frames, 0))
for k in range(frames):
    out += struct.pack('<IQ', len(tu), k) + tu
open(dst, 'wb').write(out)
print('%dx%d, %d bytes a frame (%d of sequence header), %d frames' % (w, h, len(tu), len(config_obus), frames))
