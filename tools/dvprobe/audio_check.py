# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""DV's sound in real files: the player's (gvg --compare --audio) against Windows'. Windows' AVI reader splits
type-1 DV AVIs into video and sound, decoding the sound from the DIF frames, but only from AVIs, and it goes by
the AVI's DVINFO for the format (a DVINFO that says 48 kHz over 32 kHz frames gets them resampled): so each file's
sound frames (raw DV's frames, type-1 AVI's chunks, QuickTime's 'dvca' track's) are put in a type-1 AVI whose
DVINFO has the frames' own AAUX and VAUX packs, for Windows, while the player reads the file itself. (A DVINFO whose
first source pack says the sound is invalid, AUDIO MODE 1111, gets "no audio stream", but the frames' own modes are
ignored: it's made valid here.)

Invalid samples (the error code): Windows has the last good one before in the frame, or for one at the frame's
start the next; for a run of them at a frame's start, a value from none of the stream's samples (336 and 18464
in two probes, 25504 in a real dropout), which these comparisons leave out.

The two are compared frame by frame. Windows takes each frame's length from the source pack where it should be, in
sequence 0's audio block 3, whatever is there (a dropout's FFh: AF_SIZE 63, past what the frame holds); GVG from
the first source pack in the frame's first audio block. Where they differ, the samples both have are compared.

    py -3.11 audio_check.py [--only NAME] [FILE...]   (default: every file in build\\samples\\dv with DV sound)"""
import os, re, struct, subprocess, sys, tempfile
import numpy as np
import real_files as R

WORK = os.path.join(tempfile.gettempdir(), 'gvg_dvaudio')


def boxes_of(d, at, end):
    while at + 8 <= end:
        size, typ = struct.unpack('>I4s', d[at:at + 8])
        hdr = 8
        if size == 1:
            size, hdr = struct.unpack('>Q', d[at + 8:at + 16])[0], 16
        elif size == 0:
            size = end - at
        if size < hdr:
            return
        yield typ, at + hdr, at + size
        at += size


def find_boxes(d, at, end, path):
    for typ, b, e in boxes_of(d, at, end):
        if typ == path[0]:
            yield from ([(b, e)] if len(path) == 1 else find_boxes(d, b, e, path[1:]))


def mov_sound(d):
    """The DIF frames of a QuickTime file's 'dvca' track (its version 1 sound description: samples a packet, bytes a
    frame; stsc counts samples), or None."""
    for b, e in find_boxes(d, 0, len(d), [b'moov', b'trak']):
        st = dict((t, (bb, ee)) for t, bb, ee in boxes_of(d, *next(find_boxes(d, b, e, [b'mdia', b'minf', b'stbl']))))
        sd = st[b'stsd'][0]
        if d[sd + 12:sd + 16] != b'dvca':
            continue
        spp, bpf = struct.unpack('>I4xI', d[sd + 8 + 36:sd + 8 + 48])
        b0 = st[b'stsc'][0]
        runs = [struct.unpack('>III', d[b0 + 8 + 12 * i:b0 + 20 + 12 * i]) for i in
                range(struct.unpack('>I', d[b0 + 4:b0 + 8])[0])]
        key = b'stco' if b'stco' in st else b'co64'
        b0 = st[key][0]
        nc = struct.unpack('>I', d[b0 + 4:b0 + 8])[0]
        chunks = struct.unpack('>%d%s' % (nc, 'I' if key == b'stco' else 'Q'), d[b0 + 8:b0 + 8 + nc * (4 if
                                                                                                      key == b'stco' else 8)])
        out = []
        for c, at in enumerate(chunks):
            per = [r[1] for r in runs if r[0] <= c + 1][-1]
            for k in range((per + spp // 2) // spp):
                out.append(d[at + k * bpf:at + (k + 1) * bpf])
        return out
    return None


def sound_frames(path):
    d = open(path, 'rb').read()
    if path.lower().endswith(('.mov', '.mp4')):
        return mov_sound(d)
    return R.file_frames(path, d)


def first_pack(f, header, from_seq, to_seq, section):
    """A pack's PC1..PC4 from the first block of the section (6: audio, 3: VAUX) in the sequences that has it."""
    for s in range(from_seq, to_seq):
        blocks = [s * 150 + 6 + a * 16 for a in range(9)] if section == 6 else [s * 150 + 3 + b for b in range(3)]
        for b in blocks:
            for p in range(1 if section == 6 else 15):
                pk = f[b * 80 + 3 + 5 * p:b * 80 + 8 + 5 * p]
                if pk[0] == header:
                    return pk[1:]
    return b'\xff' * 4


def type1_avi(path, frames):
    pal = frames[0][3] >> 7
    half = 6 if pal else 5
    f = frames[0]
    src = bytearray(first_pack(f, 0x50, 0, half, 6))
    if (src[1] & 15) == 15:
        src[1] &= 0xF0
    dvinfo = (bytes(src) + first_pack(f, 0x51, 0, half, 6) + first_pack(f, 0x50, half, 2 * half, 6)
              + first_pack(f, 0x51, half, 2 * half, 6) + first_pack(f, 0x60, 0, 2, 3) + first_pack(f, 0x61, 0, 2, 3)
              + b'\0' * 8)
    n, big = len(frames), max(map(len, frames))
    scale, rate = (1, 25) if pal else (1001, 30000)

    def ck(i, b):
        return i + struct.pack('<I', len(b)) + b + (b'\0' if len(b) & 1 else b'')

    def lst(kind, *parts):
        body = kind + b''.join(parts)
        return b'LIST' + struct.pack('<I', len(body)) + body
    h = 576 if pal else 480
    avih = struct.pack('<10I4I', 1000000 * scale // rate, big * rate // scale, 0, 0x10, n, 0, 1, big, 720, h, 0, 0, 0, 0)
    strh = b'iavsdvsd' + struct.pack('<IHHIIIIIIiI4h', 0, 0, 0, 0, scale, rate, 0, n, big, -1, 0, 0, 0, 720, h)
    hdrl = lst(b'hdrl', ck(b'avih', avih), lst(b'strl', ck(b'strh', strh), ck(b'strf', dvinfo)))
    movi, idx = [], []
    at = 4
    for fr in frames:
        idx.append(b'00__' + struct.pack('<III', 0x10, at, len(fr)))
        c = ck(b'00__', fr)
        movi.append(c)
        at += len(c)
    body = b'AVI ' + hdrl + lst(b'movi', b''.join(movi)) + ck(b'idx1', b''.join(idx))
    with open(path, 'wb') as o:
        o.write(b'RIFF' + struct.pack('<I', len(body)) + body)


MIN = {(0, 0): 1580, (0, 1): 1896, (1, 0): 1452, (1, 1): 1742, (2, 0): 1053, (2, 1): 1264}


def lengths(frames):
    """Each frame's samples, GVG's and Windows'."""
    pal = frames[0][3] >> 7
    half = 6 if pal else 5
    smp = (first_pack(frames[0], 0x50, 0, half, 6)[3] >> 3) & 7
    base = MIN[smp, pal]
    ours, win, last = [], [], base
    for f in frames:
        pc = first_pack(f, 0x50, 0, half, 6)
        if pc != b'\xff' * 4:
            last = MIN[(pc[3] >> 3) & 7, pal] + (pc[0] & 0x3F)
        ours.append(last)
        win.append(base + (f[(6 + 3 * 16) * 80 + 4] & 0x3F))
    return ours, win


def compare(path, frames, skip=None):
    """The player on path against Windows on frames (in a type-1 AVI), frame by frame: (format, frames compared,
    samples, frames whose lengths differ, frames that differ). skip(k): sample indices of frame k left out. The
    player's output can start later than Windows' (a QuickTime edit list): the comparer's best match places it."""
    os.makedirs(WORK, exist_ok=True)
    ref = os.path.join(WORK, 'ref.avi')
    type1_avi(ref, frames)
    dump = os.path.join(WORK, 'pcm')
    r = subprocess.run([R.GVG, '--compare', path, '--audio', '--ref-file', ref, '--dump', dump, '--frames', '3600'],
                       capture_output=True, text=True, errors='replace')
    log = r.stdout + r.stderr
    fmt = re.search(r'dv audio: ([^\n]*)', log)
    if not fmt:
        return None
    if not re.search(r'channel \d+: ', log):
        tail = [l for l in log.splitlines() if l.strip()][-2:]
        return ' | '.join(t.split('] ', 1)[-1] for t in tail)
    shift = int(re.search(r'best match at (-?\d+)', log).group(1))  # ours[i] is Windows' [i + shift]
    a = np.fromfile(dump + '.ours.f32', np.float32).reshape(-1, 2)
    b = np.fromfile(dump + '.ref.f32', np.float32).reshape(-1, 2)
    ours, win = lengths(frames)
    po = pw = 0  # where frame k starts: in the player's stream before anything is cut, in Windows'
    bad, longer, done = [], [], 0
    for k, (n, m) in enumerate(zip(ours, win)):
        lo = max(0, shift - po)  # the start of the frame the player's output doesn't have
        c = min(n, m)
        hi = min(c, len(a) - (po - shift), len(b) - pw)
        if hi <= lo:
            if hi <= 0 and k:
                break
        else:
            x, y = a[po - shift + lo:po - shift + hi], b[pw + lo:pw + hi]
            diff = np.abs(x - y).max(axis=1) > 1 / 32768
            if skip:
                for i in skip(k):
                    if lo <= i < hi:
                        diff[i - lo] = False
            if diff.any():
                bad.append(k)
            done += 1
        if n != m:
            longer.append(k)
        po += n
        pw += m
    return fmt.group(1), done, po - max(shift, 0), longer, bad


def invalid(f, n, pal, bits12, c):
    p = where(n, pal, bits12, c)
    if bits12:
        return f[p + c] == 0x80 and (f[p + 2] >> (4 if c == 0 else 0)) & 15 == 0
    return f[p] == 0x80 and f[p + 1] == 0


def start_runs(frames):
    """Frames that start with two or more invalid samples in a channel: {frame: run}."""
    pal = frames[0][3] >> 7
    half = 6 if pal else 5
    bits12 = (first_pack(frames[0], 0x50, 0, half, 6)[3] & 7) == 1
    out = {}
    for k, f in enumerate(frames):
        run = 0
        for c in (0, 1):
            n = 0
            while n < 1000 and invalid(f, n, pal, bits12, c):
                n += 1
            run = max(run, n)
        if run >= 2:
            out[k] = run
    return out


def check(path):
    frames = sound_frames(path)
    name = os.path.basename(path)
    if not frames:
        return name, None, 'no DV sound frames'
    runs = start_runs(frames)
    r = compare(path, frames, lambda k: range(runs.get(k, 0)))
    if r is None:
        return name, None, "the player's sound isn't DV's"
    if isinstance(r, str):
        return name, False, r
    fmt, done, samples, longer, bad = r
    what = '%s; %d frames, %d samples a channel' % (fmt, done, samples)
    if longer:
        what += "; Windows' length differs in frames %s (no source pack at its place)" % longer[:8]
    if runs:
        what += "; runs of invalid samples at frames' starts left out (frames %s)" % sorted(runs)[:8]
    if bad:
        what += '; frames %s differ' % bad[:8]
    return name, not bad, what


def where(n, pal, bits12, c):
    """Where sample n of channel c is in a frame: its first byte."""
    half = 6 if pal else 5
    s = (n // 3 + 2 * (n % 3)) % half + (0 if bits12 else c * half)
    a = 3 * (n % 3) + (n % (9 * half)) // (3 * half)
    return (s * 150 + 6 + a * 16) * 80 + 8 + (3 if bits12 else 2) * (n // (9 * half))


def mark_invalid(f, n, pal, bits12, c):
    p = where(n, pal, bits12, c)
    if bits12:  # 800h: the byte of its top 8 bits 80h, its low nibble in the third byte 0
        f[p + c] = 0x80
        f[p + 2] &= 0x0F if c == 0 else 0xF0
    else:  # 8000h
        f[p], f[p + 1] = 0x80, 0


def concealment():
    """Invalid samples (the error code) in real frames, 16-bit and 12-bit: runs in the middle of frames, one at a
    frame's start, and runs at a frame's start (where Windows' value isn't from the stream: left out). The frames as
    a raw DV file for the player."""
    ok = True
    for name in ('pond.dv', 'small_test2.dv'):
        frames = [bytearray(f) for f in sound_frames(os.path.join(R.FOLDER, name))[10:20]]
        pal = frames[0][3] >> 7
        half = 6 if pal else 5
        bits12 = (first_pack(bytes(frames[0]), 0x50, 0, half, 6)[3] & 7) == 1
        marks = [(1, n, 0) for n in range(100, 104)] + [(1, 101, 1), (2, 0, 0), (3, 0, 0), (3, 0, 1), (4, 500, 1)]
        marks += [(6, n, 0) for n in range(5)] + [(7, 0, 1), (7, 1, 1)]  # runs at the start: left out
        for k, n, c in marks:
            mark_invalid(frames[k], n, pal, bits12, c)
        frames = [bytes(f) for f in frames]
        raw = os.path.join(WORK, 'conceal.dv')
        os.makedirs(WORK, exist_ok=True)
        with open(raw, 'wb') as o:
            o.write(b''.join(frames))
        ours, _ = lengths(frames)
        r = compare(raw, frames, lambda k: range(5) if k in (6, 7) else ())
        good = not isinstance(r, str) and r is not None and not r[4]
        ok &= good
        print('invalid samples, %-16s %s' % (name, 'as Windows has them (runs at frames\' starts aside)' if good
                                               else 'DIFFERENT: %s' % (r,)))
    return ok


def main():
    args = sys.argv[1:]
    only = None
    if args[:1] == ['--only']:
        only, args = args[1], args[2:]
    files = args or sorted(os.path.join(R.FOLDER, f) for f in os.listdir(R.FOLDER)
                           if f.lower().endswith(('.dv', '.dif', '.avi', '.mov')))
    bad = 0 if only or args else int(not concealment())
    for p in files:
        if only and only not in os.path.basename(p):
            continue
        name, ok, what = check(p)
        if ok is None and not args:
            continue
        print('%-50s %s %s' % (name, {True: 'same', False: 'DIFFERENT', None: '-'}[ok], what))
        bad += ok is False
    print('all as Windows has them' if not bad else '%d files differ' % bad)


if __name__ == '__main__':
    main()
