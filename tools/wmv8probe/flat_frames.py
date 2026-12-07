# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The encoder's key frame of a flat picture: after the header every macroblock should code the same thing (no AC,
DC differences of zero), so the macroblock bits repeat. Prints the header fields and the repeating unit.

  python flat_frames.py [WMV1|WMV2] [Y U V]
"""
import sys
import w8lib as L

tag = sys.argv[1] if len(sys.argv) > 1 else 'WMV1'
yuv = [int(a) for a in sys.argv[2:5]] if len(sys.argv) > 4 else [128, 128, 128]
w, h = 176, 144
n_mb = (w // 16) * (h // 16)
for kbps in (2000, 300):
    units, keys, times, priv = L.encode(tag, L.flat(w, h, *yuv, n=2), w, h, kbps)
    bits = L.bits_of(units[0])
    r = L.Reader(bits)
    if tag == 'WMV1':
        hdr = dict(type=r.u(2), q=r.u(5), slice=r.u(5), fps=r.u(5), kbit=r.u(11), flip=r.u(1))
        hdr['per_mb_rl'] = r.u(1) if hdr['kbit'] > 50 else 0
    else:
        hdr = dict(type=r.u(1), x7=r.u(7), q=r.u(5), j=r.u(1))
        hdr['per_mb_rl'] = r.u(1)
    if not hdr['per_mb_rl']:
        for k in ('rl_chroma', 'rl'):
            hdr[k] = 0 if r.peek(1) == '0' else (1 if r.peek(2) == '10' else 2)
            r.pos += 1 if hdr[k] == 0 else 2
    hdr['dc'] = r.u(1)
    rest = bits[r.pos:]
    print('%s %d kbps %d bytes: %s; %d bits after the header for %d macroblocks (%.2f each)' % (
        tag, kbps, len(units[0]), hdr, len(rest), n_mb, len(rest) / n_mb))
    # the shortest period p such that rest[:p * (n_mb - 2)] repeats
    for p in range(4, 120):
        body = rest[p:p * (n_mb - 1)]
        if body and all(body[i] == body[i % p] for i in range(len(body))):
            print('  repeats every %d bits from the second macroblock: %s; first macroblock %s; left %r' % (
                p, rest[p:2 * p], rest[:p], rest[p * n_mb:]))
            break
    else:
        print('  no simple period; first 160 bits', rest[:160])
