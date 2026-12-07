# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Real DV files (build/samples/dv, downloaded from FFmpeg's public sample site): raw .dv, AVI types 1 and 2,
QuickTime, Matroska, Canopus' CDVC; those at 25 Mb/s (their first frame's VS pack's signal type 0: real_hd.py has
DVCPRO50's and DVCPRO HD's, which Windows has no decoder for).

    py -3.11 real_files.py [frames per file] [--only NAME]

Each file's video frames: a raw file's cut every frame's length, as the player reads them (frames whose header block
is damaged are decoded as the first frame's kind); QuickTime's from its video track's sample table (its DV sound
track holds DIF frames of its own); other containers' found in their bytes (a header block followed by two subcode
and three VAUX blocks, numbered). Each frame is decoded by GVG's decoder (build/dvtest.dll) and by Windows'
(wmvoracle.dll), luma and chroma compared (Windows' 4:2:2 turned back as frame_check.py found it makes it): within 3
(Windows' fixed-point transform on busy blocks, dense_check.py), but for luma blocks with a weighted coefficient in
column 2 past 256, which Windows' transform overflows on (overflow_probe.py): those must be what the overflow makes
(dvdec.py reads the block). Then the player (gvg --compare --software --yuv) plays the file: its frames must be ours
(dv_check.py's NV12 conversion) in order, as many as the file has."""
import ctypes, os, struct, subprocess, sys
import numpy as np
import dvlib as D, dvac as A, dvdec as V, frame_check as FC
from overflow_probe import pixels, with_rule
from c_check import DLL, ours

DLL.dt_decode_as.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_void_p,
                             ctypes.c_void_p, ctypes.c_void_p]

ROOT = D.ROOT
TOL = 3  # Windows' fixed-point transform on blocks as busy as real ones (dense_check.py)
FOLDER = os.path.join(ROOT, 'build', 'samples', 'dv')
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
sys.path.insert(0, os.path.join(ROOT, 'tests'))
from dv_check import to_420  # noqa: E402


def dif_frames(d):
    """The DIF frames in a file's bytes, in order (a frame's start: the header block of DIF sequence 0, then
    subcode blocks 0 and 1, VAUX blocks 0, 1 and 2)."""
    a = np.frombuffer(d, np.uint8)
    n = len(a) - 480
    if n <= 0:
        return []
    ok = (a[:n] >> 5 == 0) & (a[1:n + 1] >> 4 == 0) & (a[2:n + 2] == 0)
    for b, (sec, dbn) in enumerate([(1, 0), (1, 1), (2, 0), (2, 1), (2, 2)], 1):
        at = 80 * b
        ok &= (a[at:at + n] >> 5 == sec) & (a[at + 1:at + n + 1] >> 4 == 0) & (a[at + 2:at + n + 2] == dbn)
    out, last = [], -1
    for p in np.nonzero(ok)[0]:
        p = int(p)
        if p < last:
            continue
        size = 144000 if a[p + 3] >> 7 else 120000
        if p + size <= len(a):
            out.append(d[p:p + size])
            last = p + size
    return out


def mov_video(d):
    """The samples of a QuickTime file's video track (stsz, stsc, stco/co64), or None."""
    def boxes(at, end):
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

    def find(at, end, path):
        for typ, b, e in boxes(at, end):
            if typ == path[0]:
                yield from ([(b, e)] if len(path) == 1 else find(b, e, path[1:]))
    for b, e in find(0, len(d), [b'moov', b'trak']):
        hd = list(find(b, e, [b'mdia', b'hdlr']))
        if not hd or d[hd[0][0] + 8:hd[0][0] + 12] != b'vide':
            continue
        st = dict((typ, (bb, ee)) for typ, bb, ee in boxes(*next(find(b, e, [b'mdia', b'minf', b'stbl']))))
        b0 = st[b'stsz'][0]
        size1, n = struct.unpack('>II', d[b0 + 4:b0 + 12])
        sizes = [size1] * n if size1 else list(struct.unpack('>%dI' % n, d[b0 + 12:b0 + 12 + 4 * n]))
        b0 = st[b'stsc'][0]
        runs = [struct.unpack('>III', d[b0 + 8 + 12 * i:b0 + 20 + 12 * i]) for i in
                range(struct.unpack('>I', d[b0 + 4:b0 + 8])[0])]
        if b'stco' in st:
            b0 = st[b'stco'][0]
            nc = struct.unpack('>I', d[b0 + 4:b0 + 8])[0]
            chunks = list(struct.unpack('>%dI' % nc, d[b0 + 8:b0 + 8 + 4 * nc]))
        else:
            b0 = st[b'co64'][0]
            nc = struct.unpack('>I', d[b0 + 4:b0 + 8])[0]
            chunks = list(struct.unpack('>%dQ' % nc, d[b0 + 8:b0 + 8 + 8 * nc]))
        out, i = [], 0
        for c, at in enumerate(chunks):
            per = [r[1] for r in runs if r[0] <= c + 1][-1]
            for _ in range(per):
                if i < len(sizes):
                    out.append(d[at:at + sizes[i]])
                    at += sizes[i]
                    i += 1
        return out
    return None


def file_frames(path, d):
    """A raw file's frames every frame's length (the first's); QuickTime's video samples; other containers' found
    by dif_frames."""
    ext = os.path.splitext(path)[1].lower()
    if ext in ('.dv', '.dif') and len(d) > 3:
        fs = 144000 if d[3] >> 7 else 120000
        return [d[i:i + fs] for i in range(0, len(d) - fs + 1, fs)]
    if ext in ('.mov', '.mp4'):
        v = mov_video(d)
        if v is not None:
            return v
    return dif_frames(d)


def overflowed(frame, kind, places, x, y, win):
    """Whether the luma block at (x, y) is one with a column-2 coefficient past 256 that Windows' transform gives as
    the overflow rule makes it."""
    s, k, q, l = places[(0, x, y)]
    qno, blocks = V.segment(frame, s, k)[q]
    b = blocks[l]
    F = A.wrap10(A.dequant(b.levels, qno, b.cls, b.mode))
    return np.abs(F[:, 2]).max() > 256 and np.abs(pixels(with_rule(F), b.mode) - win).max() <= TOL


def ours_as(frame, kind):
    """c_check.ours, or for a frame whose header can't be read, decoded as kind (pal, c411)."""
    got = ours(frame)
    if got[1] >= 0:
        return got
    pal, c411 = kind
    h = 576 if pal else 480
    y = np.zeros((h, 720), np.uint8)
    cb = np.zeros(h * 360, np.uint8)
    cr = np.zeros(h * 360, np.uint8)
    r = DLL.dt_decode_as(frame, len(frame), pal, c411, y.ctypes.data_as(ctypes.c_void_p),
                         cb.ctypes.data_as(ctypes.c_void_p), cr.ctypes.data_as(ctypes.c_void_p))
    cw, ch = (180, h) if c411 else (360, h // 2)
    return (y, cr[:cw * ch].reshape(ch, cw), cb[:cw * ch].reshape(ch, cw)), r, [pal, c411, 0, 0, 1]


def describe(f):
    in_ = (f[3] >> 7, f[4] & 7)
    return ('625/50' if in_[0] else '525/60') + (' APT %d' % in_[1] if in_[1] else '')


def read_yuv(path):
    d = open(path, 'rb').read()
    out, at = [], 0
    while at + 12 <= len(d):
        w, h, _ = struct.unpack('<3I', d[at:at + 12])
        cw, ch = (w + 1) // 2, (h + 1) // 2
        at += 12
        y = np.frombuffer(d, np.uint8, w * h, at).reshape(h, w)
        u = np.frombuffer(d, np.uint8, cw * ch, at + w * h).reshape(ch, cw)
        v = np.frombuffer(d, np.uint8, cw * ch, at + w * h + cw * ch).reshape(ch, cw)
        out.append((y, u, v))
        at += w * h + 2 * cw * ch
    return out


def player(path, n):
    out = path + '.yuv'
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([GVG, '--compare', path, '--software', '--yuv', out, '--frames', str(n)], capture_output=True,
                       text=True, errors='replace', timeout=900)
    frames = read_yuv(out) if os.path.exists(out) else None
    if frames is not None:
        os.remove(out)
    return frames, r.stderr


def stype(frame):
    """The signal type a frame's VS pack (60h) gives (0 if it has none)."""
    for s in range(2):
        for b in range(3):
            at = (s * 150 + 3 + b) * 80
            for p in range(15):
                pk = frame[at + 3 + 5 * p:at + 8 + 5 * p]
                if len(pk) == 5 and pk[0] == 0x60:
                    return pk[3] & 0x1F
    return 0


def check(path, limit):
    name = os.path.basename(path)
    frames = file_frames(path, open(path, 'rb').read())
    if not frames:
        print('%-28s no DIF frames found' % name)
        return False
    if stype(frames[0]):
        return None
    kinds = sorted(set(describe(f) for f in frames))
    use = frames[:limit]
    first = ours(use[0])[2]
    mine = [ours_as(f, (first[0], first[1])) for f in use]
    bad = sum(1 for _, r, _ in mine if r)
    unread = sum(1 for f in use if ours(f)[1] < 0)
    # Windows, a few frames at a time, each kind of frame on its own
    worst, worst_c, over, compared, explained = 0, 0, 0, 0, 0
    places = V.where(bool(first[0]), bool(first[1]))
    pal = first[0]
    same_kind = [i for i, f in enumerate(use) if len(f) == len(use[0]) and (mine[i][2][0] == pal)]
    for at in range(0, len(same_kind), 25):
        idx = same_kind[at:at + 25]
        try:
            got = D.decode([use[i] for i in idx], bool(pal))
        except RuntimeError as e:
            print('%-28s Windows: %s' % (name, e))
            return False
        for i, g in zip(idx, got):
            (y, cr, cb), _, info = mine[i]
            c411 = bool(info[1])
            dy = np.abs(g[0].astype(int) - y.astype(int))
            dcr = np.abs(g[2].astype(int) - FC.windows_chroma(not c411, cr.astype(int)))
            dcb = np.abs(g[1].astype(int) - FC.windows_chroma(not c411, cb.astype(int)))
            for by, bx in sorted(set((int(r) // 8 * 8, int(c) // 8 * 8) for r, c in zip(*np.nonzero(dy > TOL)))):
                if overflowed(use[i], first, places, bx, by, g[0][by:by + 8, bx:bx + 8].astype(int)):
                    dy[by:by + 8, bx:bx + 8] = 0
                    explained += 1
            worst = max(worst, int(dy.max()))
            worst_c = max(worst_c, int(dcr.max()), int(dcb.max()))
            over += int((dy > TOL).sum() + (dcr > TOL).sum() + (dcb > TOL).sum())
            compared += 1
    # the player
    got, err = player(path, len(frames) + 5)
    want = [(y, to_420(cb.astype(int), bool(info[1])), to_420(cr.astype(int), bool(info[1])))
            for (y, cr, cb), _, info in mine]
    played = len(got) if got else 0
    same = sum(1 for g, w in zip(got or [], want) if all(np.array_equal(a, b) for a, b in zip(g, w)))
    said = [ln.split('] ', 1)[-1] for ln in err.splitlines() if 'dv: ' in ln and ' fps' in ln][:1]
    damaged = [ln.split('] ', 1)[-1] for ln in err.splitlines()
               if 'damaged' in ln or 'skipped' in ln or 'header' in ln]
    good = compared == len(same_kind) and max(worst, worst_c) <= TOL and played == len(frames) and same == len(use)
    print('%-28s %3d frames (%s)%s; %sframes with segments in trouble %d' % (
        name, len(frames), ', '.join(kinds), '' if limit >= len(frames) else ', the first %d decoded' % len(use),
        'headers unreadable %d, ' % unread if unread else '', bad))
    print('%-28s Windows on %d: luma within %d%s, chroma within %d; the player %d frames, %d of %d the same as '
          'ours%s' % ('', compared, worst, ' (and %d blocks as its overflow makes them)' % explained if explained else '',
                      worst_c, played, same, len(use), '' if good else '  <-- look'))
    print('%-28s %s' % ('', said[0] if said else 'no dv: line (%s)' % ((err.strip().splitlines() or ['?'])[-1])))
    for ln in damaged[:3]:
        print('%-28s %s' % ('', ln))
    return good


def main():
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    limit = int(a[0]) if a else 60
    only = sys.argv[sys.argv.index('--only') + 1] if '--only' in sys.argv else None
    names = sorted(n for n in os.listdir(FOLDER) if not n.endswith('.yuv') and (not only or n == only)
                   and os.path.isfile(os.path.join(FOLDER, n)))
    fails = sum(check(os.path.join(FOLDER, n), limit) is False for n in names)
    print('all files as they should be' if not fails else '%d files to look at' % fails)
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
