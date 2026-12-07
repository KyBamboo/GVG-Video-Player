# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Theora check: clips made by tests/theora_enc.py (written from the Theora specification), decoded by ours.

Each clip's frames from our decoder (gvg --compare --yuv) must be the encoder's own reconstruction exactly; with
--mf each is also compared with Windows' Theora decoder (the Web Media Extensions' FFmpeg one, through Media
Foundation), frame for frame (see windows() for what it shows differently). A seek check decodes from the middle
(--start): the frames from there on must be the same ones.

  yuv420   176x144 4:2:0: every mode, both vector codings, 1 to 3 qi values, key frames every 10
  odd      171x131 inside 192x144 at (3, 5), 24000/1001 fps, 0-byte packets (repeats) among the frames
  yuv422   160x128 4:2:2
  yuv444   144x112 4:4:4
  golden   golden-frame modes mostly, KFGSHIFT 3
  sparse   few coded blocks: long EOB runs, partly coded super blocks, coarse quantization
  big      1280x720: runs longer than 4129 in the coded-block and qi bit strings
  ranges   quant ranges ending at qi 31, 47, 55, 59, 61 and 62, their sizes read as the specification says (in
           ilog(62 - qi) bits); not compared with Windows, whose decoder reads one bit more at those (ilog(63 - qi))
  alt      the same ranges written as Windows' decoder reads them: ours falls back to that reading

Usage: theora_check.py OUTDIR [--mf] [--only NAME[,NAME]]
"""
import os, struct, subprocess, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import theora_enc as te

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')


def content(i, fw, fh, pf, seed):
    """Frame i of a moving picture (the whole coded frame), the bottom row first; and its motion in half pixels."""
    r = np.random.default_rng(seed * 1000 + i)
    y, x = np.mgrid[0:fh, 0:fw]
    dx, dy = 3, 2  # the square's motion, pixels per frame (down the picture)
    Y = (x * 180 // fw + y * 50 // fh + 20 + 20 * np.sin((x + 2 * i) / 7.0) * np.cos(y / 9.0)).astype(np.int64)
    sx, sy = (10 + dx * i) % max(1, fw - 40), (8 + dy * i) % max(1, fh - 40)
    sq = (x >= sx) & (x < sx + 32) & (y >= sy) & (y < sy + 32)
    Y[sq] = 200 + ((x[sq] - sx) ^ (y[sq] - sy)) % 40
    cx, cy = fw * 2 // 3 - i, fh // 2 + (i % 7)
    disc = (x - cx) ** 2 + (y - cy) ** 2 < (min(fw, fh) // 6) ** 2
    Y[disc] = 60 + (x[disc] * 3 + y[disc] * 5) % 50
    Y += r.integers(-6, 7, Y.shape)
    cw = fw if pf == 3 else fw // 2
    ch = fh // 2 if pf == 0 else fh
    cy_, cx_ = np.mgrid[0:ch, 0:cw]
    U = 128 + 60 * np.sin((cx_ + i) / 11.0) + r.integers(-3, 4, (ch, cw))
    V = 128 + 50 * np.cos((cy_ - i) / 8.0) + r.integers(-3, 4, (ch, cw))
    sxc, syc = sx * cw // fw, sy * ch // fh
    box = (cx_ >= sxc) & (cx_ < sxc + 32 * cw // fw) & (cy_ >= syc) & (cy_ < syc + 32 * ch // fh)
    U[box], V[box] = 90, 220
    planes = [np.clip(p, 0, 255).astype(np.uint8)[::-1].copy() for p in (Y, U, V)]
    return planes, (-2 * dx, 2 * dy)  # (vectors point into the reference, and Theora's y goes up)


CLIPS = {
    'yuv420': dict(mb=(11, 9), pf=0, frames=24, kf=10, seed=1),
    'odd': dict(mb=(12, 9), pf=0, frames=20, kf=8, seed=2, pic=(171, 131, 3, 5), fps=(24000, 1001), repeats=(5, 6, 13)),
    'yuv422': dict(mb=(10, 8), pf=2, frames=16, kf=8, seed=3),
    'yuv444': dict(mb=(9, 7), pf=3, frames=16, kf=8, seed=4),
    'golden': dict(mb=(10, 8), pf=0, frames=24, kf=7, seed=5, kfgshift=3, modes=[1, 1, 1, 1, 1, 6, 6, 1]),
    'sparse': dict(mb=(12, 10), pf=0, frames=16, kf=16, seed=6, p_coded=0.45, sparse=True, qi=(0, 20)),
    'big': dict(mb=(80, 45), pf=0, frames=3, kf=3, seed=7, p_coded=0.97, big=True),
    'ranges': dict(mb=(11, 9), pf=0, frames=8, kf=4, seed=8, ranges=True, mf=False),
    'alt': dict(mb=(11, 9), pf=0, frames=8, kf=4, seed=9, ranges=True, alt=True),
}

# quant ranges ending where 63 - qi is a power of 2
EDGE_RANGES = [[('new', [0, 1, 2, 3, 4, 5, 0, 1], [31, 16, 8, 4, 2, 1, 1]), ('new', [5, 4, 3], [62, 1]), ('copy', 0)],
               [('new', [3, 2, 1], [61, 2]), ('copy', 0), ('new', [1, 2, 3, 4], [31, 28, 4])]]


def make(name, c, folder):
    fmbw, fmbh = c['mb']
    fw, fh = 16 * fmbw, 16 * fmbh
    setup = None
    if c.get('ranges'):
        import random
        setup = te.Setup(random.Random(c['seed']), ranges=EDGE_RANGES, alt_sizes=c.get('alt', False))
    enc = te.Encoder(fmbw, fmbh, c['pf'], pic=c.get('pic'), fps=c.get('fps', (30, 1)), kfgshift=c.get('kfgshift', 6),
                     seed=c['seed'], cs=c['seed'] % 3, setup=setup)
    rng = enc.rng
    packets, recon = [], []  # recon: (frame number, picture) of each frame output (none for a 0-byte packet)
    qlo, qhi = c.get('qi', (10, 60))
    for i in range(c['frames']):
        if i in c.get('repeats', ()):
            packets.append(enc.repeat())
            continue
        planes, hint = content(i, fw, fh, c['pf'], c['seed'])
        intra = i % c['kf'] == 0
        if c.get('big'):
            qis = [rng.randint(qlo, qhi), rng.randint(qlo, qhi)]
            o = dict(qii_random=False, variety=True)  # (every block the first qi: a run of all the blocks)
        else:
            qis = [rng.randint(qlo, qhi) for _ in range(rng.randint(1, 3))]
            o = dict(qii_random=True)
        o.update(hint=hint, scheme=i % 8, mvmode=i % 2, p_coded=c.get('p_coded', 0.85), sparse=c.get('sparse'))
        if 'modes' in c:
            o['modes'] = c['modes']
        packets.append(enc.encode(planes, intra, qis, o))
        recon.append((i, enc.recon()))
    data = te.ogg(enc.headers(), packets, enc.granules, rng=rng)
    path = os.path.join(folder, name + '.ogv')
    open(path, 'wb').write(data)
    return path, enc, recon


def expected_yuv(enc, frame):
    """What gvg --compare --yuv writes for a frame: the picture region, top row first; 4:2:0 as I420 (chroma from
    the pair an odd offset falls in), 4:2:2 and 4:4:4 as their own planes."""
    g = enc.geo
    pw, ph, px, py = enc.pic
    fh = g.ph[0]
    top = fh - py - ph  # (the offset counts from the bottom)
    planes = [p[::-1] for p in frame]
    out = [planes[0][top:top + ph, px:px + pw]]
    if enc.pf == 0:
        cw, ch = (pw + 1) // 2, (ph + 1) // 2
        for p in planes[1:]:
            out.append(p[top // 2:top // 2 + ch, px // 2:px // 2 + cw])
        head = struct.pack('<3I', pw, ph, 1)
    else:
        cw = pw if enc.pf == 3 else (pw + 1) // 2
        x0 = px if enc.pf == 3 else px // 2
        for p in planes[1:]:
            out.append(p[top:top + ph, x0:x0 + cw])
        head = struct.pack('<3I', pw, ph, 1 | (2 if enc.pf == 2 else 3) << 16)
    return head + b''.join(np.ascontiguousarray(p).tobytes() for p in out)


def run(args, timeout=600):
    return subprocess.run([GVG] + args, capture_output=True, text=True, errors='replace', timeout=timeout)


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
    d = open(out, 'rb').read()
    os.remove(out)
    frames, at = [], 0
    while at + 12 <= len(d):
        w, h, f = struct.unpack('<3I', d[at:at + 12])
        cf = f >> 16
        size = w * h + (2 * ((w + 1) // 2) * ((h + 1) // 2) if cf == 0 else
                        2 * ((w + 1) // 2) * h if cf == 2 else 2 * w * h)
        frames.append(d[at:at + 12 + size])
        at += 12 + size
    return frames, r.stderr


def read_yuv(path):
    """gvg --yuv / --ref-yuv frames: [(Y, U, V)] as arrays."""
    d = open(path, 'rb').read()
    out, at = [], 0
    while at + 12 <= len(d):
        w, h, f = struct.unpack('<3I', d[at:at + 12])
        cf = f >> 16
        cw = w if cf == 3 else (w + 1) // 2
        ch = h if cf in (2, 3) else (h + 1) // 2
        at += 12
        y = np.frombuffer(d, np.uint8, w * h, at).reshape(h, w)
        u = np.frombuffer(d, np.uint8, cw * ch, at + w * h).reshape(ch, cw)
        v = np.frombuffer(d, np.uint8, cw * ch, at + w * h + cw * ch).reshape(ch, cw)
        out.append((y, u, v))
        at += w * h + 2 * cw * ch
    return out


def windows(name, c, path, enc, recon):
    """Our frames against Windows' decoder's: True if they agree. Where Windows presents them as a plain decoder
    would (4:2:0, the picture at the frame's corner), gvg --compare checks every sample. Otherwise its frames are
    compared here: with a picture region offset inside the frame, Windows leaves out the horizontal offset (it
    shows the region from x 0), so its frames must be ours there; 4:2:2 and 4:4:4 it converts to NV12 itself,
    with a filter of its own (8 taps, bicubic-like), so their luma must be ours and their chroma that filter of
    ours: the filter that fits best (least squares, 8 taps down, and across for 4:4:4) must leave nothing but
    rounding (and clipping at 0 and 255)."""
    n = len(recon)
    pw, ph, px, py = enc.pic
    if c['pf'] == 0 and not px and not py:
        r = run(['--compare', path, '--ref', 'mf-sw', '--frames', str(n), '--keep-going'])
        last = [l for l in r.stderr.splitlines() if 'frames compared' in l]
        diff = [l for l in r.stderr.splitlines() if 'MISMATCH' in l or 'sizes differ' in l or 'stopped' in l]
        summary = last[-1].split('] ')[-1].split(';')[0] if last else (r.stderr.strip().splitlines() or ['?'])[-1]
        print('%-8s Windows: %s%s' % (name, summary, '' if not diff else '; ' + diff[0].split('] ')[-1]))
        return bool(last) and ' 0 differ' in last[-1] and ('%d frames compared' % n) in last[-1]
    mf = path + '.mf.yuv'
    r = run(['--compare', path, '--ref', 'mf-sw', '--ref-yuv', mf, '--frames', str(n)])
    if not os.path.exists(mf):
        print('%-8s Windows: no frames (%s)' % (name, (r.stderr.strip().splitlines() or ['?'])[-1]))
        return False
    theirs = read_yuv(mf)
    os.remove(mf)
    top = enc.geo.ph[0] - py - ph
    bad = 0
    fit_rows, fit_target = [], []
    for k, ((_, frame), (y, u, v)) in enumerate(zip(recon, theirs)):
        planes = [p[::-1] for p in frame]  # the right way up
        h, w = y.shape
        if not np.array_equal(planes[0][top:top + h, 0:w], y):
            bad += 1
            continue
        if c['pf'] == 0:
            ch, cw = u.shape
            if not (np.array_equal(planes[1][top // 2:top // 2 + ch, 0:cw], u) and
                    np.array_equal(planes[2][top // 2:top // 2 + ch, 0:cw], v)):
                bad += 1
        else:  # each of Windows' chroma samples against the 8 (x 8) of ours around it
            for ours, t in ((planes[1], u), (planes[2], v)):
                pad = np.pad(ours.astype(np.float64), 4, mode='edge')
                th, tw = t.shape
                ty, tx = 2 * np.arange(th)[:, None] + 4, (2 if c['pf'] == 3 else 1) * np.arange(tw)[None, :] + 4
                taps = [(dy, 0) for dy in range(-3, 5)] if c['pf'] == 2 else \
                    [(dy, dx) for dy in range(-3, 5) for dx in range(-3, 5)]
                fit_rows.append(np.stack([pad[ty + dy, tx + dx].ravel() for dy, dx in taps] + [np.ones(th * tw)], 1))
                fit_target.append(t.ravel().astype(np.float64))
    extra = ''
    if fit_rows:
        a, b = np.concatenate(fit_rows), np.concatenate(fit_target)
        wts = np.linalg.lstsq(a, b, rcond=None)[0]
        pred = a @ wts
        clipped = ((b == 255) & (pred > 255)) | ((b == 0) & (pred < 0))
        off = (np.abs(pred - b) > 1.5) & ~clipped
        extra = ', chroma a filter of ours to within %.2f%s' % (
            np.abs(pred - b)[~off & ~clipped].max(), '' if not off.any() else ' but %d samples further off' % off.sum())
        bad += int(off.any())
    what = 'samples' if c['pf'] == 0 else 'luma'
    print('%-8s Windows: %d of %d frames with our %s%s%s' % (name, len(theirs) - bad, n, what,
                                                            ' (its picture from x 0, not %d)' % px if px else '', extra))
    return not bad and len(theirs) == n


def main():
    folder = sys.argv[1]
    os.makedirs(folder, exist_ok=True)
    mf = '--mf' in sys.argv
    only = None
    if '--only' in sys.argv:
        only = sys.argv[sys.argv.index('--only') + 1].split(',')
    bad = 0
    for name, c in CLIPS.items():
        if only and name not in only:
            continue
        path, enc, recon = make(name, c, folder)
        want = [expected_yuv(enc, f) for _, f in recon]
        got, log = ours(path, len(want) + 3)
        if got is None or 'GVG Theora' not in log:
            print('%-8s not decoded by ours: %s' % (name, (log.strip().splitlines() or [''])[-1]))
            bad += 1
            continue
        same = sum(1 for a, b in zip(got, want) if a == b)
        first = next((i for i, (a, b) in enumerate(zip(got, want)) if a != b), None)
        ok = same == len(want) and len(got) == len(want)
        print('%-8s %d of %d frames as the encoder made them%s%s' % (
            name, same, len(want), '' if len(got) == len(want) else ' (%d decoded)' % len(got),
            '' if first is None else ', first wrong: %d' % first))
        bad += not ok
        # a seek to the middle: every frame from there on, decoded from the key frame before it
        fps = c.get('fps', (30, 1))
        mid = c['frames'] // 2
        rest = [want[k] for k, (i, _) in enumerate(recon) if i >= mid]
        got2, _ = ours(path, len(rest), start=mid * fps[1] / fps[0] + 0.0001)
        k = next((i for i, (a, b) in enumerate(zip(got2 or [], rest)) if a != b), None)
        if not got2 or k is not None or len(got2) != len(rest):
            print('%-8s seek to frame %d: %s' % (name, mid, 'nothing decoded' if not got2 else
                                                 '%d frames, not %d' % (len(got2), len(rest)) if k is None else
                                                 'its frame %d wrong' % k))
            bad += 1
        if mf and c.get('mf', True):
            bad += not windows(name, c, path, enc, recon)
    print('all good' if not bad else '%d problems' % bad)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
