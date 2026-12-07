# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Apple ProRes: our decoder (build/prorestest.dll, src/prores.c) on frames written from SMPTE RDD 36:2022
(tests/prores_enc.py) and on real files against FFmpeg (a black box), and the player (media_prores.c) on both.

1. Made-up frames, case by case (CASES: sizes that aren't whole macroblocks, 4:2:2 and 4:4:4, progressive frames and
   both field orders, 8 and 16-bit alpha, custom matrices, every slice size, quantization indices past 128, headers
   longer than their contents, stuffing, zero bytes after components' data, empty chroma components, frames without
   frame_size and 'icpf', bitstream version 1 without alpha, and coefficients far past any picture's): every block's
   quantized coefficients and every slice's quantization index must be the encoder's, alpha exact, and the samples
   RDD 36's (7.3 to 7.5) in doubles, give or take one where the value before rounding is within 1e-6 of a half.
   FFmpeg decodes the same frames from QuickTime files as a check on the encoder (cases whose coefficients stay in
   the transform's range): within 1 of RDD 36's samples (taking its range, 4 to 2^b - 5), leaving out blocks whose
   values go past the range before clamping (where its fixed-point transform can overflow), and frames whose two
   fields have different numbers of macroblock rows (a height of 32n + 1 to 32n + 16, odd: RDD 36 6.2 gives each
   picture its own height in macroblocks; FFmpeg takes the first's for both and refuses the frame).
2. Real files (--samples): each frame's samples must be RDD 36's in doubles from the coefficients we read, and
   within 1 of FFmpeg's (ours clamped to its range); alpha within 1 of FFmpeg's (which takes 16-bit alpha to 12 bits
   its own way).
3. The player: gvg --compare --software --yuv on QuickTime, Matroska (V_PRORES: no frame_size or 'icpf') and AVI
   files of made-up frames, and on the real files: its frames must be the DLL's, sample for sample, one after another
   (from wherever a QuickTime edit list starts it).

    py -3.11 tests/prores_check.py [--samples FOLDER] [--frames N] [--only NAME] [--no-ffmpeg] [--no-player]

Needs build/prorestest.dll, build/gvg.exe, numpy, and FFmpeg (build/ffmpeg/bin/ffmpeg.exe) for the FFmpeg checks."""
import argparse
import ctypes
import os
import struct
import subprocess
import sys

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tests'))
import prores_enc as E  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument('--samples', default=os.path.join(ROOT, 'build', 'samples', 'prores'))
ap.add_argument('--out', default=os.path.join(ROOT, 'build', 'prores_tests'))
ap.add_argument('--dll', default=os.path.join(ROOT, 'build', 'prorestest.dll'))
ap.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
ap.add_argument('--ffmpeg', default=os.path.join(ROOT, 'build', 'ffmpeg', 'bin', 'ffmpeg.exe'))
ap.add_argument('--frames', type=int, default=3, help='frames of each real file')
ap.add_argument('--only', default='')
ap.add_argument('--no-ffmpeg', action='store_true')
ap.add_argument('--no-player', action='store_true')
args = ap.parse_args()

dll = ctypes.CDLL(args.dll)
dll.prt_threads(0)
ffmpeg = None if args.no_ffmpeg or not os.path.exists(args.ffmpeg) else args.ffmpeg
L = 16384  # |QF * W * qScale| within the transform's input range (Annex A: F within +-2048)

C = E.Config
CASES = [
    ('p422', C(width=64, height=32, limit=L), 2),
    ('p422_odd_log2_1', C(width=100, height=58, log2_slice=1, limit=L), 2),
    ('p422_log2_0_q_high', C(width=72, height=40, log2_slice=0, q=(129, 224), limit=L), 2),
    ('p422_log2_2_q_low', C(width=200, height=37, log2_slice=2, q=(1, 6), big=0.1, full=0.05, limit=L), 2),
    ('p444_tff_alpha8', C(width=100, height=58, chroma=3, interlace=1, alpha=1, luma_matrix=True, log2_slice=1,
                          limit=L), 2),
    ('p422_bff_alpha16', C(width=70, height=45, interlace=2, alpha=2, luma_matrix=True, chroma_matrix=True,
                           log2_slice=0, limit=L), 2),
    ('p444_bff_odd', C(width=50, height=33, chroma=3, interlace=2, chroma_matrix=True, limit=L), 2),
    ('p422_tff_odd', C(width=33, height=17, interlace=1, log2_slice=2, limit=L), 2),
    ('p422_tff_rows', C(width=48, height=33, interlace=1, alpha=1, limit=L), 2),  # fields of 2 and 1 rows
    ('p422_alpha_runs', C(width=256, height=48, alpha=1, escape=0.5, limit=L), 2),
    ('p444_alpha16_runs', C(width=272, height=40, chroma=3, alpha=2, escape=0.0, limit=L), 2),
    ('p422_headers_stuffing', C(width=80, height=48, extra_frame=3, extra_picture=2, extra_slice=1, stuffing=100,
                                pad=3, limit=L), 2),
    ('p422_empty_chroma', C(width=96, height=48, empty=0.3, limit=L), 2),
    ('p422_version1', C(width=64, height=48, version=1, aspect=2, rate=3, colour=(9, 16, 9), limit=L), 2),
    ('p444_720p', C(width=1280, height=720, chroma=3, alpha=2, limit=L), 1),
    ('p422_1080i', C(width=1920, height=1080, interlace=1, luma_matrix=True, chroma_matrix=True, limit=L), 1),
    ('wild', C(width=96, height=64, big=0.2, full=0.1, wild=0.1), 2),  # far past any picture's (not for FFmpeg)
    ('wild444', C(width=96, height=64, chroma=3, alpha=2, big=0.2, full=0.1, wild=0.1, q=(1, 4)), 2),
]
PLAYER = ['p422_odd_log2_1', 'p444_tff_alpha8', 'p422_bff_alpha16', 'p422_version1']  # also as MKV and AVI


def decode(data, nq=0):
    """The DLL's frame: (return, planes [Y, Cb, Cr, A], coefficients, quantization indices, info)"""
    v = (ctypes.c_int * 20)()
    if not dll.prt_info(data, len(data), v):
        return None
    info = dict(zip('version encoder width height chroma interlace alpha aspect rate primaries transfer matrix '
                    'mb_width rows0 rows1 lines start'.split(), v[:17]))
    pw, ph = info['mb_width'] * 16, info['lines']
    cw = pw if info['chroma'] == 3 else pw // 2
    depth = 12 if info['chroma'] == 3 else 10
    P = [np.zeros((ph, pw), np.uint16), np.zeros((ph, cw), np.uint16), np.zeros((ph, cw), np.uint16),
         np.zeros((ph, pw), np.uint16)]
    strides = (ctypes.c_int * 4)(pw, cw, cw, pw)
    ptr = [x.ctypes.data_as(ctypes.POINTER(ctypes.c_uint16)) for x in P]
    nb = 4 + 2 * (4 if info['chroma'] == 3 else 2)
    nmb = info['mb_width'] * (info['rows0'] + info['rows1'])
    coef = np.zeros((nmb, nb, 64), np.int32)
    q = np.zeros(max(nq, 1), np.uint8)
    r = dll.prt_decode(data, len(data), depth, ptr[0], ptr[1], ptr[2], ptr[3] if info['alpha'] else None, strides,
                       coef.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)),
                       q.ctypes.data_as(ctypes.POINTER(ctypes.c_uint8)) if nq else None)
    return r, P, coef, q, info, depth


def compare_ref(P, ref, ties, w, h, chroma, alpha):
    """Our planes against the reference's: notes on what differs (empty if nothing)"""
    notes = []
    for c in range(3):
        cw = w if c == 0 or chroma == 3 else (w + 1) // 2
        d = np.abs(P[c][:h, :cw].astype(np.int64) - ref[c][:h, :cw])
        bad = (d > 1) | ((d == 1) & ~ties[c][:h, :cw])
        if bad.any():
            notes.append('%s: %d samples off (by up to %d)' % ('Y Cb Cr'.split()[c], bad.sum(), d.max()))
    if alpha:
        d = np.abs(P[3][:h, :w].astype(np.int64) - ref[3][:h, :w])
        if d.any():
            notes.append('alpha: %d samples off' % (d > 0).sum())
    return notes


def ffmpeg_frames(path, w, h, chroma, alpha, n):
    """FFmpeg's first n frames of a file: lists of planes (Y, Cb, Cr[, A]) at 10 bits (4:2:2) or 12 (4:4:4)"""
    pix = ('yuva444p12le' if alpha else 'yuv444p12le') if chroma == 3 else ('yuva422p10le' if alpha else 'yuv422p10le')
    opts = ['-ignore_editlist', '1'] if path.lower().endswith('.mov') else []
    # (its colour tags set, as FFmpeg reads a matrix_coefficients of 0 as H.273's GBR, not RDD 36's unspecified, and
    # won't convert from it: the samples as decoded)
    r = subprocess.run([ffmpeg, '-v', 'error'] + opts + ['-apply_cropping', 'none', '-i', path, '-frames:v', str(n),
                        '-vf', 'setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709',
                        '-f', 'rawvideo', '-pix_fmt', pix, '-'], capture_output=True, timeout=600)
    cw = w if chroma == 3 else (w + 1) // 2
    dims = [(h, w), (h, cw), (h, cw)] + ([(h, w)] if alpha else [])
    fs = sum(a * b for a, b in dims) * 2
    out = []
    for k in range(len(r.stdout) // fs):
        a = np.frombuffer(r.stdout, '<u2', fs // 2, k * fs)
        at, planes = 0, []
        for hh, ww in dims:
            planes.append(a[at:at + hh * ww].reshape(hh, ww).astype(np.int64))
            at += hh * ww
        out.append(planes)
    return out


def player_frames(path, n):
    """gvg --compare --software --yuv: the player's first n frames' own planes (Y, Cb, Cr)"""
    tmp = os.path.join(args.out, 'player.yuv')
    if os.path.exists(tmp):
        os.remove(tmp)
    p = subprocess.run([args.gvg, '--compare', path, '--software', '--yuv', tmp, '--frames', str(n)],
                       capture_output=True, text=True, errors='replace', timeout=600)
    got = open(tmp, 'rb').read() if os.path.exists(tmp) else b''
    frames, at = [], 0
    while at + 12 <= len(got):
        w, h, kind = struct.unpack_from('<III', got, at)
        at += 12
        bps, chroma = kind & 0xFFFF, kind >> 16
        cw = w if chroma == 3 else (w + 1) // 2
        planes = []
        for c in range(3):
            pw = w if c == 0 else cw
            planes.append(np.frombuffer(got, '<u2' if bps == 2 else 'u1', pw * h, at).reshape(h, pw).astype(np.int64))
            at += pw * h * bps
        frames.append(planes)
    log = [l.strip() for l in (p.stdout + p.stderr).splitlines() if 'prores:' in l]
    return frames, log


def check_player(path, ours, w, h, chroma):
    """The player's frames of a file against ours (the DLL's planes, frame by frame from the file's start)"""
    got, log = player_frames(path, len(ours))
    notes = [l for l in log if 'damage' in l or 'skipped' in l or "can't" in l]
    if not got:
        return ['no frames from the player'] + log[:2]
    cw = w if chroma == 3 else (w + 1) // 2
    same = lambda g, o: all(g[c].shape == (h, w if c == 0 else cw) and
                            (g[c] == o[c][:h, :(w if c == 0 else cw)]).all() for c in range(3))
    start = next((j for j in range(len(ours)) if same(got[0], ours[j])), None)
    if start is None:
        return notes + ['its first frame is none of the first %d decoded' % len(ours)]
    for k, g in enumerate(got):
        if start + k >= len(ours):
            break
        if not same(g, ours[start + k]):
            notes.append('frame %d differs' % k)
    if len(got) < len(ours) - start:
        notes.append('only %d frames out' % len(got))
    return notes


os.makedirs(args.out, exist_ok=True)
fails = 0

print('--- made-up frames (tests/prores_enc.py)')
for name, cfg, n in CASES:
    if args.only not in name:
        continue
    frames = [E.encode(cfg, seed=k + 1) for k in range(n)]
    notes, planes = [], []
    for k, f in enumerate(frames):
        r = decode(f.data, len(f.qindex))
        if r is None:
            notes.append('frame %d: not taken for a ProRes frame' % k)
            continue
        ret, P, coef, q, info, depth = r
        planes.append(P)
        if ret:
            notes.append('frame %d: %d slices damaged' % (k, ret))
        if not (coef == f.qf).all():
            notes.append('frame %d: %d coefficients differ' % (k, (coef != f.qf).sum()))
        if not (q == f.qindex).all():
            notes.append('frame %d: %d quantization indices differ' % (k, (q != f.qindex).sum()))
        ref, ties, _ = E.reference(f, depth)
        notes += ['frame %d: %s' % (k, x) for x in compare_ref(P, ref, ties, cfg.width, cfg.height, cfg.chroma, cfg.alpha)]
    mov = os.path.join(args.out, name + '.mov')
    if not cfg.stripped:
        E.write_mov(mov, frames)
    ff = ''
    if ffmpeg and cfg.limit and not cfg.stripped and len(set(frames[0].mb_rows)) > 1:
        ff = '; not for FFmpeg (fields of %d and %d macroblock rows)' % tuple(frames[0].mb_rows)
    elif ffmpeg and cfg.limit and not cfg.stripped:
        got = ffmpeg_frames(mov, cfg.width, cfg.height, cfg.chroma, cfg.alpha, n)
        depth = 12 if cfg.chroma == 3 else 10
        lo, hi = 4, (1 << depth) - 5
        worst, skipped = 0, 0
        if len(got) != n:
            notes.append('FFmpeg: %d frames of %d' % (len(got), n))
        for k, g in enumerate(got):
            ref, _, inrange = E.reference(frames[k], depth)
            for c in range(3):
                cw = cfg.width if c == 0 or cfg.chroma == 3 else (cfg.width + 1) // 2
                R, inside = ref[c][:cfg.height, :cw], inrange[c][:cfg.height, :cw]
                d = np.abs(g[c] - np.clip(R, lo, hi))
                worst = max(worst, int(d[inside].max()) if inside.any() else 0)
                skipped += int((d[~inside] > 1).sum())
            if cfg.alpha:
                worst = max(worst, int(np.abs(g[3] - ref[3][:cfg.height, :cfg.width]).max()))
        if worst > 1:
            notes.append('FFmpeg: off by up to %d' % worst)
        ff = '; FFmpeg within %d%s' % (worst, ' (and %d samples off in blocks past the range)' % skipped if skipped else '')
    if not args.no_player and name in PLAYER:
        for ext in ('.mov', '.mkv', '.avi'):
            path = os.path.join(args.out, name + ext)
            if ext == '.mkv':
                stripped = [E.encode(E.Config(**{**cfg.__dict__, 'stripped': True}), seed=k + 1) for k in range(n)]
                E.write_mkv(path, stripped)
            elif ext == '.avi':
                E.write_avi(path, frames)
            notes += ['player %s: %s' % (ext, x) for x in check_player(path, planes, cfg.width, cfg.height, cfg.chroma)]
    ok = not notes
    fails += not ok
    print('%s %s: %d frames %dx%d %s%s%s%s' % ('ok  ' if ok else 'FAIL', name, n, cfg.width, cfg.height,
                                             '4:4:4' if cfg.chroma == 3 else '4:2:2',
                                             ' fields' if cfg.interlace else '', ff,
                                             '; ' + '; '.join(notes[:6]) if notes else ''))


def real_frames(data, n):
    """The first n frames of a file, found by their frame_size and 'icpf'"""
    out, p = [], 0
    while len(out) < n:
        i = data.find(b'icpf', p)
        if i < 4:
            break
        size = int.from_bytes(data[i - 4:i], 'big')
        if size < 28 or i - 4 + size > len(data):
            p = i + 4
            continue
        out.append(data[i - 4:i - 4 + size])
        p = i - 4 + size
    return out


def as_frame(data, info, coef, q):
    """A real frame as prores_enc.reference() wants it: its matrices, pictures' slice sizes, and what we read"""
    h = data[info['start']:]
    hs = int.from_bytes(h[0:2], 'big')
    flags = h[19]
    wl = list(h[20:84]) if flags & 2 else [4] * 64
    wc = list(h[20 + 64 * (flags >> 1 & 1):84 + 64 * (flags >> 1 & 1)]) if flags & 1 else list(wl)
    rows = [info['rows0']] + ([info['rows1']] if info['interlace'] else [])
    log2, at = [], hs
    for _ in rows:
        log2.append(h[at + 7] >> 4 & 3)
        at += int.from_bytes(h[at + 1:at + 5], 'big')
    W, H = info['width'], info['height']
    vs = [H] if not info['interlace'] else ([(H + 1) // 2, H // 2] if info['interlace'] == 1 else [H // 2, (H + 1) // 2])
    cfg = E.Config(width=W, height=H, chroma=info['chroma'], interlace=info['interlace'], alpha=0)
    return E.Frame(data, cfg, (wl, wc), info['mb_width'], rows, vs, coef.astype(np.int64), q, [], log2)


print('--- real files (%s)' % args.samples)
names = sorted(f for f in os.listdir(args.samples) if os.path.splitext(f)[1].lower() in ('.mov', '.mxf', '.mkv', '.avi')
               and args.only in f) if os.path.isdir(args.samples) else []
for name in names:
    path = os.path.join(args.samples, name)
    with open(path, 'rb') as fh:
        data = fh.read(256 << 20)
    frames = real_frames(data, args.frames + 2)
    if not frames:
        print('FAIL %s: no ProRes frames found' % name)
        fails += 1
        continue
    notes, ours = [], []
    first = decode(frames[0])
    info0 = first[4]
    W, H, ch, alpha = info0['width'], info0['height'], info0['chroma'], info0['alpha']
    ff = ffmpeg_frames(path, W, H, ch, alpha, args.frames) if ffmpeg else []
    worst, worst_a = 0, 0
    for k, fr in enumerate(frames):
        v = (ctypes.c_int * 20)()
        if not dll.prt_info(fr, len(fr), v):
            notes.append('frame %d: not taken for a ProRes frame' % k)
            break
        start, hs = v[16], int.from_bytes(fr[v[16]:v[16] + 2], 'big')
        pic, nq, at = fr[start + hs:], 0, 0  # slices in all: each picture's rows by its slices a row
        for rows in [v[13]] + ([v[14]] if v[5] else []):
            nq += rows * len(E.slice_sizes(v[12], pic[at + 7] >> 4 & 3))
            at += int.from_bytes(pic[at + 1:at + 5], 'big')
        ret, P, coef, q, info, depth = decode(fr, nq)
        ours.append(P)
        if ret:
            notes.append('frame %d: %d slices damaged' % (k, ret))
        if k >= args.frames:
            continue
        ref, ties, _ = E.reference(as_frame(fr, info, coef, q), depth)
        notes += ['frame %d: against RDD 36 from our coefficients: %s' % (k, x)
                  for x in compare_ref(P, ref, ties, W, H, ch, False)]
        if k < len(ff):
            lo, hi = 4, (1 << depth) - 5
            for c in range(3):
                cw = W if c == 0 or ch == 3 else (W + 1) // 2
                d = np.abs(np.clip(P[c][:H, :cw].astype(np.int64), lo, hi) - ff[k][c])
                worst = max(worst, int(d.max()))
            if alpha:
                worst_a = max(worst_a, int(np.abs(P[3][:H, :W].astype(np.int64) - ff[k][3]).max()))
    if ffmpeg:
        if len(ff) < min(args.frames, len(frames)):
            notes.append('FFmpeg gave %d frames' % len(ff))
        if worst > 1 or worst_a > 1:
            notes.append('FFmpeg: off by up to %d (alpha %d)' % (worst, worst_a))
    if not args.no_player:
        notes += ['player: %s' % x for x in check_player(path, ours, W, H, ch)]
    ok = not notes
    fails += not ok
    print('%s %s: %dx%d %s%s%s, %s%s' % ('ok  ' if ok else 'FAIL', name, W, H, '4:4:4' if ch == 3 else '4:2:2',
                                       ' fields' if info0['interlace'] else '', ' alpha' if alpha else '',
                                       'FFmpeg within %d' % worst if ff else 'no FFmpeg',
                                       '; ' + '; '.join(notes[:6]) if notes else ''))

print('all passed' if not fails else '%d failed' % fails)
sys.exit(1 if fails else 0)
