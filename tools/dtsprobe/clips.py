# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Clips for tests\\run_tests.ps1: a small DTS encoder, and the files around its frames.

The encoder is the decoder's filter bank turned round (dtslib.Synth, coefficients from src/dts_tables.h)
with plain quantizers: a different tone per channel and an LFE tone, 5.1 at 48 kHz in 512-sample frames.
Decoding it gives back the tones.
Usage: clips.py DIR [PROGRAM_STREAM.mpg]  (with the program stream: its video with DTS for sound)
"""
import math, os, re, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)  # also under python -I
sys.path.insert(0, os.path.join(HERE, '..', 'pcmprobe'))
import numpy as np
import dtslib as L
import dtscheck as C
import pcmlib as P

HEADER = os.path.join(HERE, '..', '..', 'src', 'dts_tables.h')
GAIN = 2 ** 0.5 * 128 / 2 ** 23
SAMPLES = 512        # a frame's, per channel
RATE = 48000
ABITS = 14           # 2048 levels
BANDS = 24


def table(src, name):
    a = src[src.index(name):]
    a = a[a.index('{'):a.index('};')]
    return [float(x) for x in re.findall(r'-?\d+\.?\d*(?:e[-+]?\d+)?', a)]


def tones(frames, channels=5, level=0.25):
    """C L R SL SR: a tone each. The stream's channel order."""
    t = np.arange(frames * SAMPLES)
    out = np.zeros((channels, frames * SAMPLES))
    for c in range(channels):
        out[c] = level * np.sin(2 * math.pi * (300 + 220 * c) * t / RATE)
    return out


def encode(signal, lfe_hz=70.0):
    """Core frames for 5.1: the subband samples of each channel through plain quantizers."""
    src = open(HEADER).read()
    synth = L.Synth(table(src, 'dts_fir_lossy[512]'))
    rms7 = table(src, 'dts_rms7[128]')
    step = table(src, 'dts_step_lossy[27]')[ABITS] / 2 ** 22
    slots = signal.shape[1] // 32
    sub = np.stack([synth.invert(signal[c] / GAIN, 4) for c in range(signal.shape[0])])
    top = (1 << (ABITS - 4)) - 1
    scale_index = next(i for i, v in enumerate(rms7) if v * step * top > np.abs(sub).max())
    level = rms7[scale_index] * step
    q = np.rint(sub / level).astype(int)
    lfe_scale = 80
    lfe_level = rms7[lfe_scale] * 0.035
    frames = []
    chs = signal.shape[0]
    per = SAMPLES // 32
    for f in range(slots // per):
        h = L.Bits()
        h.put(0x7ffe8001, 32); h.put(1, 1); h.put(31, 5); h.put(0, 1); h.put(per - 1, 7)
        at = len(h.parts)
        h.put(0, 14); h.put(9, 6); h.put(13, 4); h.put(24, 5)  # C L R SL SR, 48 kHz
        h.put(0, 1); h.put(0, 1); h.put(0, 1); h.put(0, 1); h.put(0, 1); h.put(0, 3); h.put(0, 1); h.put(0, 1)
        h.put(2, 2)  # LFE, 64 times
        h.put(1, 1); h.put(0, 1); h.put(7, 4); h.put(0, 2); h.put(6, 3); h.put(0, 1); h.put(0, 1); h.put(0, 4)
        h.put(0, 4); h.put(chs - 1, 3)
        for c in range(chs): h.put(BANDS - 2, 5)
        for c in range(chs): h.put(BANDS - 1, 5)
        for c in range(chs): h.put(0, 3)
        for c in range(chs): h.put(3, 2)
        for c in range(chs): h.put(6, 3)
        for c in range(chs): h.put(6, 3)
        for c in range(chs): h.put(1, 1)
        for n in range(1, 5):
            for c in range(chs): h.put(3, 2)
        for n in range(5, 10):
            for c in range(chs): h.put(7, 3)
        nssc = per // 8
        h.put(nssc - 1, 2); h.put(0, 3)
        for c in range(chs):
            for b in range(BANDS): h.put(0, 1)
        for c in range(chs):
            for b in range(BANDS): h.put(ABITS, 5)
        if nssc > 1:
            for c in range(chs):
                for b in range(BANDS): h.put(0, 2)
        for c in range(chs):
            for b in range(BANDS): h.put(scale_index, 7)
        # LFE
        for i in range(2 * 2 * nssc):
            n = (f * 2 * 2 * nssc + i) * 64
            v = 0.2 * math.sin(2 * math.pi * lfe_hz * n / RATE)
            h.put(int(round(v * 2 ** 23 / lfe_level)), 8)
        h.put(lfe_scale, 8)
        for s in range(nssc):
            for c in range(chs):
                for b in range(BANDS):
                    for m in range(8):
                        h.put(q[c, f * per + 8 * s + m, b], ABITS - 3)
        h.put(0xffff, 16)
        size = max(len(h.tobytes()), 96)
        h.parts[at] = (size - 1, 14)
        frames.append(h.tobytes().ljust(size, bytes(1)))
    return frames


def with_dts(src, dst, frames):
    """The program stream's video, its audio replaced by these frames in a DVD's sub-stream."""
    d = open(src, 'rb').read()
    import importlib.util
    spec = importlib.util.spec_from_file_location('pcmclips', os.path.join(HERE, '..', 'pcmprobe', 'clips.py'))
    PC = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(PC)
    audio = [PC.pes_pts(d[p:p + 14]) for c, p, n in PC.packets(d) if 0xc0 <= c <= 0xdf]
    audio = [t for t in audio if t is not None]
    first = audio[0]
    i, due, scr = 0, False, first
    out = bytearray()
    for c, p, n in PC.packets(d):
        if 0xc0 <= c <= 0xdf:
            continue
        if c == 0xba:
            q = d[p + 4:p + 9]
            scr = (q[0] >> 3 & 7) << 30 | (q[0] & 3) << 28 | q[1] << 20 | (q[2] >> 3) << 15 | (q[2] & 3) << 13 | q[3] << 5 | q[4] >> 3
            due = True
        elif due and c != 0xbb and c != 0xbc:
            while i < len(frames):
                pts = first + i * SAMPLES * 90000 // RATE
                if pts > scr + 45000:
                    break
                data = frames[i]
                for at in range(0, len(data), 2000):
                    out += P.pes(0xbd, bytes([0x88, 1, 0, 1]) + data[at:at + 2000], pts if at == 0 else None)
                i += 1
            due = False
        out += d[p:p + n]
    open(dst, 'wb').write(out)


def write_mp4(path, frames):
    """An MP4 with a 'dtsc' track: a frame to a sample."""
    size = len(frames[0])
    assert all(len(f) == size for f in frames)
    entry = P.box(b'dtsc', bytes(6) + struct.pack('>H', 1) + bytes(8) + struct.pack('>HHHHI', 6, 16, 0, 0, RATE << 16))
    count = len(frames)

    def moov(off):
        stbl = P.box(b'stbl', P.full(b'stsd', 0, 0, struct.pack('>I', 1), entry),
                     P.full(b'stts', 0, 0, struct.pack('>III', 1, count, SAMPLES)),
                     P.full(b'stsc', 0, 0, struct.pack('>IIII', 1, 1, count, 1)),
                     P.full(b'stsz', 0, 0, struct.pack('>II', size, count)),
                     P.full(b'stco', 0, 0, struct.pack('>II', 1, off)))
        minf = P.box(b'minf', P.full(b'smhd', 0, 0, bytes(4)),
                     P.box(b'dinf', P.full(b'dref', 0, 0, struct.pack('>I', 1), P.full(b'url ', 0, 1))), stbl)
        mdia = P.box(b'mdia', P.full(b'mdhd', 0, 0, struct.pack('>IIII', 0, 0, RATE, count * SAMPLES), struct.pack('>HH', 0x55c4, 0)),
                     P.full(b'hdlr', 0, 0, bytes(4), b'soun', bytes(12), b'sound\0'), minf)
        mat = struct.pack('>9I', 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000)
        ms = count * SAMPLES * 1000 // RATE
        tkhd = P.full(b'tkhd', 0, 7, struct.pack('>IIIII', 0, 0, 1, 0, ms), bytes(8), struct.pack('>HHHH', 0, 0, 0x100, 0), mat, bytes(8))
        mvhd = P.full(b'mvhd', 0, 0, struct.pack('>IIII', 0, 0, 1000, ms), struct.pack('>IH', 0x10000, 0x100), bytes(10), mat, bytes(24), struct.pack('>I', 2))
        return P.box(b'moov', mvhd, P.box(b'trak', tkhd, mdia))

    ftyp = P.box(b'ftyp', b'isom', struct.pack('>I', 0x200), b'isom')
    head = len(ftyp) + len(moov(0)) + 8
    open(path, 'wb').write(ftyp + moov(head) + P.box(b'mdat', b''.join(frames)))


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    path = lambda n: os.path.join(out, n)
    seconds = 8
    frames = encode(tones(seconds * RATE // SAMPLES))
    open(path('dts51.dts'), 'wb').write(b''.join(frames))
    C.write_vob(path('dts51.vob'), frames)
    C.write_m2ts(path('dts51.m2ts'), frames)
    C.write_mka(path('dts51.mka'), frames)
    write_mp4(path('dts51.mp4'), frames)
    if len(sys.argv) > 2:
        with_dts(sys.argv[2], path('dtsv.vob'), frames)


if __name__ == '__main__':
    main()
