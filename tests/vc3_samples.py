# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""VC-3 in real files (MXF, QuickTime, raw) against the SMPTE reference decoder, and through the player.

For each file in SAMPLES, a few frames are cut out where their coding units' headers are found (a coding unit's
size: its header's CUS, else its compression ID's (HD), else Formula 9.1's for its raster (HR), else up to the next
header) and written to OUT as NAME_fK.cmp; the reference decoder (RP 2019-2's, built as it says:
build/vc3ref/vc3testdecoder.exe) decodes each to NAME_fK.raw and .dct beside it, and tests/vc3_conformance.py checks
ours against them. Some writers put another raster in an HD profile header than its compression ID's (9.3.5 says
it's the ID's: a 1260 file saying 1920 samples a line, a 1242 file saying 1080 lines a field), which the reference
decoder refuses and ours takes as the ID's: the reference decodes a copy with the header put right. It also refuses
frames whose CRC doesn't match (ours doesn't look), which then have no reference. Then gvg --compare --software --yuv
plays each file through the player's own demuxer and backend (media_vc3.c), whose first frames must be the same
frames decoded the same way (vc3test.dll), sample for sample (frames of another kind than the first, which the player
skips, left out).

    py -3.11 tests/vc3_samples.py [SAMPLES] [--out FOLDER] [--frames N]

Needs build/gvg.exe, build/vc3test.dll and numpy."""
import argparse
import ctypes
import os
import re
import struct
import subprocess
import sys

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ap = argparse.ArgumentParser()
ap.add_argument('samples', nargs='?', default=os.path.join(ROOT, 'build', 'samples', 'vc3'))
ap.add_argument('--out', default=os.path.join(ROOT, 'build', 'vc3ref', 'real'))
ap.add_argument('--refdec', default=os.path.join(ROOT, 'build', 'vc3ref', 'vc3testdecoder.exe'))
ap.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
ap.add_argument('--dll', default=os.path.join(ROOT, 'build', 'vc3test.dll'))
ap.add_argument('--frames', type=int, default=3, help='frames from the start of each file')
ap.add_argument('--only', default='')
args = ap.parse_args()

# HD profile (table C.1): coding unit size, samples per line, active lines of a unit; HR profile (table C.2): C0
UNIT = {1235: 917504, 1237: 606208, 1238: 917504, 1241: 458752, 1242: 303104, 1243: 458752, 1244: 303104,
        1250: 458752, 1251: 458752, 1252: 303104, 1253: 188416, 1256: 1835008, 1258: 212992, 1259: 417792,
        1260: 417792, 1270: 0, 1271: 0, 1272: 0, 1273: 0, 1274: 0, 1300: 0, 1301: 0}
RASTER = {1235: (1920, 1080), 1237: (1920, 1080), 1238: (1920, 1080), 1241: (1920, 540), 1242: (1920, 540),
          1243: (1920, 540), 1244: (1440, 540), 1250: (1280, 720), 1251: (1280, 720), 1252: (1280, 720),
          1253: (1920, 1080), 1256: (1920, 1080), 1258: (960, 720), 1259: (1440, 1080), 1260: (1440, 1080)}
C0 = {1270: 1835008, 1271: 917504, 1272: 917504, 1273: 606208, 1274: 188416, 1300: 917504, 1301: 606208}


def unit_size(h, cid):
    """A coding unit's size from its header, or 0 (VBR before header version 5)"""
    hs = struct.unpack_from('>I', h, 0)[0]
    cus = struct.unpack_from('>I', h, 8)[0] if h[4] >= 5 else 0
    alpha = h[7] & 1
    if cus > hs:
        return cus
    if UNIT[cid]:
        return UNIT[cid] // 2 * 3 if alpha else UNIT[cid]
    if h[5] & 0x10 or (alpha and cid == 1270 and h[7] & 2):
        return 0
    alpf, spl = struct.unpack_from('>HH', h, 0x18)
    s = C0[cid] * ((spl + 15) // 16) * ((alpf + 15) // 16) * (3 if alpha else 2) // (2 * 8160)
    s = s + 4096 - s % 4096 if s % 4096 >= 2048 else s - s % 4096
    return max(s, 8192)


def fixed(frame):
    """The frame with each coding unit's HD raster put right (SPL, ALPF, NAL), or None if it was"""
    b, p, changed = bytearray(frame), 0, False
    while p + 0x30 <= len(b):
        hs = struct.unpack_from('>I', b, p)[0]
        cid = struct.unpack_from('>I', b, p + 0x28)[0]
        if hs < 0x280 or cid not in UNIT:
            break
        if cid in RASTER and struct.unpack_from('>HH', b, p + 0x18) != RASTER[cid][::-1]:
            struct.pack_into('>HH', b, p + 0x18, RASTER[cid][1], RASTER[cid][0])
            struct.pack_into('>H', b, p + 0x1d, RASTER[cid][1])
            changed = True
        n = unit_size(bytes(b[p:p + hs]), cid)
        if not n:
            break
        p += n
    return bytes(b) if changed else None


def units(data):
    """Each coding unit in the file: (offset, size, FFC)"""
    found = []
    for m in re.finditer(rb'\x00\x00[\x02-\x1f][\x00-\xff][\x01-\x05]', data):
        p = m.start()
        hs = struct.unpack_from('>I', data, p)[0]
        if hs < 0x280 or p + hs > len(data):
            continue
        cid = struct.unpack_from('>I', data, p + 0x28)[0]
        if cid not in UNIT or not data[p + 5] & 3:
            continue
        if found and p < found[-1][0] + found[-1][1]:
            continue  # inside the one before
        found.append([p, unit_size(data[p:p + hs], cid), data[p + 5] & 3])
    for i, u in enumerate(found):  # no size said: up to the next one; cut short where the file ends
        u.append(u[1] and u[0] + u[1] > len(data))
        if not u[1] or u[3]:
            u[1] = (found[i + 1][0] if i + 1 < len(found) else len(data)) - u[0]
    return found


def frames(data):
    """Each frame's bytes: a coding unit, or two fields' (FFC 2's then 3's, or 3's then 2's where the first
    field-coded unit is FFC 3, as one writer labels its top fields), as the player's raw reader pairs them; a frame
    the file cuts short is left out"""
    us, out, i = units(data), [], 0
    opener = next((u[2] for u in us if u[2] in (2, 3)), 0)
    while i < len(us):
        p, n, ffc, cut = us[i]
        if ffc == opener and i + 1 < len(us) and us[i + 1][2] == 5 - opener:
            q, m, _, cut2 = us[i + 1]
            if not cut and not cut2:
                out.append(data[p:p + n] + data[q:q + m])
            i += 2
            continue
        if (ffc == opener or ffc < 2) and not cut:
            out.append(data[p:p + n])
        i += 1
    return out


dll = ctypes.CDLL(args.dll)
dll.vc3t_info.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_int)]
dll.vc3t_decode.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int] + [ctypes.c_void_p] * 6
FIELDS = ('cid hvn width height mb_width mb_rows chroma bits rgb alpha rle_alpha interlaced fields clv par_num '
          'par_den second').split()


def info(data):
    v = (ctypes.c_int * 32)()
    return dict(zip(FIELDS, v[:len(FIELDS)])) if dll.vc3t_info(data, len(data), v) else None


def decode(data, inf):
    W = inf['mb_width'] * 16
    H = inf['mb_rows'] * 16 * (2 if inf['fields'] else 1)
    cw = W if inf['chroma'] == 3 else W // 2
    ch = H // 2 if inf['chroma'] == 1 else H
    planes = [np.zeros((H, W), np.uint16), np.zeros((ch, cw), np.uint16), np.zeros((ch, cw), np.uint16)]
    strides = (ctypes.c_int * 4)(W, cw, cw, W)
    r = dll.vc3t_decode(data, len(data), inf['bits'], *[p.ctypes.data for p in planes], None,
                        ctypes.addressof(strides), None)
    return r, planes


os.makedirs(args.out, exist_ok=True)
names = sorted(f for f in os.listdir(args.samples) if args.only in f)
fails = 0
cut = {}
for name in names:
    data = open(os.path.join(args.samples, name), 'rb').read()
    fr = frames(data)
    if not fr:
        print('FAIL %s: no VC-3 frames found' % name)
        fails += 1
        continue
    base = re.sub(r'[^A-Za-z0-9_]+', '_', os.path.splitext(name)[0])
    pick = list(range(min(args.frames, len(fr))))
    if len(fr) - 1 not in pick:
        pick.append(len(fr) - 1)
    cut[name] = (base, fr, pick)
    for k in pick:
        cmp = os.path.join(args.out, '%s_f%d.cmp' % (base, k))
        if not os.path.exists(cmp):
            open(cmp, 'wb').write(fr[k])
        raw = cmp[:-4] + '.raw'
        if not os.path.exists(raw) and os.path.exists(args.refdec):
            fix = fixed(fr[k])
            src = cmp
            if fix:
                src = cmp[:-4] + '.fixed'
                open(src, 'wb').write(fix)
            r = subprocess.run([args.refdec, '-i', src, '-o', raw, '-D', cmp[:-4] + '.dct'], capture_output=True,
                               text=True, errors='replace', timeout=600)
            why = [l.strip() for l in (r.stdout + r.stderr).splitlines() if l.startswith('ERROR')]
            if why:
                print('  the reference decoder on %s: %s' % (os.path.basename(src), why[0]))
            if fix:
                os.remove(src)
    inf = info(fr[0])
    print('%s: %d frames, compression ID %d, %dx%d' % (name, len(fr), inf['cid'], inf['width'], inf['height']))

print('--- against the reference decoder')
r = subprocess.run([sys.executable, os.path.join(ROOT, 'tests', 'vc3_conformance.py'), args.out, '--ref', args.out,
                    '--dll', args.dll])
fails += r.returncode != 0

print('--- through the player (gvg --compare --software --yuv)')
tmp = os.path.join(args.out, 'player.yuv')
for name, (base, fr, pick) in cut.items():
    inf = info(fr[0])
    kind = lambda i: tuple(i[k] for k in ('width', 'height', 'chroma', 'bits', 'rgb', 'fields'))
    want = [f for f in fr[:args.frames] if kind(info(f)) == kind(inf)]  # (the player skips frames of another kind)
    n = len(want)
    if os.path.exists(tmp):
        os.remove(tmp)
    p = subprocess.run([args.gvg, '--compare', os.path.join(args.samples, name), '--software', '--yuv', tmp,
                        '--frames', str(args.frames)], capture_output=True, text=True, timeout=600)
    got = open(tmp, 'rb').read() if os.path.exists(tmp) else b''
    notes, ok, at = [], True, 0
    for k in range(n):
        if at + 12 > len(got):
            notes.append('only %d frames out' % k)
            ok = False
            break
        w, h, kind = struct.unpack_from('<III', got, at)
        bps, chroma = kind & 0xFFFF, kind >> 16
        r, ours = decode(want[k], inf)
        cw = w if (chroma == 3 or (chroma == 0 and inf['chroma'] == 3)) else (w + 1) // 2
        at += 12
        if chroma:  # the decoder's own planes (4:2:2, 4:4:4; RGB's as G, B, R)
            order = (1, 2, 0) if inf['rgb'] else (0, 1, 2)
            planes = []
            for c in range(3):
                pw = w if c == 0 else cw
                a = np.frombuffer(got, '<u2' if bps == 2 else 'u1', pw * h, at).reshape(h, pw)
                at += pw * h * bps
                planes.append(a)
            diff = max(int(np.abs(planes[c].astype(np.int32) - ours[order[c]][:h, :planes[c].shape[1]]).max())
                       for c in range(3))
        else:  # NV12 or P010 as shown (4:2:0)
            ch = (h + 1) // 2
            a = np.frombuffer(got, '<u2' if bps == 2 else 'u1', w * h, at).reshape(h, w)
            at += w * h * bps + 2 * cw * ch * bps
            diff = int(np.abs(a.astype(np.int32) - ours[0][:h, :w]).max())
        if (w, h) != (inf['width'], inf['height']):
            notes.append('frame %d %dx%d' % (k, w, h))
            ok = False
        if diff or r:
            notes.append('frame %d differs by %d (%d rows damaged)' % (k, diff, r))
            ok = False
    if ok and at < len(got):
        notes.append('more frames out than %d' % n)
        ok = False
    damaged = [l for l in p.stderr.splitlines() + p.stdout.splitlines() if 'vc3:' in l and 'damage' in l]
    if damaged:
        notes.append(damaged[0].strip())
        ok = False
    print('%s %s: %d frames %s' % ('ok  ' if ok else 'FAIL', name, n, '; '.join(notes) if notes else 'as decoded'))
    fails += not ok
print('%s' % ('all passed' if not fails else '%d failed' % fails))
sys.exit(1 if fails else 0)
