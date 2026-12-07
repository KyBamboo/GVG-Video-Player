# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The container's crop, as the player shows it: QuickTime's and ISO/IEC 14496-12's clean aperture ('clap': a width
and height, fractions, centred on the picture's centre moved by two offsets, also fractions) and Matroska's PixelCrop.

gvg --compare FILE --software --yuv OUT, with --container-crop and without, on
- ProRes files that tests/prores_enc.py writes, with clean apertures of every kind (centred, moved, fractions, odd
  edges, past the picture, the whole picture, broken, a sample entry wider than the picture) and with PixelCrop;
- the real files in build\\samples that have a 'clap' (DV, DVCPRO HD, XDCAM HD422, ProRes 4444).
Each cropped frame must be exactly the part of the uncropped one that the box says, worked out here with fractions
(a clean aperture: from (picture width - its width) / 2 + its horizontal offset to its width further on, both edges
rounded down, likewise down, against the picture as decoded; none if it doesn't fit), and the log must say the
crop. FFmpeg (a black box, where it's there) crops too: where its crop differs, that's said, not failed.

Usage: clean_aperture.py [--gvg EXE] [--ffmpeg EXE] [--samples DIR] [--out DIR] [--frames N] [--no-ffmpeg]
Needs numpy."""
import argparse, glob, math, os, re, struct, subprocess, sys
from fractions import Fraction

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tests'))
import prores_enc  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
ap.add_argument('--ffmpeg', default=os.path.join(ROOT, 'build', 'ffmpeg', 'bin', 'ffmpeg.exe'))
ap.add_argument('--samples', default=os.path.join(ROOT, 'build', 'samples'))
ap.add_argument('--out', default=os.path.join(ROOT, 'build', 'clap_tests'))
ap.add_argument('--frames', type=int, default=2)
ap.add_argument('--no-ffmpeg', action='store_true')
args = ap.parse_args()
os.makedirs(args.out, exist_ok=True)
use_ffmpeg = not args.no_ffmpeg and os.path.exists(args.ffmpeg)


def clap_rect(c):
    """A clean aperture's part of a w x h picture as decoded: (x, y, width, height), or None for all of it"""
    def rect(w, h):
        wn, wd, hn, hd, on, od, vn, vd = c
        if wn <= 0 or wd <= 0 or hn <= 0 or hd <= 0 or od <= 0 or vd <= 0:
            return None
        cw, ch = Fraction(wn, wd), Fraction(hn, hd)
        left, top = (w - cw) / 2 + Fraction(on, od), (h - ch) / 2 + Fraction(vn, vd)
        x, y, x1, y1 = math.floor(left), math.floor(top), math.floor(left + cw), math.floor(top + ch)
        if x < 0 or y < 0 or x1 > w or y1 > h or x1 <= x or y1 <= y or (x1 - x == w and y1 - y == h):
            return None
        return x, y, x1 - x, y1 - y
    return rect


def crop_rect(size, crop):
    """Matroska's PixelCrop (left, top, right, bottom), for pictures of the track's size"""
    def rect(w, h):
        l, t, r, b = crop
        if not any(crop) or (w, h) != size or l + r >= w or t + b >= h:
            return None
        return l, t, w - l - r, h - t - b
    return rect


def boxes(data, at, end):
    while at + 8 <= end:
        size, kind = struct.unpack_from('>I4s', data, at)
        head = 8
        if size == 1:
            size, head = struct.unpack_from('>Q', data, at + 8)[0], 16
        elif size == 0:
            size = end - at
        if size < head or at + size > end:
            return
        yield kind, at + head, at + size
        at += size


def file_clap(path):
    """The first video sample entry's size and 'clap' numbers, or None"""
    data = open(path, 'rb').read()
    found = []

    def walk(at, end):
        for kind, b, e in boxes(data, at, end):
            if kind in (b'moov', b'trak', b'mdia', b'minf', b'stbl'):
                walk(b, e)
            elif kind == b'hdlr' and data[b + 4:b + 8] != b'dhlr' and data[b + 8:b + 12] != b'vide':
                return  # (not a video track; QuickTime's data handler, in minf, doesn't say)
            elif kind == b'stsd' and not found:
                for ek, eb, ee in boxes(data, b + 8, e):
                    if ee - eb >= 78:
                        w, h = struct.unpack_from('>HH', data, eb + 24)
                        for ck, cb, ce in boxes(data, eb + 78, ee):
                            if ck == b'clap' and ce - cb >= 32:
                                found.append((w, h, struct.unpack_from('>8i', data, cb)))
                    break
    walk(0, len(data))
    return found[0] if found else None


def dump(path, crop):
    """gvg's first frames: ([(chroma kind, planes)], log)"""
    out = os.path.join(args.out, 'dump.yuv')
    if os.path.exists(out):
        os.remove(out)
    cmd = [args.gvg, '--compare', path, '--software', '--yuv', out, '--frames', str(args.frames)]
    if crop:
        cmd.append('--container-crop')
    p = subprocess.run(cmd, capture_output=True, text=True, errors='replace', timeout=600)
    got = open(out, 'rb').read() if os.path.exists(out) else b''
    frames, at = [], 0
    while at + 12 <= len(got):
        w, h, kind = struct.unpack_from('<III', got, at)
        at += 12
        bps, chroma = kind & 0xFFFF, kind >> 16
        if chroma == 0:  # NV12's or P010's, as 4:2:0
            sizes = [(h, w), ((h + 1) // 2, (w + 1) // 2), ((h + 1) // 2, (w + 1) // 2)]
        elif chroma == 4:  # luma alone
            sizes = [(h, w)]
        else:
            cw = w if chroma == 3 else (w + 1) // 2
            sizes = [(h, w), (h, cw), (h, cw)]
        planes = []
        for ph, pw in sizes:
            planes.append(np.frombuffer(got, '<u2' if bps == 2 else 'u1', ph * pw, at).reshape(ph, pw))
            at += ph * pw * bps
        frames.append((chroma, planes))
    return frames, p.stdout + p.stderr


def part(frame, rect):
    """A dumped frame's part as gvg --compare writes a cropped one (chroma from the pair a column or line falls in)"""
    chroma, planes = frame
    x, y, w, h = rect
    out = [planes[0][y:y + h, x:x + w]]
    for c in planes[1:]:
        if chroma == 0:
            out.append(c[y // 2:y // 2 + (h + 1) // 2, x // 2:x // 2 + (w + 1) // 2])
        elif chroma == 3:
            out.append(c[y:y + h, x:x + w])
        else:
            out.append(c[y:y + h, x // 2:x // 2 + (w + 1) // 2])
    return out


def ffmpeg_luma(path, crop):
    """FFmpeg's first picture's luma; with setparams only where FFmpeg wants it (it takes a matrix_coefficients of 0
    for RGB and won't convert that, but setparams changes how it converts DV's cropped pictures)"""
    for vf in ('', 'setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709,'):
        cmd = [args.ffmpeg, '-hide_banner']  # (showinfo's line, at the info level, gives the size)
        if path.lower().endswith(('.mov', '.mp4')):
            cmd += ['-ignore_editlist', '1']
        if not crop:
            cmd += ['-apply_cropping', 'none']
        cmd += ['-i', path, '-frames:v', '1', '-vf', vf + 'showinfo,format=gray16le', '-f', 'rawvideo', '-']
        p = subprocess.run(cmd, capture_output=True, timeout=600)
        m = re.search(rb' s:(\d+)x(\d+) ', p.stderr)
        if p.returncode or not m:
            continue
        w, h = int(m.group(1)), int(m.group(2))
        if len(p.stdout) >= w * h * 2:
            return np.frombuffer(p.stdout, '<u2', w * h).reshape(h, w)
    return None


def ffmpeg_rect(path, near):
    """Where FFmpeg's cropped picture lies in its uncropped one (the place nearest ours that fits), or why not"""
    whole, cut = ffmpeg_luma(path, False), ffmpeg_luma(path, True)
    if whole is None or cut is None:
        return 'decodes nothing'
    H, W = whole.shape
    h, w = cut.shape
    if (w, h) == (W, H):
        return (0, 0, W, H)
    nx, ny = (near[0], near[1]) if near else ((W - w) // 2, (H - h) // 2)
    places = sorted(((x, y) for x in range(0, W - w + 1) for y in range(0, H - h + 1)
                     if abs(x - nx) <= 12 and abs(y - ny) <= 12), key=lambda q: abs(q[0] - nx) + abs(q[1] - ny))
    for x, y in places:
        if np.array_equal(whole[y:y + h, x:x + w], cut):
            return (x, y, w, h)
    return '%dx%d, from nowhere near ours' % (w, h)


def check(path, rect_for, how):
    """rect_for(w, h): the part of a picture of that size to show (None: all of it). (verdict, what, ours)"""
    whole, _ = dump(path, False)
    cut, log = dump(path, True)
    if not whole:
        return 'refused', 'gvg decodes nothing', None
    H, W = whole[0][1][0].shape
    rect = rect_for(W, H)
    said = re.search(r"crop: (\d+)x(\d+) at (\d+),(\d+) of (\d+)x(\d+)", log)
    if rect is None:
        if said:
            return 'FAIL', 'cropped (%s), where %s says to show all of %dx%d' % (said.group(0), how, W, H), None
        if len(cut) != len(whole) or any(not all(np.array_equal(a, b) for a, b in zip(c[1], f[1])) for c, f in zip(cut, whole)):
            return 'FAIL', 'frames differ with --container-crop, where there is no crop', None
        return 'ok', 'all %dx%d shown (%s)' % (W, H, how), (0, 0, W, H)
    x, y, w, h = rect
    if not said or tuple(int(v) for v in said.groups()) != (w, h, x, y, W, H):
        return 'FAIL', 'the log says %s, not %dx%d at %d,%d of %dx%d' % (said.group(0) if said else 'no crop', w, h, x, y, W, H), None
    if len(cut) != len(whole):
        return 'FAIL', '%d frames cropped, %d whole' % (len(cut), len(whole)), None
    for k, (c, f) in enumerate(zip(cut, whole)):
        want = part(f, rect)
        if [p.shape for p in c[1]] != [p.shape for p in want]:
            return 'FAIL', 'frame %d: planes %s, not %s' % (k, [p.shape for p in c[1]], [p.shape for p in want]), None
        if not all(np.array_equal(a, b) for a, b in zip(c[1], want)):
            return 'FAIL', 'frame %d: not the part %dx%d at %d,%d' % (k, w, h, x, y), None
    return 'ok', '%dx%d at %d,%d of %dx%d (%s)' % (w, h, x, y, W, H, how), rect


def clap_how(c):
    return 'clap %d/%d x %d/%d, offsets %d/%d, %d/%d' % tuple(c)


def made_up():
    """ProRes files with crops of every kind: (name, path, rect_for, how)"""
    out = []
    claps = [
        ('centred', (112, 1, 64, 1, 0, 1, 0, 1)),
        ('moved', (96, 1, 48, 1, -6, 1, 5, 1)),
        ('fraction_width', (1215, 10, 69, 1, 0, 1, 0, 1)),
        ('fraction_like_dv', (7424, 59, 70, 1, 0, 1, 0, 1)),
        ('fraction_offsets', (100, 1, 50, 1, 1, 3, -5, 2)),
        ('negative_fraction', (100, 1, 50, 1, -7, 3, 0, 1)),
        ('odd_edges', (101, 1, 51, 1, 0, 1, 0, 1)),
        ('past_the_picture', (120, 1, 60, 1, 10, 1, 0, 1)),
        ('whole_picture', (128, 1, 72, 1, 0, 1, 0, 1)),
        ('broken', (100, 0, 50, 1, 0, 1, 0, 1)),
    ]
    f422 = [prores_enc.encode(prores_enc.Config(width=128, height=72, chroma=2, limit=16384), seed=k)
            for k in range(args.frames)]
    for name, c in claps:
        path = os.path.join(args.out, 'clap_%s.mov' % name)
        prores_enc.write_mov(path, f422, clap=c)
        out.append(('clap_' + name, path, clap_rect(c), clap_how(c)))
    # a sample entry wider than the pictures (as DVCPRO HD's give the size they're shown at)
    c = (120, 1, 64, 1, 0, 1, 0, 1)
    path = os.path.join(args.out, 'clap_wide_entry.mov')
    prores_enc.write_mov(path, f422, clap=c, entry_size=(160, 72), pasp=(5, 4))
    out.append(('clap_wide_entry', path, clap_rect(c), clap_how(c) + ', sample entry 160x72'))
    f444 = [prores_enc.encode(prores_enc.Config(width=120, height=68, chroma=3, alpha=1, limit=16384), seed=k)
            for k in range(args.frames)]
    c = (112, 1, 60, 1, -3, 1, 1, 1)
    path = os.path.join(args.out, 'clap_444_moved.mov')
    prores_enc.write_mov(path, f444, clap=c, pasp=(4, 3))
    out.append(('clap_444_moved', path, clap_rect(c), clap_how(c)))
    fs = [prores_enc.encode(prores_enc.Config(width=128, height=72, chroma=2, limit=16384, stripped=True), seed=k)
          for k in range(args.frames)]
    for name, crop in (('even', (6, 4, 10, 4)), ('odd', (3, 1, 4, 2)), ('none', (0, 0, 0, 0)), ('too_much', (64, 0, 64, 0))):
        path = os.path.join(args.out, 'pixelcrop_%s.mkv' % name)
        prores_enc.write_mkv(path, fs, crop=crop)
        out.append(('pixelcrop_' + name, path, crop_rect((128, 72), crop), 'PixelCrop %d, %d, %d, %d' % crop))
    return out


def real():
    out = []
    for p in sorted(glob.glob(os.path.join(args.samples, '**', '*'), recursive=True)):
        if not os.path.isfile(p) or os.path.splitext(p)[1].lower() not in ('.mov', '.mp4', '.m4v'):
            continue
        c = file_clap(p)
        if c:
            w, h, nums = c
            out.append((os.path.relpath(p, args.samples), p, clap_rect(nums), clap_how(nums) + ', sample entry %dx%d' % (w, h)))
    return out


failed = 0
for stage, cases in (('made-up files (tests/prores_enc.py)', made_up()), ('real files (%s)' % args.samples, real())):
    print('---', stage)
    for name, path, rect_for, how in cases:
        verdict, why, ours = check(path, rect_for, how)
        ff = ''
        if use_ffmpeg and verdict == 'ok':
            r = ffmpeg_rect(path, ours)
            ff = '; FFmpeg the same' if r == ours else '; FFmpeg: ' + (r if isinstance(r, str) else
                                                                     '%dx%d at %d,%d' % (r[2], r[3], r[0], r[1]))
        print('%-4s %s: %s%s' % (verdict, name, why, ff))
        failed += verdict == 'FAIL'
print('all passed' if not failed else '%d failed' % failed)
sys.exit(1 if failed else 0)
