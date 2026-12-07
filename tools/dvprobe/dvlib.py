# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""DV (IEC 61834 / SMPTE 314M 25 Mb/s) probes: frames built by hand from SMPTE 314M-2005 (build/specs/dv, free from
SMPTE since 2026) and put to Windows' DV decoder ("DV Decoder MFT", fourcc dvsd, through build/wmvoracle.dll, which
gives its YUY2 as 4:2:2 planes here).

A frame: 10 DIF sequences (525/60) or 12 (625/50) of 150 DIF blocks of 80 bytes: a header block, 2 subcode, 3 VAUX,
then 9 times an audio block and 15 video blocks. A video block's 77 data bytes are one compressed macroblock (CM);
each 5 video blocks in a row make a video segment."""
import ctypes, os, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'wmvprobe'))
import wmvlib as W  # noqa: E402

SECTION = {'header': 0, 'subcode': 1, 'vaux': 2, 'audio': 3, 'video': 4}

# Table 25 (5.4): (run, amp) -> code (sign not included; amp 0 codes have none). Four codes are one digit short in
# the printed table, (7,1), (8,1), (1,16), (1,17), against their length column and Table 24: completed here.
VLC = {
    (0, 1): '00', (0, 2): '010', (1, 1): '0111', (0, 3): '1000', (0, 4): '1001', (2, 1): '10100', (1, 2): '10101',
    (0, 5): '10110', (0, 6): '10111', (3, 1): '110000', (4, 1): '110001', (0, 7): '110010', (0, 8): '110011',
    (5, 1): '1101000', (6, 1): '1101001', (2, 2): '1101010', (1, 3): '1101011', (1, 4): '1101100', (0, 9): '1101101',
    (0, 10): '1101110', (0, 11): '1101111', (7, 1): '11100000', (8, 1): '11100001', (9, 1): '11100010',
    (10, 1): '11100011', (3, 2): '11100100', (4, 2): '11100101', (2, 3): '11100110', (1, 5): '11100111',
    (1, 6): '11101000', (1, 7): '11101001', (0, 12): '11101010', (0, 13): '11101011', (0, 14): '11101100',
    (0, 15): '11101101', (0, 16): '11101110', (0, 17): '11101111', (11, 1): '111100000', (12, 1): '111100001',
    (13, 1): '111100010', (14, 1): '111100011', (5, 2): '111100100', (6, 2): '111100101', (3, 3): '111100110',
    (4, 3): '111100111', (2, 4): '111101000', (2, 5): '111101001', (1, 8): '111101010', (0, 18): '111101011',
    (0, 19): '111101100', (0, 20): '111101101', (0, 21): '111101110', (0, 22): '111101111', (5, 3): '1111100000',
    (3, 4): '1111100001', (3, 5): '1111100010', (2, 6): '1111100011', (1, 9): '1111100100', (1, 10): '1111100101',
    (1, 11): '1111100110', (0, 0): '11111001110', (1, 0): '11111001111', (6, 3): '11111010000',
    (4, 4): '11111010001', (3, 6): '11111010010', (1, 12): '11111010011', (1, 13): '11111010100',
    (1, 14): '11111010101', (2, 0): '111110101100', (3, 0): '111110101101', (4, 0): '111110101110',
    (5, 0): '111110101111', (7, 2): '111110110000', (8, 2): '111110110001', (9, 2): '111110110010',
    (10, 2): '111110110011', (7, 3): '111110110100', (8, 3): '111110110101', (4, 5): '111110110110',
    (3, 7): '111110110111', (2, 7): '111110111000', (2, 8): '111110111001', (2, 9): '111110111010',
    (2, 10): '111110111011', (2, 11): '111110111100', (1, 15): '111110111101', (1, 16): '111110111110',
    (1, 17): '111110111111'}
for _r in range(6, 62):
    VLC[(_r, 0)] = '1111110' + format(_r, '06b')
for _a in range(23, 256):
    VLC[(0, _a)] = '1111111' + format(_a, '08b')
EOB = '0110'


def check_vlc():
    """Prefix-free, and the Kraft sum (with the sign bits)."""
    codes = [(c + ('s' if k[1] else '')) for k, c in VLC.items()] + [EOB]
    plain = sorted(c.rstrip('s') for c in codes)
    for a, b in zip(plain, plain[1:]):
        assert not b.startswith(a), (a, b)
    return sum(2.0 ** -len(c.replace('s', '0')) for c in codes)


def code(run, amp):
    """One (run, amp) pair, amp signed: the codes, falling back to (run - 1, 0) + (0, amp) where no code exists."""
    a, s = abs(amp), '1' if amp < 0 else '0'
    if (run, a) in VLC:
        return VLC[run, a] + (s if a else '')
    if a == 0:
        raise ValueError('no code for a run of %d with amplitude 0' % run)
    return VLC[(run - 1, 0)] + VLC[(0, a)] + s


def dif_id(section, dseq, dbn, fsc=0):
    return bytes([(section << 5) | 0x1F, (dseq << 4) | (fsc << 3) | 0x07, dbn])


def header_block(dseq, pal, apt=0):
    d = bytearray([0xFF] * 77)
    d[0] = (0x80 if pal else 0) | 0x3F
    d[1] = 0xF8 | apt
    for i in (2, 3, 4):
        d[i] = 0x78 | apt  # TF = 0 (valid), reserved bits, AP
    return dif_id(0, dseq, 0) + bytes(d)


def frame(pal, cm, vaux=None, audio=None):
    """A whole frame. cm(dseq, dbn) gives video block dbn's 77 bytes (a compressed macroblock); vaux(dseq, n),
    audio(dseq, n) their blocks' 77 bytes (0xFF if None)."""
    out = bytearray()
    for s in range(12 if pal else 10):
        out += header_block(s, pal)
        for n in range(2):
            out += dif_id(1, s, n) + bytes([0xFF] * 77)
        for n in range(3):
            out += dif_id(2, s, n) + (vaux(s, n) if vaux else bytes([0xFF] * 77))
        for g in range(9):
            out += dif_id(3, s, g) + (audio(s, g) if audio else bytes([0xFF] * 77))
            for v in range(15):
                n = 15 * g + v
                out += dif_id(4, s, n) + cm(s, n)
    return bytes(out)


def cm_bytes(bits, sta=0, qno=0):
    """A compressed macroblock from the bits of its six areas (after STA and QNO): byte 3 STA and QNO, then the
    areas' bytes (bits padded with 1s... the caller lays them out)."""
    raise NotImplementedError


def areas(blocks, sta=0, qno=0, fill='0'):
    """A 4:1:1 / 4:2:0 compressed macroblock: STA, QNO, then six fixed areas (Y0-Y3 14 bytes, CR and CB 10) each
    holding its block's bits from the start (DC, mode, class, AC codes, EOB) and padded with `fill` (no overflow)."""
    out = format(sta, '04b') + format(qno, '04b')
    for k, b in enumerate(blocks):
        size = 112 if k < 4 else 80
        assert len(b) <= size, (k, len(b))
        out += b + fill * (size - len(b))
    assert len(out) == 77 * 8
    return int(out, 2).to_bytes(77, 'big')


def dc_block(dc, mode=0, cls=0, ac=''):
    """A block's bits: DC (9 bits, two's complement), mode, class (2), AC codes, EOB."""
    return format(dc & 0x1FF, '09b') + str(mode) + format(cls, '02b') + ac + EOB


def decode(frames, pal, fourcc='dvsd'):
    """Windows' DV decoder: per frame (Y, Cb, Cr) as 4:2:2 planes (chroma half width, full height)."""
    d = W.oracle()
    d.wv_yuy2_full(1)
    w, h = 720, 576 if pal else 480
    try:
        data = b''.join(frames)
        sizes = (ctypes.c_int32 * len(frames))(*[len(f) for f in frames])
        fsize = w * h * 2
        cap = fsize * (len(frames) + 2)
        out = np.zeros(cap, np.uint8)
        times = (ctypes.c_int64 * (len(frames) + 2))()
        info = (ctypes.c_int32 * 3)()
        r = d.wv_decode(W.fourcc(fourcc), w, h, b'', 0, data, sizes, len(frames), out.ctypes.data_as(ctypes.c_void_p),
                        cap, times, len(frames) + 2, info)
    finally:
        d.wv_yuy2_full(0)
    if r < 0:
        raise RuntimeError('wv_decode: %d' % r)
    res = []
    for i in range(r):
        f = out[i * fsize:(i + 1) * fsize]
        y = f[:w * h].reshape(h, w)
        cb = f[w * h:w * h + w * h // 2].reshape(h, w // 2)
        cr = f[w * h + w * h // 2:].reshape(h, w // 2)
        res.append((y, cb, cr))
    return res
