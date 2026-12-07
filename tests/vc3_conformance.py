# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""VC-3 decoding (src/vc3.c) against SMPTE RP 2019-2's conformance streams and the SMPTE reference decoder's output.

RP 2019-2 7.2 tests a decoder in two parts: the coefficients going into its inverse DCT must be the reference
decoder's (its -D diagnostic output) exactly, and its samples may differ from the reference decoder's (which does the
inverse DCT in doubles) by no more than 1 at the stream's own depth. Both are checked here, the samples also at the
reference's 12 bits (how many match exactly, and the largest difference).

    py -3.11 tests/vc3_conformance.py [STREAMS] [--ref FOLDER] [--only TEXT] [--threads N]

STREAMS: the .cmp files (build/samples/vc3conf/rp2019-2a-2026-11); --ref: the reference decoder's outputs, NAME.raw
and NAME.dct for each NAME.cmp (build/vc3ref/out, made by building RP 2019-2's decoder as it says, without reading
it, and running vc3testdecoder -i NAME.cmp -o NAME.raw -D NAME.dct). Needs build/vc3test.dll (build.bat builds it)
and numpy."""
import argparse
import ctypes
import os
import sys

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ap = argparse.ArgumentParser()
ap.add_argument('streams', nargs='?', default=os.path.join(ROOT, 'build', 'samples', 'vc3conf', 'rp2019-2a-2026-11'))
ap.add_argument('--ref', default=os.path.join(ROOT, 'build', 'vc3ref', 'out'))
ap.add_argument('--dll', default=os.path.join(ROOT, 'build', 'vc3test.dll'))
ap.add_argument('--only', default='')
ap.add_argument('--threads', type=int, default=0, help='threads to decode rows on (0: one per processor)')
args = ap.parse_args()

dll = ctypes.CDLL(args.dll)
dll.vc3t_info.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_int)]
dll.vc3t_decode.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int] + [ctypes.c_void_p] * 6
dll.vc3t_threads(args.threads)
FIELDS = ('cid hvn width height mb_width mb_rows chroma bits rgb alpha rle_alpha interlaced fields clv par_num '
          'par_den second').split()


def info(data):
    v = (ctypes.c_int * 32)()
    if not dll.vc3t_info(data, len(data), v):
        return None
    return dict(zip(FIELDS, v[:len(FIELDS)]))


def decode(data, inf, depth, want_dct):
    W = inf['mb_width'] * 16
    H = inf['mb_rows'] * 16 * (2 if inf['fields'] else 1)
    cw = W if inf['chroma'] == 3 else W // 2
    ch = H // 2 if inf['chroma'] == 1 else H
    planes = [np.zeros((H, W), np.uint16), np.zeros((ch, cw), np.uint16), np.zeros((ch, cw), np.uint16),
              np.zeros((H, W), np.uint16) if inf['alpha'] else None]
    strides = (ctypes.c_int * 4)(W, cw, cw, W)
    per = {1: 6, 2: 8, 3: 12}[inf['chroma']] + (4 if inf['alpha'] and not inf['rle_alpha'] else 0)
    units = 2 if inf['fields'] else 1
    dct = np.zeros(inf['mb_width'] * inf['mb_rows'] * units * per * 64, np.int16) if want_dct else None
    ptr = lambda a: a.ctypes.data if a is not None else None
    r = dll.vc3t_decode(data, len(data), depth, *[ptr(p) for p in planes], ctypes.addressof(strides), ptr(dct))
    return r, planes, dct


def reference_planes(raw, inf):
    """The reference decoder's output (RP 2019-2 6.3.2) as planes: 4:2:2 interleaved Cb Y (A) Cr Y (A); 4:2:0
    planar Y Cb Cr (A); 4:4:4 interleaved Cb Y Cr (A), RGB B G R (A); 16-bit samples, MSB-aligned."""
    w, h, c, a = inf['width'], inf['height'], inf['chroma'], inf['alpha']
    if c == 2:
        w += w & 1
        n = 6 if a else 4
        s = raw.reshape(h, w // 2, n)
        y = np.empty((h, w), raw.dtype)
        y[:, 0::2] = s[:, :, 1]
        y[:, 1::2] = s[:, :, 4 if a else 3]
        cb, cr = s[:, :, 0], s[:, :, 3 if a else 2]
        al = None
        if a:
            al = np.empty((h, w), raw.dtype)
            al[:, 0::2] = s[:, :, 2]
            al[:, 1::2] = s[:, :, 5]
        return [y, cb, cr, al]
    if c == 1:
        w += w & 1
        h += h & 1
        y = raw[:w * h].reshape(h, w)
        o = w * h
        cb = raw[o:o + w * h // 4].reshape(h // 2, w // 2)
        o += w * h // 4
        cr = raw[o:o + w * h // 4].reshape(h // 2, w // 2)
        o += w * h // 4
        al = raw[o:o + w * h].reshape(h, w) if a else None
        return [y, cb, cr, al]
    s = raw.reshape(h, w, 4 if a else 3)
    if inf['rgb']:  # B G R (A): ours are R G B
        return [s[:, :, 2], s[:, :, 1], s[:, :, 0], s[:, :, 3] if a else None]
    return [s[:, :, 1], s[:, :, 0], s[:, :, 2], s[:, :, 3] if a else None]


names = sorted(f for f in os.listdir(args.streams) if f.endswith('.cmp') and args.only in f)
fails = 0
for name in names:
    base = name[:-4]
    data = open(os.path.join(args.streams, name), 'rb').read()
    inf = info(data)
    if not inf:
        print('FAIL %s: not read as VC-3' % base)
        fails += 1
        continue
    r12, ours12, dct = decode(data, inf, 12, True)
    notes = []
    ok = r12 == 0
    if r12:
        notes.append('%d rows damaged' % r12)
    dpath = os.path.join(args.ref, base + '.dct')
    if os.path.exists(dpath):
        ref = np.fromfile(dpath, '<i2')
        if ref.size != dct.size:
            notes.append('coefficients: %d values, the reference %d' % (dct.size, ref.size))
            ok = False
        else:
            bad = np.nonzero(ref != dct)[0]
            if bad.size:
                i = bad[0]
                per = dct.size // 64 // (inf['mb_width'] * inf['mb_rows'] * (2 if inf['fields'] else 1))
                notes.append('coefficients: %d differ, first block %d (macroblock %d, block %d) [%d] ours %d ref %d' % (
                    bad.size, i // 64, i // 64 // per, i // 64 % per, i % 64, dct[i], ref[i]))
                ok = False
            else:
                notes.append('coefficients exact')
    else:
        notes.append('no reference coefficients')
    rpath = os.path.join(args.ref, base + '.raw')
    if os.path.exists(rpath):
        ref16 = np.fromfile(rpath, '<u2')
        refp = reference_planes(ref16, inf)
        depth = inf['bits']
        _, oursd, _ = decode(data, inf, depth, False)
        worst, exact, total, worst_d = 0, 0, 0, 0
        for k in range(4):
            if refp[k] is None:
                continue
            # the picture's own samples (the reference's 4:2:2 and 4:2:0 rows and lines are made even)
            rw, rh = inf['width'], inf['height']
            if k in (1, 2) and inf['chroma'] < 3:
                rw = (rw + 1) // 2
                rh = (rh + 1) // 2 if inf['chroma'] == 1 else rh
            refp[k] = refp[k][:rh, :rw]
            o12 = ours12[k][:rh, :rw].astype(np.int32)
            r12v = np.minimum((refp[k].astype(np.int32) + 8) >> 4, 4095)
            d = np.abs(o12 - r12v)
            worst = max(worst, int(d.max()))
            exact += int(np.count_nonzero(d == 0))
            total += d.size
            sh = 16 - depth
            rd = np.minimum((refp[k].astype(np.int32) + (1 << (sh - 1))) >> sh, (1 << depth) - 1)
            dd = np.abs(oursd[k][:rh, :rw].astype(np.int32) - rd)
            worst_d = max(worst_d, int(dd.max()))
        notes.append('samples: at %d bits within %d, at 12 bits %.4f%% exact, within %d' % (
            depth, worst_d, 100.0 * exact / total, worst))
        if worst_d > 1:
            ok = False
    else:
        notes.append('no reference samples')
    print('%s %s: %dx%d %s %d-bit%s%s; %s' % (
        'ok  ' if ok else 'FAIL', base, inf['width'], inf['height'],
        {1: '4:2:0', 2: '4:2:2', 3: 'RGB' if inf['rgb'] else '4:4:4'}[inf['chroma']], inf['bits'],
        ' alpha' + (' (lossless)' if inf['rle_alpha'] else '') if inf['alpha'] else '',
        ' fields' if inf['fields'] else ' interlaced' if inf['interlaced'] else '', '; '.join(notes)))
    fails += not ok
print('%d of %d passed' % (len(names) - fails, len(names)))
sys.exit(1 if fails else 0)
