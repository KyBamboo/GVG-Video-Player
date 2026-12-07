# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Clips for tests\\run_tests.ps1: each PCM layout the player should open, and LPCM alongside video.

Usage: clips.py DIR [PROGRAM_STREAM.mpg]  (with the program stream: its video with DVD LPCM for sound)
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import pcmlib as L

R = 48000
SECONDS = 8


def packets(d):
    """A program stream's packets: start code, position, size."""
    pos = 0
    while pos + 4 <= len(d):
        if d[pos:pos + 3] != b'\0\0\1':
            pos += 1
            continue
        code = d[pos + 3]
        n = 14 + (d[pos + 13] & 7) if code == 0xba else 4 if code == 0xb9 else 6 + (d[pos + 4] << 8 | d[pos + 5])
        yield code, pos, n
        pos += n


def pes_pts(p):
    return ((p[9] >> 1 & 7) << 30 | p[10] << 22 | (p[11] >> 1) << 15 | p[12] << 7 | p[13] >> 1) if p[7] & 0x80 else None


def with_dvd_lpcm(src, dst, bits=16, channels=2, rate=R):
    """The program stream's video, its audio replaced by DVD LPCM from the audio's first timestamp to its last."""
    d = open(src, 'rb').read()
    audio = [pes_pts(d[p:p + 14]) for c, p, n in packets(d) if 0xc0 <= c <= 0xdf]
    audio = [t for t in audio if t is not None]
    first, last = audio[0], audio[-1]
    frames = ((last - first) * rate // 90000) & ~1
    v, _ = L.reduce(L.signal(frames, channels), bits)
    data = L.dvd_group(v, bits)
    group = L.dvd_group_bytes(channels, bits)
    per = 2000 // group * group
    per_frame = group / 2
    out = bytearray()
    at, fn, due, scr = 0, 0, False, first
    for c, p, n in packets(d):
        if 0xc0 <= c <= 0xdf:
            continue
        if c == 0xba:
            q = d[p + 4:p + 9]
            scr = (q[0] >> 3 & 7) << 30 | (q[0] & 3) << 28 | q[1] << 20 | (q[2] >> 3) << 15 | (q[2] & 3) << 13 | q[3] << 5 | q[4] >> 3
            due = True
        elif due and c != 0xbb and c != 0xbc:
            while at < len(data):  # up to a little ahead of the clock
                pts = first + int(at / per_frame) * 90000 // rate
                if pts > scr + 45000:
                    break
                piece = data[at:at + per]
                hdr = bytes([0xa0, 1, 0, 4, fn & 31, L.DVD_BITS[bits] << 6 | L.DVD_RATES[rate] << 4 | (channels - 1), 0x80])
                out += L.pes(0xbd, hdr + piece, pts)
                at += per
                fn += 1
            due = False
        out += d[p:p + n]
    open(dst, 'wb').write(out)


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    path = lambda n: os.path.join(out, n)
    s2 = L.signal(R * SECONDS, 2)
    s6 = L.signal(R * SECONDS, 6)
    v16, _ = L.reduce(s2, 16)
    v24, _ = L.reduce(s2, 24)
    w24, _ = L.reduce(s6, 24)
    L.wav(path('i24.wav'), L.fmt_chunk(1, 2, R, 24, 6), L.pack_int(v24, 3))
    L.wav(path('x51.wav'), L.fmt_chunk(1, 6, R, 24, 18, True, 24, 0x3f), L.pack_int(w24, 3))
    L.wav(path('f32.wav'), L.fmt_chunk(3, 2, R, 32, 8), (s2 / 2147483648.0).astype('<f4').tobytes())
    L.rf64(path('rf64.wav'), L.fmt_chunk(1, 2, R, 16, 4), L.pack_int(v16, 2))
    L.aiff(path('i16.aiff'), 2, R, 16, L.pack_int(v16, 2, big=True), R * SECONDS,
           tags=L.chunk(b'NAME', b'A title', True) + L.chunk(b'AUTH', b'An artist', True))
    L.au(path('i16.au'), 3, 2, R, L.pack_int(v16, 2, big=True))
    L.mka(path('i16.mka'), b'A_PCM/INT/LIT', L.pack_int(v16, 2), 2, R, 16, 4)
    L.mov(path('i16.mov'), b'sowt', L.pack_int(v16, 2), 2, R, 4, 16, stsz_one=True)
    L.asf(path('i16.asf'), L.fmt_chunk(1, 2, R, 16, 4) + b'\0\0', L.pack_int(v16, 2), 4, R)
    # MS ADPCM, which isn't ours: it has to get past our reader to Windows' decoder
    coefs = [(256, 0), (512, -256), (0, 0), (192, 64), (240, 0), (460, -208), (392, -232)]
    extra = struct.pack('<HH', 1012, 7) + b''.join(struct.pack('<hh', *c) for c in coefs)
    fmt = struct.pack('<HHIIHHH', 2, 1, 22050, 22050 * 512 // 1012, 512, 4, len(extra)) + extra
    block = struct.pack('<BHhh', 0, 16, 0, 0) + bytes([0x12, 0xf1] * 252) + b'\x12'
    L.wav(path('adpcm.wav'), fmt, block * 200)
    L.dvd_lpcm_ps(path('dvd24.vob'), s2, R, 24)
    L.bd_lpcm_ts(path('bd51.m2ts'), s6, R, 24, 9)
    if len(sys.argv) > 2:
        with_dvd_lpcm(sys.argv[2], path('dvdv.vob'))


if __name__ == '__main__':
    main()
