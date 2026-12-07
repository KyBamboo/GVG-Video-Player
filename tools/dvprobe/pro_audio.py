# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""DVCPRO50's four sound channels and DVCPRO HD's eight, which no real file here has (the DVCPRO50 AVIs hold silence
in theirs, the QuickTime files and the MXF none): real frames of each kind with their audio DIF blocks filled as
SMPTE 314M and 370M lay sound out (4.6.2.2's shuffling, table 15's AAUX packs: AS in pack 3 of even sequences and
0 of odd ones, ASC after it), every channel its own tone with error codes (8000h) here and there.

    py -3.11 pro_audio.py

Checks that GVG's decoder (build/dvtest.dll, dt_audio) reads every channel back exactly, the error codes held as
dv_decode_audio holds them; that a pair whose two blocks both say AUDIO MODE 1111b (invalid) has no sound, and one
with a good block has; 525/60's five-frame sequence (1600, 1602, 1602, 1602, 1602 samples). Then each kind as a raw
.dif file in build/proaudio, two seconds: each of the player's tracks (gvg --compare --audio --track N --dump) must
be its pair sample for sample, and open in the player as its own (--audio-track N; the log says which channels)."""
import ctypes, os, subprocess, sys
import numpy as np
import dvlib as D
from c_check import DLL
import real_hd as H

DLL.dt_audio.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p,
                         ctypes.c_void_p]
OUT = os.path.join(D.ROOT, 'build', 'proaudio')
GVG = os.path.join(D.ROOT, 'build', 'gvg.exe')
KINDS = [  # name, file with real frames of the kind, its DIF channels, STYPE (audio blocks: 2 = 4, 3 = 8)
    ('dvcpro50_625', 'DVCPRO50_PCM_24BE.mov', 2, 2),
    ('dvcprohd_1080i50', 'DVCPROHD_1080i50.mov', 4, 3),
    ('dvcprohd_720p60', os.path.join('720p', '720p60_DVCProHD_problem.mxf'), 4, 3),
]
ERRORS = (100, 101, 777, 1500)  # samples of each channel set to the error code (none at a frame's start)


def layout(half):
    """4.6.2.2: for sample n (0 to 9 half 36 - 1), its DIF sequence (in the first half; + half for the second
    channel), audio DIF block and byte."""
    n = np.arange(9 * half * 36)
    seq = (n // 3 + 2 * (n % 3)) % half
    blk = 3 * (n % 3) + (n % (9 * half)) // (3 * half)
    pos = 8 + 2 * (n // (9 * half))
    return seq, blk, pos


def tone(ch, start, count, rate=48000):
    """Channel ch's samples start..start+count: a tone of its own, as 16-bit values (never -32768)."""
    t = (np.arange(start, start + count) / rate).astype(np.float64)
    v = np.round(9000 * np.sin(2 * np.pi * (220 * (ch + 1)) * t) + 3000 * np.sin(2 * np.pi * 37 * (ch + 2) * t))
    return v.astype(np.int32)


def as_pack(af_size, mode, pal, stype):
    """Table 16: LF 0, AF SIZE; CHN 00, AUDIO MODE; 50/60, STYPE; SMP 48 kHz, QU 16 bits (reserved bits 1)."""
    return bytes([0x50, 0x40 | af_size, 0x10 | mode, 0xC0 | pal << 5 | stype, 0xC0])


ASC = bytes([0x51, 0x3C, 0xCF, 0xA0, 0xFF])  # table 17: copy free, emphasis off, not a start or end, normal speed


def fill(frame, pal, chans, stype, samples, start, invalid=()):
    """The frame (bytearray) with sound in every DIF channel: channel k (0-based, of 2 chans) samples start..start+
    samples of its tone, ERRORS set to 8000h, the rest of the capacity arbitrary; AUDIO MODE 1111b in the blocks of
    the channels in invalid. Returns the channels' values as written (samples of each)."""
    half = 6 if pal else 5
    seq, blk, pos = layout(half)
    cap = len(seq)
    chan = (12 if pal else 10) * 12000
    af = (24 if pal else 20 if samples == 1600 else 22)
    written = []
    for k in range(2 * chans):
        c, h = divmod(k, 2)
        v = np.concatenate([tone(k, start, samples), np.random.randint(-32767, 32768, cap - samples)])
        for e in ERRORS:
            if e < samples:
                v[e] = -32768
        written.append(v[:samples].copy())
        u = (v & 0xFFFF).astype(np.uint16)
        base = c * chan + ((seq + h * half) * 150 + 6 + blk * 16) * 80 + pos
        buf = np.frombuffer(frame, np.uint8)  # (a view: writes go to the frame)
        buf[base] = u >> 8
        buf[base + 1] = u & 255
        for s in range(h * half, (h + 1) * half):
            for b in range(9):
                at = c * chan + (s * 150 + 6 + b * 16) * 80 + 3
                frame[at:at + 5] = b'\xff' * 5
            asn, ascn = (3, 4) if s % 2 == 0 else (0, 1)
            mode = 15 if k in invalid else h
            at = c * chan + (s * 150 + 6 + asn * 16) * 80 + 3
            frame[at:at + 5] = as_pack(af, mode, pal, stype)
            at = c * chan + (s * 150 + 6 + ascn * 16) * 80 + 3
            frame[at:at + 5] = ASC
    return written


def held(v):
    """dv_decode_audio's floats for values with error codes: each the last good one before it."""
    out = v.astype(np.float64)
    good = v != -32768
    first = out[np.argmax(good)]
    last = first
    for i in range(len(v)):
        if good[i]:
            last = out[i]
        else:
            out[i] = last
    return (out / 32768).astype(np.float32)


def decode(frame, dif):
    out = np.zeros(2 * 1944, np.float32)
    hold = np.zeros(2, np.float32)
    info = (ctypes.c_int32 * 4)()
    n = DLL.dt_audio(bytes(frame), len(frame), dif, out.ctypes.data_as(ctypes.c_void_p),
                     hold.ctypes.data_as(ctypes.c_void_p), info)
    return (out[:2 * n].reshape(-1, 2) if n >= 0 else None), list(info)


def main():
    os.makedirs(OUT, exist_ok=True)
    np.random.seed(1)
    bad = 0
    for name, src, chans, stype in KINDS:
        path = os.path.join(H.FOLDER, src)
        if not os.path.exists(path):
            print('%s: no %s' % (name, src))
            continue
        with open(path, 'rb') as f:
            frames = H.find_frames(f.read())
        frames = [bytearray(fr) for fr in frames[:60]]
        pal = frames[0][3] >> 7
        seqs = 12 if pal else 10
        if len(frames[0]) != chans * seqs * 12000:
            print('%s: frames of %d bytes, not %d channels' % (name, len(frames[0]), chans))
            bad += 1
            continue
        # every pair of one frame, exactly
        fr = bytearray(frames[0])
        samples = 1920 if pal else 1602
        written = fill(fr, pal, chans, stype, samples, 0)
        for c in range(chans):
            got, info = decode(fr, c)
            ok = got is not None and info == [48000, samples, 0, 4 if stype == 2 else 8] and len(got) == samples
            ok = ok and np.array_equal(got[:, 0], held(written[2 * c])) and np.array_equal(got[:, 1], held(written[2 * c + 1]))
            print('%s: CH%d, CH%d %s' % (name, 2 * c + 1, 2 * c + 2, 'exact' if ok else 'WRONG %s' % info))
            bad += not ok
        # a pair with no sound (both blocks AUDIO MODE 1111b), and one with only its second channel's
        fr = bytearray(frames[0])
        fill(fr, pal, chans, stype, samples, 0, invalid=(0, 1, 2))
        none, _ = decode(fr, 0)
        half_ok, _ = decode(fr, 1)
        ok = none is None and half_ok is not None
        print('%s: AUDIO MODE 1111b in both blocks: %s; in one: %s' % (name, 'no sound' if none is None else 'SOUND',
                                                                      'sound' if half_ok is not None else 'NO SOUND'))
        bad += not ok
        # two seconds as a raw .dif, the tones running on from frame to frame (525/60: 1600, 1602, 1602, 1602, 1602)
        count = 50 if pal else 60
        data, first, at = [], [], 0
        for i in range(count):
            fr = bytearray(frames[i % len(frames)])
            n = 1920 if pal else 1600 if i % 5 == 0 else 1602
            w = fill(fr, pal, chans, stype, n, at)
            if not pal and i < 5:
                got, info = decode(fr, chans - 1)
                if got is None or len(got) != n:
                    print('%s: frame %d has %s samples, not %d' % (name, i, None if got is None else len(got), n))
                    bad += 1
            first.append([np.stack([held(w[2 * c]), held(w[2 * c + 1])], 1) for c in range(chans)])
            data.append(bytes(fr))
            at += n
        dif = os.path.join(OUT, name + '.dif')
        with open(dif, 'wb') as f:
            f.write(b''.join(data))
        prefix = os.path.join(OUT, name)
        for t in range(1, chans + 1):
            want = np.concatenate([f[t - 1] for f in first])
            if os.path.exists(prefix + '.ours.f32'):
                os.remove(prefix + '.ours.f32')
            subprocess.run([GVG, '--compare', dif, '--audio', '--track', str(t), '--frames', '2', '--dump', prefix],
                           capture_output=True)
            try:
                got = np.fromfile(prefix + '.ours.f32', np.float32).reshape(-1, 2)
                os.remove(prefix + '.ours.f32')
            except (OSError, ValueError):
                got = np.zeros((0, 2), np.float32)
            m = min(len(got), len(want))
            ok = m >= len(want) - 1920 and np.array_equal(got[:m], want[:m])
            print('%s: the player\'s track %d, %d samples: %s' % (
                name, t, m, 'CH%d and CH%d exactly' % (2 * t - 1, 2 * t) if ok else 'WRONG'))
            bad += not ok
        for t in range(1, chans + 1):
            r = subprocess.run([GVG, '--quit-after', '1', '--audio-track', str(t), dif], capture_output=True,
                               text=True, errors='replace', timeout=60)
            want_log = 'dv audio: 48000 Hz, 16-bit, 2 channels (CH%d, CH%d of %d)' % (2 * t - 1, 2 * t,
                                                                                    4 if stype == 2 else 8)
            ok = want_log in r.stderr and 'audio via GVG DV' in r.stderr
            print('%s: track %d %s' % (name, t, 'opens CH%d, CH%d' % (2 * t - 1, 2 * t) if ok else 'WRONG'))
            bad += not ok
    print('%d wrong' % bad)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
