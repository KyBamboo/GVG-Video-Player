# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Checks GVG's H.263 and Sorenson H.263 decoder (src/h263.c) through the player's own path, gvg --compare.

    py -3.11 tests/h263_check.py OUTDIR [--mf] [--only NAME]

Each clip is made by tests/h263_enc.py (an encoder written from ITU-T Rec. H.263 and the SWF specification that
reconstructs what it encodes), put in a container (3GP, MP4 as MPEG-4 short-header video, AVI, Matroska, FLV), and
every frame gvg --compare --yuv gives must be the encoder's own picture exactly, from the start and after a seek.

With --mf, Windows' decoder (Media Foundation: its MPEG-4 Part 2 decoder takes H.263) decodes the clips it can read,
and a clip from Windows' own H.263 encoder is added: there ours and Windows' must agree to within the rounding of
Windows' fixed-point inverse DCT (the Recommendation leaves the IDCT's arithmetic to the decoder; ours is the exact
one), carried on through the P pictures. Windows' decoder doesn't do Annex F's overlapped prediction (it takes the
four vectors and drops F.3), PB-frames, Annexes I, J, K, S and T, or Annex D's PLUSPTYPE vector code; it has no
decoder for short-header pictures in MP4, and can't read FLV: those clips are checked against the encoder only.
"""
import os, struct, subprocess, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
sys.path.insert(0, HERE)
import h263_enc as E

# name, container, encoder options, picture kinds, Windows can decode it, seek to this packet
CLIPS = [
    ('qcif', '3gp', dict(flavour='h263', w=176, h=144, variety='small', stuffing=0), 'I' + 'P' * 9 + 'I' + 'P' * 5, True, 10),
    ('cif_umv', '3gp', dict(flavour='h263', w=352, h=288, umv=1, stuffing=0), 'I' + 'P' * 7, True, None),
    ('sqcif_gob', 'avi', dict(flavour='h263', w=128, h=96, step=1), 'I' + 'P' * 7 + 'I' + 'P' * 3, True, 8),
    ('custom', '3gp', dict(flavour='h263', w=216, h=136, plus=1, custom_pcf=60, par=2, stuffing=0), 'IPPPPPPP', True, None),
    ('short', 'mp4v', dict(flavour='h263', w=176, h=144, stuffing=0), 'IPPPPPPP', False, None),
    ('ap', 'avi', dict(flavour='h263', w=176, h=144, umv=1, ap=1, step=1, variety=1), 'IPPPPPPP', False, None),
    ('pb', 'mkv', dict(flavour='h263', w=176, h=144, ap=1, umv=1), ['I', 'P', 'PB', 'PB', 'P', 'PB', 'I', 'PB'], False, 6),
    ('annexes', 'mkv', dict(flavour='h263', w=176, h=144, plus=1, umv=1, aic=1, df=1, ss=1, aiv=1, mq=1, variety=1,
                            dense=1), 'IPPPPPIPP', False, 6),
    ('rect', 'avi', dict(flavour='h263', w=240, h=160, plus=1, ap=1, aic=1, ss=1, ss_rect=1, ss_aso=1, step=1),
     'IPPPPP', False, None),
    ('sorenson', 'flv', dict(flavour='sorenson', w=176, h=144), 'IPDPPDPPIPDP', False, 8),
    ('sorenson1', 'flv', dict(flavour='sorenson', w=250, h=170, version=1, variety=1), 'IPDPPDPP', False, None),
]


# ------------------------------------------------------------------------------------------------- pictures
def content(w, h, t):
    yy, xx = np.mgrid[0:h, 0:w]
    y = 110 + 55 * np.sin((xx + 3 * t) / 9.0) + 40 * np.cos((yy - 2 * t) / 7.0) + ((xx * 7 + yy * 3 + t * 5) % 23)
    bx, by = (t * 5) % max(w - 40, 1), (t * 3) % max(h - 30, 1)
    y[by:by + 30, bx:bx + 40] = 230 - (xx[by:by + 30, bx:bx + 40] % 9) * 11
    cy, cx = np.mgrid[0:(h + 1) // 2, 0:(w + 1) // 2]
    u = 128 + 50 * np.sin((cx + t) / 5.0)
    v = 128 + 50 * np.cos((cy - t) / 6.0)
    return [np.clip(a, 0, 255).astype(np.int64) for a in (y, u, v)]


def make(name, o, kinds):
    """(packets, keys, picture kinds, packet times in clock ticks, ticks per second, expected frames)."""
    enc = E.Encoder(o, seed=sum(map(ord, name)))
    w, h = o['w'], o['h']
    packets, keys, ticks, expected = [], [], [], []
    t = 0
    total = 0
    for k in kinds:
        if k == 'PB':
            src = (content(w, h, t), content(w, h, t + 1))
            t += 2
        else:
            src = content(w, h, t)
            t += 1
        before = enc.tr
        packets.append(enc.encode(src, k))
        step = (enc.tr - before) % (1024 if o.get('custom_pcf') else 256)
        if o.get('step') and step != 1:  # a container that only counts frames: one tick a picture
            raise SystemExit('%s: the encoder stepped TR by %d' % (name, step))
        total += step
        ticks.append(total)
        keys.append(k == 'I')
        for pic in enc.out:
            expected.append([np.asarray(p, dtype=np.uint8) for p in pic])
    rate = 1800000 / (o['custom_pcf'] * 1001) if o.get('custom_pcf') else 30000 / 1001
    return packets, keys, list(kinds), ticks, rate, expected


# ------------------------------------------------------------------------------------------------ containers
def box(t, *parts):
    body = b''.join(parts)
    return struct.pack('>I', 8 + len(body)) + t + body


def full(t, ver, flags, *parts):
    return box(t, struct.pack('>I', ver << 24 | flags), *parts)


def mp4(path, packets, keys, ticks, rate, w, h, kind):
    """3GP (s263 and its d263) or MP4 (mp4v, MPEG-4 Part 2 with no decoder specific info: short-header pictures)."""
    scale = 30000 if abs(rate - 30000 / 1001) < 1e-6 else int(round(rate * 1001))
    unit = 1001
    n = len(packets)
    times = [0] + [ticks[i] - ticks[0] for i in range(1, n)]
    deltas = [(times[i + 1] - times[i]) * unit for i in range(n - 1)] + [unit]
    dur = sum(deltas)
    if kind == '3gp':
        entry = box(b's263', b'\0' * 6 + struct.pack('>H', 1) + b'\0' * 16 + struct.pack('>HHIIIH', w, h, 0x480000, 0x480000, 0, 1) +
                    b'\0' * 32 + struct.pack('>Hh', 24, -1), box(b'd263', b'GVG ' + bytes([0, 10, 0])))
    else:
        def desc(tag, body):
            k = len(body)
            return bytes([tag, 0x80 | (k >> 21) & 0x7f, 0x80 | (k >> 14) & 0x7f, 0x80 | (k >> 7) & 0x7f, k & 0x7f]) + body
        esds = full(b'esds', 0, 0, desc(3, struct.pack('>HB', 1, 0) + desc(4, struct.pack('>BB3sII', 0x20, 0x11, b'\0\x10\0', 0, 0)) +
                                    desc(6, b'\x02')))
        entry = box(b'mp4v', b'\0' * 6 + struct.pack('>H', 1) + b'\0' * 16 + struct.pack('>HHIIIH', w, h, 0x480000, 0x480000, 0, 1) +
                    b'\0' * 32 + struct.pack('>Hh', 24, -1), esds)
    stsd = full(b'stsd', 0, 0, struct.pack('>I', 1), entry)
    stts = full(b'stts', 0, 0, struct.pack('>I', n), b''.join(struct.pack('>II', 1, d) for d in deltas))
    kk = [i + 1 for i in range(n) if keys[i]]
    stss = full(b'stss', 0, 0, struct.pack('>I', len(kk)), b''.join(struct.pack('>I', k) for k in kk))
    stsc = full(b'stsc', 0, 0, struct.pack('>IIII', 1, 1, n, 1))
    stsz = full(b'stsz', 0, 0, struct.pack('>II', 0, n), b''.join(struct.pack('>I', len(x)) for x in packets))

    def moov(at):
        stco = full(b'stco', 0, 0, struct.pack('>I', n), b''.join(struct.pack('>I', at + sum(map(len, packets[:i])))
                                                                for i in range(n)))
        stbl = box(b'stbl', stsd, stts, stss, stsc, stsz, stco)
        dinf = box(b'dinf', full(b'dref', 0, 0, struct.pack('>I', 1), full(b'url ', 0, 1)))
        minf = box(b'minf', full(b'vmhd', 0, 1, b'\0' * 8), dinf, stbl)
        mdhd = full(b'mdhd', 0, 0, struct.pack('>IIIIHH', 0, 0, scale, dur, 0x55c4, 0))
        hdlr = full(b'hdlr', 0, 0, b'\0' * 4 + b'vide' + b'\0' * 12 + b'VideoHandler\0')
        matrix = struct.pack('>9I', 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000)
        ms = dur * 1000 // scale
        tkhd = full(b'tkhd', 0, 3, struct.pack('>IIIII', 0, 0, 1, 0, ms) + b'\0' * 8 + struct.pack('>hhhH', 0, 0, 0, 0) +
                    matrix + struct.pack('>II', w << 16, h << 16))
        trak = box(b'trak', tkhd, box(b'mdia', mdhd, hdlr, minf))
        mvhd = full(b'mvhd', 0, 0, struct.pack('>IIII', 0, 0, 1000, ms) + struct.pack('>IH', 0x10000, 0x100) + b'\0' * 10 +
                    matrix + b'\0' * 24 + struct.pack('>I', 2))
        return box(b'moov', mvhd, trak)
    ftyp = box(b'ftyp', b'3gp6' if kind == '3gp' else b'isom', struct.pack('>I', 0), b'3gp6isom' if kind == '3gp' else b'isommp41')
    at = len(ftyp) + len(moov(0)) + 8
    open(path, 'wb').write(ftyp + moov(at) + box(b'mdat', b''.join(packets)))


def avi(path, packets, keys, w, h, fourcc='H263'):
    cc = fourcc.encode()
    n, big = len(packets), max(map(len, packets))

    def ck(i, d):
        return i + struct.pack('<I', len(d)) + d + (b'\0' if len(d) & 1 else b'')

    def lst(kind, *parts):
        body = kind + b''.join(parts)
        return b'LIST' + struct.pack('<I', len(body)) + body
    avih = struct.pack('<10I4I', 33367, 0, 0, 0x10, n, 0, 1, big, w, h, 0, 0, 0, 0)
    strh = b'vids' + cc + struct.pack('<IHHIIIIIIiI4h', 0, 0, 0, 0, 1001, 30000, 0, n, big, -1, 0, 0, 0, w, h)
    strf = struct.pack('<IiiHH4sIiiII', 40, w, h, 1, 24, cc, w * h * 3, 0, 0, 0, 0)
    hdrl = lst(b'hdrl', ck(b'avih', avih), lst(b'strl', ck(b'strh', strh), ck(b'strf', strf)))
    movi, idx = b'', b''
    for data, key in zip(packets, keys):
        idx += b'00dc' + struct.pack('<III', 0x10 if key else 0, 4 + len(movi), len(data))
        movi += ck(b'00dc', data)
    body = b'AVI ' + hdrl + lst(b'movi', movi) + ck(b'idx1', idx)
    open(path, 'wb').write(b'RIFF' + struct.pack('<I', len(body)) + body)


def ebml_id(i):
    return i.to_bytes((i.bit_length() + 7) // 8, 'big')


def el(i, body):
    return ebml_id(i) + bytes([0x01]) + len(body).to_bytes(7, 'big') + body


def uint(i, v):
    return el(i, v.to_bytes(max(1, (v.bit_length() + 7) // 8), 'big'))


def mkv(path, packets, keys, ms, w, h, fourcc='H263'):
    """Matroska as AVI's video goes into it (V_MS/VFW/FOURCC), a cluster from each key frame, cues for them."""
    info = el(0x1549A966, uint(0x2AD7B1, 1000000) + el(0x4489, struct.pack('>d', float(ms[-1] + 33))) +
              el(0x4D80, b'GVG h263_check.py') + el(0x5741, b'GVG h263_check.py'))
    bih = struct.pack('<IiiHH4sIiiII', 40, w, h, 1, 24, fourcc.encode(), w * h * 3, 0, 0, 0, 0)
    entry = el(0xAE, uint(0xD7, 1) + uint(0x73C5, 1) + uint(0x83, 1) + el(0x86, b'V_MS/VFW/FOURCC') + el(0x63A2, bih) +
               el(0xE0, uint(0xB0, w) + uint(0xBA, h)))
    tracks = el(0x1654AE6B, entry)
    clusters, cues, at, group = [], [], len(info) + len(tracks), []

    def flush():
        nonlocal at
        if not group:
            return
        tc = group[0][0]
        body = uint(0xE7, tc) + b''.join(el(0xA3, b'\x81' + struct.pack('>hB', t - tc, 0x80 if key else 0) + data)
                                         for t, data, key in group)
        c = el(0x1F43B675, body)
        cues.append(el(0xBB, uint(0xB3, tc) + el(0xB7, uint(0xF7, 1) + uint(0xF1, at))))
        clusters.append(c)
        at += len(c)
        group.clear()
    for t, data, key in zip(ms, packets, keys):
        if key:
            flush()
        group.append((t, data, key))
    flush()
    seg = info + tracks + b''.join(clusters) + el(0x1C53BB6B, b''.join(cues))
    head = el(0x1A45DFA3, uint(0x4286, 1) + uint(0x42F7, 1) + uint(0x42F2, 4) + uint(0x42F3, 8) + el(0x4282, b'matroska') +
              uint(0x4287, 4) + uint(0x4285, 2))
    open(path, 'wb').write(head + el(0x18538067, seg))


def flv(path, packets, kinds, ms):
    """FLV, video only: codec 2 (Sorenson H.263), frame types 1 key, 2 inter, 3 disposable inter."""
    out = b'FLV\x01\x01' + struct.pack('>I', 9) + struct.pack('>I', 0)
    for data, k, t in zip(packets, kinds, ms):
        body = bytes([({'I': 1, 'P': 2, 'D': 3}[k]) << 4 | 2]) + data
        tag = bytes([9]) + len(body).to_bytes(3, 'big') + (t & 0xffffff).to_bytes(3, 'big') + bytes([t >> 24 & 255]) + b'\0\0\0' + body
        out += tag + struct.pack('>I', len(tag))
    open(path, 'wb').write(out)


def write(name, container, o, packets, keys, kinds, ticks, rate, folder):
    w, h = o['w'], o['h']
    ms = [int(round((t - ticks[0]) * 1000 / rate)) for t in ticks]
    ext = {'3gp': '.3gp', 'mp4v': '.mp4', 'avi': '.avi', 'mkv': '.mkv', 'flv': '.flv'}[container]
    path = os.path.join(folder, name + ext)
    if container in ('3gp', 'mp4v'):
        mp4(path, packets, keys, ticks, rate, w, h, container)
    elif container == 'avi':
        avi(path, packets, keys, w, h, 'FLV1' if o['flavour'] == 'sorenson' else 'H263')
    elif container == 'mkv':
        mkv(path, packets, keys, ms, w, h)
    else:
        flv(path, packets, kinds, ms)
    return path, ms


# ------------------------------------------------------------------------------------------------- the player
def run(args, timeout=600):
    return subprocess.run([GVG] + args, capture_output=True, text=True, errors='replace', timeout=timeout)


def read_yuv(path):
    d = open(path, 'rb').read()
    out, at = [], 0
    while at + 12 <= len(d):
        w, h, f = struct.unpack('<3I', d[at:at + 12])
        cw, ch = (w + 1) // 2, (h + 1) // 2
        at += 12
        y = np.frombuffer(d, np.uint8, w * h, at).reshape(h, w)
        u = np.frombuffer(d, np.uint8, cw * ch, at + w * h).reshape(ch, cw)
        v = np.frombuffer(d, np.uint8, cw * ch, at + w * h + cw * ch).reshape(ch, cw)
        out.append((y, u, v))
        at += w * h + 2 * cw * ch
    return out


def ours(path, n, start=None):
    out = path + '.yuv'
    if os.path.exists(out):
        os.remove(out)
    args = ['--compare', path, '--software', '--yuv', out, '--frames', str(n)]
    if start is not None:
        args += ['--start', '%.4f' % start]
    r = run(args)
    if not os.path.exists(out):
        return None, r.stderr
    frames = read_yuv(out)
    os.remove(out)
    return frames, r.stderr


def same(a, b):
    return all(np.array_equal(x, y) for x, y in zip(a, b))


def windows(path, n):
    """Windows' frames (Media Foundation's software decoder), or None."""
    mf = path + '.mf.yuv'
    if os.path.exists(mf):
        os.remove(mf)
    run(['--compare', path, '--ref', 'mf-sw', '--ref-yuv', mf, '--frames', str(n), '--keep-going'])
    if not os.path.exists(mf):
        return None
    f = read_yuv(mf)
    os.remove(mf)
    return f


def within(a, b):
    """(largest difference, samples off by more than 1) between two lists of frames."""
    worst, off = 0, 0
    for x, y in zip(a, b):
        for p, q in zip(x, y):
            d = np.abs(p.astype(int) - q.astype(int))
            worst = max(worst, int(d.max()))
            off += int((d > 1).sum())
    return worst, off


def check_clip(clip, folder, mf):
    name, container, o, kinds, win_ok, seek_at = clip
    packets, keys, kinds, ticks, rate, expected = make(name, o, kinds)
    path, ms = write(name, container, o, packets, keys, kinds, ticks, rate, folder)
    n = len(expected)
    ok = True
    got, err = ours(path, n + 4)
    if got is None:
        print('%-10s ours: no frames (%s)' % (name, (err.strip().splitlines() or ['?'])[-1]))
        return False
    bad = [i for i in range(min(len(got), n)) if not same(got[i], expected[i])]
    good = len(got) == n and not bad
    ok &= good
    seek = ''
    if seek_at is not None:
        # from the I picture at packet seek_at: the pictures from it on
        first = sum(2 if k == 'PB' else 1 for k in kinds[:seek_at])
        sg, _ = ours(path, n - first, start=ms[seek_at] / 1000 + 0.0005)
        sok = sg is not None and len(sg) == n - first and all(same(sg[i], expected[first + i]) for i in range(len(sg)))
        seek = ', and after a seek' if sok else ', but NOT after a seek (%s frames)' % (len(sg) if sg else 0)
        ok &= sok
    print('%-10s %-4s %2d pictures: %s%s' % (name, container, n, 'all exact' if good else
                                              '%d of %d frames, %d differ (first %s)' % (len(got), n, len(bad), bad[:1]), seek))
    if mf and win_ok:
        theirs = windows(path, n)
        if theirs is None or len(theirs) != n:
            print('%-10s Windows: %s frames of %d' % (name, len(theirs) if theirs else 'no', n))
            ok = False
        else:
            worst, off = within(theirs, expected)
            agree = worst <= 4
            print('%-10s Windows: within %d of ours (%d samples off by more than 1)%s' % (name, worst, off, '' if agree else ' TOO FAR'))
            ok &= agree
    return ok


def real_files():
    """Real Sorenson H.263 files, where there are some (build/samples/flv, downloaded by hand from FFmpeg's public test
    media): every picture decodes whole. True if all do (or there are none)."""
    folder = os.path.join(ROOT, 'build', 'samples', 'flv')
    ok = True
    for name in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
        path = os.path.join(folder, name)
        d = open(path, 'rb').read()
        if d[:3] != b'FLV':
            continue
        at, tags = struct.unpack('>I', d[5:9])[0] + 4, 0
        while at + 11 < len(d):
            n = int.from_bytes(d[at + 1:at + 4], 'big')
            if d[at] == 9 and n > 1 and d[at + 11] & 15 == 2:
                tags += 1
            at += 15 + n
        if not tags:
            continue  # (VP6 or another codec)
        got, err = ours(path, tags + 10)
        damaged = err.count('damaged picture')
        good = got is not None and len(got) == tags and not damaged
        print('%-10s flv  %3d pictures of a real file, %s: %s' % ('real', tags, name, 'all whole' if good else
              '%s frames, %d damaged' % (len(got) if got else 0, damaged)))
        ok &= good
    return ok


def windows_encoded(folder):
    """A clip from Windows' H.263 encoder (QCIF, 30 frames): ours against Windows' decoder."""
    sys.path.insert(0, os.path.join(ROOT, 'tools', 'wmvprobe'))
    import wmvlib
    w, h, n = 176, 144, 30
    frames = b''.join(b''.join(np.asarray(p, dtype=np.uint8).tobytes() for p in content(w, h, t)) for t in range(n))
    units, keys, times, priv = wmvlib.encode('H263', frames, w, h, kbps=200)
    path = os.path.join(folder, 'windows_encoded.3gp')
    mp4(path, units, [bool(k) for k in keys], list(range(len(units))), 30000 / 1001, w, h, '3gp')
    got, err = ours(path, len(units))
    theirs = windows(path, len(units))
    if got is None or theirs is None:
        print('windows    3gp  ours %s, Windows %s' % ('none' if got is None else len(got), 'none' if theirs is None else len(theirs)))
        return False
    worst, off = within(got, theirs)
    ok = len(got) == len(theirs) == len(units) and worst <= 4
    print('windows    3gp  %2d pictures from Windows\' encoder: ours within %d of Windows\' decoder (%d samples off by '
          'more than 1)%s' % (len(units), worst, off, '' if ok else ' TOO FAR'))
    return ok


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if not args:
        sys.exit(__doc__)
    folder = args[0]
    os.makedirs(folder, exist_ok=True)
    mf = '--mf' in sys.argv
    only = sys.argv[sys.argv.index('--only') + 1] if '--only' in sys.argv else None
    fails = 0
    for clip in CLIPS:
        if only and clip[0] != only:
            continue
        fails += not check_clip(clip, folder, mf)
    if not only:
        fails += not real_files()
    if mf and not only:
        fails += not windows_encoded(folder)
    print('all clips pass' if not fails else '%d clips FAIL' % fails)
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
