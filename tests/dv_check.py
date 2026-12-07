# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Checks GVG's DV decoder (src/dv.c, src/media_dv.c) through the player's own path, gvg --compare.

    py -3.11 tests/dv_check.py OUTDIR [--only NAME]

Each clip is random DIF frames from tools/dvprobe/dvenc.py (every block random, its bits overflowing through all
three of SMPTE 314M's passes), with VAUX source and source control packs, put in a container: raw .dv, AVI type 2
(a 'vids' stream of dvsd frames), AVI type 1 (an 'iavs' stream, '00__' chunks), QuickTime ('dvc ' and DVCPRO's
'dvpp') and Matroska. Every frame gvg --compare --yuv gives must be the model's exactly (tools/dvprobe/dvac.py's
exact transform; 4:1:1 chroma as media_dv.c turns it into NV12: each sample, then the average of it and the next,
and the two lines of a field averaged), from the start and after a seek, and the log must give the aspect the VAUX
says. Damaged files follow: bytes changed in video blocks, a frame whose header can't be read (decoded as the stream's
kind, as Windows does), a frame of the other system in an AVI (skipped), a file cut off inside a frame, frames that
say they are DVCPRO50 but are one DIF channel (refused).

Windows' decoder isn't compared here: its Media Foundation sources (AVI, Matroska; none reads raw DV or QuickTime's
DV) hand its frames over scaled to square pixels (720x540, 768x576). tools/dvprobe/c_check.py compares the decoder
with Windows' itself, frame for frame.
"""
import os, random, struct, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, 'tools', 'dvprobe'))
import h263_check as H  # noqa: E402  (its MP4 boxes, Matroska writer, YUV reader)
import dvlib as D, dvenc as E, dvac as A, dvmodel as M  # noqa: E402,F401

# name, container, kind (NTSC: 525/60 DV; PAL: 625/50 DV; DVCPRO: 625/50 DVCPRO), frames, DISP, seek to frame
CLIPS = [
    ('ntsc', 'dv', 'NTSC', 7, 0, 4),
    ('pal', 'dv', 'PAL', 6, 2, 3),
    ('ntsc_type2', 'avi2', 'NTSC', 6, 2, 4),
    ('pal_type1', 'avi1', 'PAL', 6, 0, 2),
    ('pal_type2', 'avi2', 'PAL', 5, 0, None),
    ('dvcpro', 'mov', 'DVCPRO', 5, 1, 3),
    ('ntsc_mov', 'mov', 'NTSC', 5, 0, None),
    ('pal_mkv', 'mkv', 'PAL', 6, 2, 4),
]


# --------------------------------------------------------------------------------------------------- frames
def in_range(lv, qno, cls, mode):
    """frame_check.in_range's test, its transform as matrices: the block's exact samples within 0..255 and its
    weighted AC coefficients within 10 bits."""
    F = A.dequant(lv, qno, cls, mode)
    dc = F[0, 0]
    F[0, 0] = 0
    if np.abs(F).max() > 511:
        return False
    F[0, 0] = 2 * dc
    r = A.MAT_V[mode] @ (F @ A.MAT_H.T) + 128
    return r.min() >= -0.5 and r.max() <= 255.4


def model_planes(pal, c411, want):
    """dvenc.planes with dvac.pixels done for all blocks at once: Y, Cr, Cb in the format's own sampling."""
    keys = list(want)
    n = len(keys)
    F = np.zeros((n, 8, 8))
    modes = np.zeros(n, int)
    for i, k in enumerate(keys):
        lv, qno, cls, mode = want[k]
        F[i] = A.wrap10(A.dequant(lv, qno, cls, mode))
        modes[i] = mode
    dc_only = ~F.reshape(n, 64)[:, 1:].any(1)
    Fp = F.copy()
    Fp[:, 0, 0] *= 2
    s = np.stack(A.MAT_V)[modes] @ (Fp @ A.MAT_H.T)
    px = np.clip(np.floor(s + 128.5 + 1e-9), 0, 255).astype(int)
    dcv = np.clip(128 + ((F[:, 0, 0].astype(int) + 1) >> 1), 0, 255)
    px[dc_only] = dcv[dc_only][:, None, None]
    return E.planes(pal, {k: (i, 0, 0, 0) for i, k in enumerate(keys)}, pixels=lambda i, *_: px[i], c411=c411)


def vaux(pal, disp, stype=0):
    """VAUX blocks with a source pack (VS, table 13) and a source control pack (VSC, table 14) where table 12 puts
    them (packs 39, 40 in even DIF sequences, 0, 1 in odd ones), both fields delivered, field 1 first, interlaced."""
    vs = bytes([0x60, 0xFF, 0xFF, 0xC0 | (0x20 if pal else 0) | stype, 0x7F])
    vsc = bytes([0x61, 0x3F, 0xC8 | disp, 0xDC, 0xFF])

    def block(s, n):
        packs = [b'\xff' * 5] * 15
        if s % 2 == 0 and n == 2:
            packs[9], packs[10] = vs, vsc
        elif s % 2 == 1 and n == 0:
            packs[0], packs[1] = vs, vsc
        return b''.join(packs) + b'\xff\xff'
    return block


def make_frame(kind, disp, rng):
    """(frame bytes, (Y, U, V) as gvg --yuv should give them)."""
    pal, c411 = kind != 'NTSC', kind != 'PAL'
    f, want, _ = E.random_frame(pal, rng, ncodes=(0, rng.choice([4, 8, 12])), keep=in_range, c411=c411)
    f = bytearray(f)
    va = vaux(pal, disp)
    for s in range(12 if pal else 10):
        for n in range(3):
            at = (s * 150 + 3 + n) * 80 + 3
            f[at:at + 77] = va(s, n)
        if kind == 'DVCPRO':  # application ID 001 in the header block (APT, AP1-AP3)
            at = s * 150 * 80
            f[at + 4] = 0xF8 | 1
            for b in (5, 6, 7):
                f[at + b] = 0x78 | 1
    y, cr, cb = model_planes(pal, c411, want)
    return bytes(f), (y, to_420(cb, c411), to_420(cr, c411)), want


def to_420(nat, c411):
    """The decoder's chroma plane as media_dv.c puts it in NV12."""
    if not c411:
        return nat
    h = nat.shape[0]
    r = np.arange(h // 2)
    a = (r >> 1) * 4 + (r & 1)
    b = np.where(a + 2 < h, a + 2, a)
    x = np.arange(360)
    i = x >> 1
    j = np.where((x & 1) & (i + 1 < 180), i + 1, i)
    va = (nat[a][:, i] + nat[a][:, j] + 1) >> 1
    vb = (nat[b][:, i] + nat[b][:, j] + 1) >> 1
    return (va + vb + 1) >> 1


# ------------------------------------------------------------------------------------------------ containers
def rate_of(pal):
    return (1, 25) if pal else (1001, 30000)


def avi(path, frames, pal, type1, keys=None):
    """AVI type 2 (a 'vids' stream, BITMAPINFOHEADER dvsd, '00dc' chunks) or type 1 (an 'iavs' stream whose format
    is a DVINFO, '00__' chunks: video and sound together), with an idx1."""
    n, big = len(frames), max(map(len, frames))
    h = 576 if pal else 480
    scale, rate = rate_of(pal)

    def ck(i, d):
        return i + struct.pack('<I', len(d)) + d + (b'\0' if len(d) & 1 else b'')

    def lst(kind, *parts):
        body = kind + b''.join(parts)
        return b'LIST' + struct.pack('<I', len(body)) + body
    avih = struct.pack('<10I4I', 1000000 * scale // rate, big * rate // scale, 0, 0x10, n, 0, 1, big, 720, h, 0, 0, 0,
                       0)
    strh = (b'iavs' if type1 else b'vids') + b'dvsd' + struct.pack('<IHHIIIIIIiI4h', 0, 0, 0, 0, scale, rate, 0, n, big,
                                                                    -1, 0, 0, 0, 720, h)
    if type1:  # DVINFO: the AAUX source and control packs (none here), then VAUX's (the frames' VS and VSC)
        vs, vsc = frames[0][5 * 80 + 3 + 45:5 * 80 + 3 + 50], frames[0][5 * 80 + 3 + 50:5 * 80 + 3 + 55]
        strf = struct.pack('<4I', 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF) + vs[1:] + vsc[1:] + b'\0' * 8
    else:
        strf = struct.pack('<IiiHH4sIiiII', 40, 720, h, 1, 24, b'dvsd', big, 0, 0, 0, 0)
    tag = b'00__' if type1 else b'00dc'
    hdrl = lst(b'hdrl', ck(b'avih', avih), lst(b'strl', ck(b'strh', strh), ck(b'strf', strf)))
    movi, idx = b'', b''
    for data in frames:
        idx += tag + struct.pack('<III', 0x10, 4 + len(movi), len(data))
        movi += ck(tag, data)
    body = b'AVI ' + hdrl + lst(b'movi', movi) + ck(b'idx1', idx)
    open(path, 'wb').write(b'RIFF' + struct.pack('<I', len(body)) + body)


def mov(path, frames, pal, fourcc):
    """QuickTime: one video track of DV sample entries ('dvc ' or 'dvpp'), a frame a sample."""
    box, full = H.box, H.full
    n = len(frames)
    unit, scale = rate_of(pal)
    dur = n * unit
    entry = box(fourcc, b'\0' * 6 + struct.pack('>H', 1) + b'\0' * 16 +
                struct.pack('>HHIIIH', 720, 576 if pal else 480, 0x480000, 0x480000, 0, 1) + b'\0' * 32 +
                struct.pack('>Hh', 24, -1))
    stsd = full(b'stsd', 0, 0, struct.pack('>I', 1), entry)
    stts = full(b'stts', 0, 0, struct.pack('>III', 1, n, unit))
    stsc = full(b'stsc', 0, 0, struct.pack('>IIII', 1, 1, n, 1))
    stsz = full(b'stsz', 0, 0, struct.pack('>II', 0, n), b''.join(struct.pack('>I', len(f)) for f in frames))

    def moov(at):
        stco = full(b'stco', 0, 0, struct.pack('>I', n), b''.join(struct.pack('>I', at + sum(map(len, frames[:i])))
                                                                for i in range(n)))
        stbl = box(b'stbl', stsd, stts, stsc, stsz, stco)
        dinf = box(b'dinf', full(b'dref', 0, 0, struct.pack('>I', 1), full(b'url ', 0, 1)))
        minf = box(b'minf', full(b'vmhd', 0, 1, b'\0' * 8), dinf, stbl)
        mdhd = full(b'mdhd', 0, 0, struct.pack('>IIIIHH', 0, 0, scale, dur, 0, 0))
        hdlr = full(b'hdlr', 0, 0, b'mhlr' + b'vide' + b'\0' * 12 + b'\0')
        matrix = struct.pack('>9I', 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000)
        ms = dur * 1000 // scale
        tkhd = full(b'tkhd', 0, 3, struct.pack('>IIIII', 0, 0, 1, 0, ms) + b'\0' * 8 + struct.pack('>hhhH', 0, 0, 0, 0) +
                    matrix + struct.pack('>II', 720 << 16, (576 if pal else 480) << 16))
        trak = box(b'trak', tkhd, box(b'mdia', mdhd, hdlr, minf))
        mvhd = full(b'mvhd', 0, 0, struct.pack('>IIII', 0, 0, 1000, ms) + struct.pack('>IH', 0x10000, 0x100) +
                    b'\0' * 10 + matrix + b'\0' * 24 + struct.pack('>I', 2))
        return box(b'moov', mvhd, trak)
    ftyp = box(b'ftyp', b'qt  ', struct.pack('>I', 0x200), b'qt  ')
    at = len(ftyp) + len(moov(0)) + 8
    open(path, 'wb').write(ftyp + moov(at) + box(b'mdat', b''.join(frames)))


def frame_ms(pal, k):
    unit, scale = rate_of(pal)
    return int(round(k * unit * 1000 / scale))


def write(name, container, kind, frames, folder):
    pal = kind != 'NTSC'
    ext = {'dv': '.dv', 'avi1': '.avi', 'avi2': '.avi', 'mov': '.mov', 'mkv': '.mkv'}[container]
    path = os.path.join(folder, name + ext)
    if container == 'dv':
        open(path, 'wb').write(b''.join(frames))
    elif container in ('avi1', 'avi2'):
        avi(path, frames, pal, container == 'avi1')
    elif container == 'mov':
        mov(path, frames, pal, b'dvpp' if kind == 'DVCPRO' else b'dvc ')
    else:
        ms = [frame_ms(pal, k) for k in range(len(frames))]
        H.mkv(path, frames, [True] * len(frames), ms, 720, 576 if pal else 480, fourcc='dvsd')
    return path


# ------------------------------------------------------------------------------------------------- the player
def same(a, b):
    return all(np.array_equal(x, y) for x, y in zip(a, b))


def frames_of(kind, disp, n, seed):
    rng = random.Random(seed)
    return [make_frame(kind, disp, rng) for _ in range(n)]


def check_model(clip_frames, kind):
    """model_planes against dvenc.planes (dvac.pixels block by block) on a clip's first frame."""
    f, exp, want = clip_frames[0]
    pal, c411 = kind != 'NTSC', kind != 'PAL'
    slow = E.planes(pal, want, c411=c411)
    fast = model_planes(pal, c411, want)
    return all(np.array_equal(a, b) for a, b in zip(slow, fast))


def check_clip(clip, folder, made):
    name, container, kind, n, disp, seek_at = clip
    pal = kind != 'NTSC'
    fr = frames_of(kind, disp, n, sum(map(ord, name)))
    made[name] = fr
    frames = [f for f, _, _ in fr]
    expected = [e for _, e, _ in fr]
    path = write(name, container, kind, frames, folder)
    ok = True
    got, err = H.ours(path, n + 4)
    if got is None:
        print('%-11s ours: no frames (%s)' % (name, (err.strip().splitlines() or ['?'])[-1]))
        return False
    bad = [i for i in range(min(len(got), n)) if not same(got[i], expected[i])]
    good = len(got) == n and not bad
    ok &= good
    # 16:9: DVCPRO's 001 or 010, consumer DV's type 0 010 (dvenc's packs say BCSYS 0; tests/pixel_aspect.py has type 1)
    wide = disp == 2 or (disp == 1 and kind == 'DVCPRO')
    aspect = '16:9' if wide else '4:3'
    said = [ln for ln in err.splitlines() if 'dv: ' in ln and ' fps' in ln]
    aspect_ok = bool(said) and (' %s,' % aspect) in said[0]
    ok &= aspect_ok
    seek = ''
    if seek_at is not None:
        sg, _ = H.ours(path, n - seek_at + 2, start=frame_ms(pal, seek_at) / 1000 + 0.0005)
        sok = sg is not None and len(sg) == n - seek_at and all(same(sg[i], expected[seek_at + i])
                                                              for i in range(len(sg)))
        seek = ', and after a seek' if sok else ', but NOT after a seek (%s frames)' % (len(sg) if sg else 0)
        ok &= sok
    print('%-11s %-4s %-6s %d frames: %s%s; %s%s' % (
        name, container, kind, n, 'all exact' if good else '%d of %d frames, %d differ (first %s)' % (
            len(got), n, len(bad), bad[:1]), seek, aspect, '' if aspect_ok else ' NOT in the log (%s)' % said[:1]))
    return ok


def damaged(folder, made):
    """Damaged files: every frame that's there comes out, the good ones exact, and the player ends normally."""
    ok = True
    rng = random.Random(7)
    fr = made['pal']
    frames = [bytearray(f) for f, _, _ in fr]
    expected = [e for _, e, _ in fr]
    n = len(frames)

    def run(name, data_frames, want, raw=True, note=''):
        path = os.path.join(folder, name)
        if raw:
            open(path, 'wb').write(b''.join(bytes(f) for f in data_frames))
        else:
            avi(path, [bytes(f) for f in data_frames], len(data_frames[0]) >= 144000, False)
        got, err = H.ours(path, len(data_frames) + 4)
        crashed = got is None
        good = not crashed and len(got) == len(want) and all(w is None or same(g, w) for g, w in zip(got, want))
        print('%-11s %d frames out of %d%s: %s' % (name, 0 if crashed else len(got), len(data_frames), note,
                                                   'as they should be' if good else 'NOT (%s)' % (
                                                       (err.strip().splitlines() or ['?'])[-1])))
        return good

    # bytes changed in the video blocks of frames 1 and 3: those frames come out (whatever is in them), the rest exact
    bent = [bytearray(f) for f in frames]
    for k in (1, 3):
        for _ in range(300):
            s, b = rng.randrange(12), rng.randrange(135)
            at = (s * 150 + 6 + b // 15 * 16 + 1 + b % 15) * 80 + 3 + rng.randrange(77)
            bent[k][at] = rng.randrange(256)
    ok &= run('bent.dv', bent, [None if k in (1, 3) else expected[k] for k in range(n)], note=' (bytes changed in 2)')
    # whole video segments of 0xFF and of zeros
    blank = [bytearray(f) for f in frames]
    for s in range(12):
        for g in range(9):
            at = (s * 150 + 6 + g * 16 + 1) * 80
            for v in range(15):
                blank[2][at + v * 80 + 3:at + v * 80 + 80] = (b'\xff' if (s + g) & 1 else b'\0') * 77
    ok &= run('blank.dv', blank, [None if k == 2 else expected[k] for k in range(n)], note=' (one blanked)')
    # a frame whose header block isn't one: decoded as the stream's kind (as Windows' decoder does)
    broken = [bytearray(f) for f in frames]
    broken[2][:80] = bytes([1, 3, 5, 7] * 20)
    ok &= run('header.dv', broken, [expected[k] for k in range(n)], note=' (one header unreadable)')
    # cut off inside the last frame: the frames before it
    cut = os.path.join(folder, 'cut.dv')
    open(cut, 'wb').write(b''.join(bytes(f) for f in frames)[:-50000])
    got, err = H.ours(cut, n + 4)
    good = got is not None and len(got) == n - 1 and all(same(got[k], expected[k]) for k in range(n - 1))
    print('%-11s %d frames out of %d and a part: %s' % ('cut.dv', len(got) if got else 0, n - 1,
                                                        'as they should be' if good else 'NOT'))
    ok &= good
    # DVCPRO50's 4:2:2 (the VAUX source pack's STYPE 00100b) in frames of one DIF channel, no second channel's
    # header block (FSC 1) after the first: refused, saying so
    va = vaux(True, 0, stype=4)
    fifty = [bytearray(f) for f in frames]
    for f in fifty:
        for s in range(12):
            for b in range(3):
                at = (s * 150 + 3 + b) * 80 + 3
                f[at:at + 77] = va(s, b)
    path = os.path.join(folder, 'dv50.dv')
    open(path, 'wb').write(b''.join(bytes(f) for f in fifty))
    got, err = H.ours(path, n + 4)
    good = not got and "a form we don't decode" in err
    print('%-11s %s' % ('dv50.dv', 'refused, saying why' if good else 'NOT refused (%s frames)' % (len(got) if got else 0)))
    ok &= good
    # an AVI of 525/60 frames with a 625/50 frame and a short chunk among them: skipped
    nt = made['ntsc_type2']
    mixed = [bytearray(f) for f, _, _ in nt]
    mixed.insert(2, bytearray(frames[0]))
    mixed.insert(4, bytearray(nt[3][0][:5000]))
    want = [e for _, e, _ in nt]
    ok &= run('mixed.avi', mixed, want, raw=False, note=' (one of the other system, one short)')
    return ok


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if not args:
        sys.exit(__doc__)
    folder = args[0]
    os.makedirs(folder, exist_ok=True)
    only = sys.argv[sys.argv.index('--only') + 1] if '--only' in sys.argv else None
    fails = 0
    made = {}
    for clip in CLIPS:
        if only and clip[0] != only:
            continue
        fails += not check_clip(clip, folder, made)
        if len(made) == 1:
            good = check_model(made[clip[0]], clip[2])
            print('%-11s its planes all at once %s dvenc.planes\' block by block' % (
                'model', 'equal' if good else 'DIFFER from'))
            fails += not good
    if not only:
        fails += not damaged(folder, made)
    print('all clips pass' if not fails else '%d clips FAIL' % fails)
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
