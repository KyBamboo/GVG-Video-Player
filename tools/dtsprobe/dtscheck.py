# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our DTS decoder against real streams with reference output (FFmpeg's FATE test data, not kept here).

Usage: check.py SUITE_DIR WORK_DIR [name-part ...]
SUITE_DIR holds dcadec-suite's NAME.dtshd and NAME.f32. Each stream's frames go in a Matroska file
and, with --all-containers, DVD and Blu-ray MPEG streams too; `gvg --compare --audio` decodes them
and every channel is compared with the reference. Only numbers and stream names are printed.
"""
import glob, os, re, struct, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'pcmprobe'))
import numpy as np
import pcmlib as P

GVG = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'build', 'gvg.exe')


def strmdata(path):
    d = open(path, 'rb').read()
    p = 0
    while p + 16 <= len(d):
        n = struct.unpack('>Q', d[p + 8:p + 16])[0]
        if d[p:p + 8] == b'STRMDATA':
            return d[p + 16:p + 16 + n]
        p += 16 + n + (-n & 3)
    raise SystemExit('no stream data in ' + path)


def core_frames(data):
    """Each core frame, with whatever follows it up to the next, by its sizes."""
    frames, p = [], 0
    while p + 12 <= len(data):
        if data[p:p + 4] == b'\x7f\xfe\x80\x01':
            size = (int.from_bytes(data[p + 5:p + 8], 'big') >> 4 & 0x3fff) + 1
            q = p + size
            while q + 12 <= len(data) and data[q:q + 4] == b'\x64\x58\x20\x25':
                wide = data[q + 5] >> 5 & 1
                bits = int.from_bytes(data[q + 4:q + 12], 'big')
                ext = (bits >> (64 - (8 + 2 + 1) - (12 if wide else 8) - (20 if wide else 16))) & ((1 << (20 if wide else 16)) - 1)
                q += ext + 1
            frames.append(data[p:q])
            p = q
        elif data[p:p + 4] == b'\x64\x58\x20\x25':
            raise ValueError('no core')
        else:
            p += 1
    return frames


def info(frame):
    v = int.from_bytes(frame[4:15], 'big')
    bits = 88
    def take(n):
        nonlocal bits
        bits -= n
        return v >> bits & ((1 << n) - 1)
    take(1 + 5 + 1)
    nblks = take(7)
    take(14)
    amode = take(6)
    sfreq = take(4)
    rates = [0, 8000, 16000, 32000, 0, 0, 11025, 22050, 44100, 0, 0, 12000, 24000, 48000, 0, 0]
    return (nblks + 1) * 32, rates[sfreq], amode


def write_mka(path, frames):
    samples, rate, amode = info(frames[0])
    ebml = P.el(b'\x1a\x45\xdf\xa3', P.el(b'\x42\x82', b'matroska') + P.euint(b'\x42\x87', 4) + P.euint(b'\x42\x85', 2))
    audio = P.el(b'\xb5', struct.pack('>d', rate)) + P.euint(b'\x9f', 2)
    track = P.euint(b'\xd7', 1) + P.euint(b'\x73\xc5', 1) + P.euint(b'\x83', 2) + P.el(b'\x86', b'A_DTS') + P.el(b'\xe1', audio)
    tracks = P.el(b'\x16\x54\xae\x6b', P.el(b'\xae', track))
    dur = len(frames) * samples * 1000 / rate
    info_el = P.el(b'\x15\x49\xa9\x66', P.euint(b'\x2a\xd7\xb1', 1000000) + P.el(b'\x44\x89', struct.pack('>d', dur)))
    clusters = b''
    c = P.euint(b'\xe7', 0)
    for i, f in enumerate(frames):
        c += P.el(b'\xa3', b'\x81' + struct.pack('>h', i * samples * 1000 // rate) + b'\x80' + f)
    clusters = P.el(b'\x1f\x43\xb6\x75', c)
    open(path, 'wb').write(ebml + P.el(b'\x18\x53\x80\x67', info_el + tracks + clusters))


def write_vob(path, frames, sub=0x88):
    """DVD: packets of 2 KB or so, a frame's start anywhere in them, as a muxer leaves it."""
    samples, rate, _ = info(frames[0])
    out = bytearray()
    pts0, at, t = 90000, 0, 0
    data = b''.join(frames)
    starts = {}
    pos = 0
    for i, f in enumerate(frames):
        starts[pos] = pts0 + i * samples * 90000 // rate
        pos += len(f)
    keys = sorted(starts)
    k = 0
    while at < len(data):
        piece = data[at:at + 2000]
        while k + 1 < len(keys) and keys[k + 1] <= at:
            k += 1
        # the first frame that starts in the packet gives its time
        ts = next((starts[s] for s in keys[k:] if at <= s < at + len(piece)), None)
        hdr = bytes([sub, 1, 0, 1])
        out += P.pack_header(max(0, (ts if ts is not None else pts0) - 9000)) + P.pes(0xbd, hdr + piece, ts)
        at += len(piece)
    open(path, 'wb').write(out + b'\0\0\1\xb9')


def write_m2ts(path, frames, stream_type=0x82):
    samples, rate, _ = info(frames[0])
    mux = P.TsMux()
    pts0 = 90000
    for i, f in enumerate(frames):
        pts = pts0 + i * samples * 90000 // rate
        mux.clock = pts * 300
        if i % 16 == 0:
            P.pat_pmt(mux, stream_type)
        mux.pes(0x1100, f, pts, pcr=pts - 9000)
    open(path, 'wb').write(mux.out)


def decode(path, prefix, start=None):
    if os.path.exists(prefix + '.ours.f32'):
        os.remove(prefix + '.ours.f32')
    args = [GVG, '--compare', '--audio', path, '--dump', prefix, '--frames', '120']
    if start:
        args += ['--start', str(start)]
    log = subprocess.run(args, capture_output=True, text=True, errors='replace', timeout=120).stderr
    return log


def compare(name, kind, got, ref):
    n = min(len(got), len(ref))
    d = got[:n] - ref[:n]
    snr = []
    for c in range(ref.shape[1]):
        e, s = float((d[:, c] ** 2).sum()), float((ref[:n, c] ** 2).sum())
        snr.append(999.0 if e == 0 else 10 * np.log10(s / e) if s else -999.0)
    print('%-34s %-5s %5d of %5d frames; SNR per channel %s; largest difference %.2e' % (
        name, kind, n, len(ref), ' '.join('%.0f' % x for x in snr), float(np.abs(d).max()) if n else 0), flush=True)
    return min(snr)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    everywhere = '--all-containers' in sys.argv
    suite, work = args[0], args[1]
    only = args[2:]
    os.makedirs(work, exist_ok=True)
    worst = 999.0
    for path in sorted(glob.glob(os.path.join(suite, '*.dtshd'))):
        name = os.path.basename(path)[:-6]
        ref_path = os.path.join(suite, name + '.f32')
        if only and not any(o in name for o in only):
            continue
        data = strmdata(path)
        try:
            frames = core_frames(data)
        except ValueError:
            print('%-34s no core' % name)
            continue
        kinds = [('mka', write_mka)]
        if everywhere:
            kinds += [('vob', write_vob), ('m2ts', write_m2ts)]
        for kind, write in kinds:
            f = os.path.join(work, name + '.' + kind)
            write(f, frames)
            prefix = f + '.x'
            log = decode(f, prefix)
            m = re.search(r'track: DTS in \S+, (\d+) Hz, (\d+) channels', log)
            if not m or not os.path.exists(prefix + '.ours.f32'):
                print('%-34s %-5s NOT DECODED: %s' % (name, kind, log[-160:].replace('\n', ' | ')))
                worst = -999
                continue
            ch = int(m.group(2))
            got = np.fromfile(prefix + '.ours.f32', dtype=np.float32).reshape(-1, ch)
            if kind != 'mka':  # MPEG files count from the first clock reference, 0.1 s before the audio here
                got = got[int(m.group(1)) // 10:]
            if os.path.exists(ref_path):
                ref = np.fromfile(ref_path, dtype=np.float32)
                if len(ref) % ch:
                    print('%-34s %-5s %d channels here, the reference has others (%d samples)' % (name, kind, ch, len(ref)))
                    continue
                ref = ref.reshape(-1, ch)
                if ref.shape[0] != got.shape[0]:
                    pass
                worst = min(worst, compare(name, kind, got, ref))
            else:
                print('%-34s %-5s %d frames, %d channels, peak %.3f (no reference to compare)' % (name, kind, len(got), ch, float(np.abs(got).max())))
    print('worst SNR %.1f dB' % worst)


if __name__ == '__main__':
    main()
