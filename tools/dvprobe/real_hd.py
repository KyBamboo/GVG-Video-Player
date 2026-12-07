# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Real DVCPRO50 and DVCPRO HD files (build/samples/dv and its 720p folder, from FFmpeg's public sample site): those
real_files.py leaves out, their frames two or four DIF channels. Windows has no decoder for either, so there's no
reference here: what this checks is that every frame reads cleanly and the player shows what the decoder makes.

    py -3.11 real_hd.py [--only NAME]

Each file's frames (QuickTime's from its video track's sample table, others' found in their bytes: channel 0's
header block, sequence 0, its size what dt_info makes of it) go through GVG's decoder (build/dvtest.dll,
dt_decode_picture), every picture: none may have a segment in trouble. Then the player (gvg --compare --software
--yuv) plays the file, MXF too (src/mxf.c): its pictures must be ours in order, all of them (720p's two a frame),
chroma as media_dv.c puts 4:2:2 in NV12 (the two lines of the same field averaged, 1080i's and 625/50's; 720p's two
lines in a row)."""
import ctypes, os, subprocess, sys
import numpy as np
import dvlib as D, real_files as R
from c_check import DLL

DLL.dt_info.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_void_p]
DLL.dt_decode_picture.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_void_p]
FOLDER = R.FOLDER
NAMES = ['dvcpro50.avi', 'dvcpro50_aurora.avi', 'DVCPRO50_PCM_24BE.mov', 'DVCPROHD_1080i50.mov',
         os.path.join('720p', '720p60_DVCProHD_problem.mxf')]


def info(frame):
    """dt_info's eight numbers (width, height, chroma_w, chroma_h, channels, hd, pictures, top_first) or None."""
    out = (ctypes.c_int32 * 8)()
    if DLL.dt_info(frame, len(frame), out) < 0:
        return None
    return list(out)


def frame_size(frame, inf):
    return inf[4] * (12 if frame[3] >> 7 else 10) * 12000


def find_frames(d):
    """The DIF frames in a file's bytes: wherever channel 0's sequence 0 starts (a header block, then subcode
    blocks 0 and 1, VAUX 0-2), the frame as long as its channels make it."""
    a = np.frombuffer(d, np.uint8)
    n = len(a) - 480
    if n <= 0:
        return []
    ok = (a[:n] >> 5 == 0) & (a[1:n + 1] >> 4 == 0) & ((a[1:n + 1] >> 3) & 1 == 0) & (a[2:n + 2] == 0)
    for b, (sec, dbn) in enumerate([(1, 0), (1, 1), (2, 0), (2, 1), (2, 2)], 1):
        at = 80 * b
        ok &= (a[at:at + n] >> 5 == sec) & (a[at + 1:at + n + 1] >> 4 == 0) & (a[at + 2:at + n + 2] == dbn)
    out, last = [], -1
    for p in np.nonzero(ok)[0]:
        p = int(p)
        if p < last:
            continue
        inf = info(d[p:p + 576000])
        if inf is None:
            continue
        size = frame_size(d[p:], inf)
        if p + size <= len(d):
            out.append(d[p:p + size])
            last = p + size
    return out


def decode(frame, inf, picture):
    """One picture: (y, cb, cr) in the format's sampling, and its segments in trouble."""
    w, h, cw, ch = inf[:4]
    y = np.zeros((h, w), np.uint8)
    cb = np.zeros((ch, cw), np.uint8)
    cr = np.zeros((ch, cw), np.uint8)
    r = DLL.dt_decode_picture(frame, len(frame), picture, y.ctypes.data_as(ctypes.c_void_p),
                              cb.ctypes.data_as(ctypes.c_void_p), cr.ctypes.data_as(ctypes.c_void_p))
    return (y, cb, cr), r


def nv12_chroma(c, fields):
    """A 4:2:2 plane as media_dv.c's chroma_out puts it: row r from lines a and b, rounded up."""
    h = c.shape[0]
    r = np.arange(h // 2)
    a = (r >> 1) * 4 + (r & 1) if fields else 2 * r
    b = a + (2 if fields else 1)
    b = np.where(b < h, b, a)
    return ((c[a].astype(int) + c[b].astype(int) + 1) >> 1).astype(np.uint8)


def yuv_frames(path):
    """The player's --yuv file a picture at a time (width, height, then I420 planes)."""
    with open(path, 'rb') as f:
        while True:
            head = f.read(12)
            if len(head) < 12:
                return
            w, h, _ = np.frombuffer(head, '<u4')
            w, h = int(w), int(h)
            cw, ch = (w + 1) // 2, (h + 1) // 2
            body = f.read(w * h + 2 * cw * ch)
            if len(body) < w * h + 2 * cw * ch:
                return
            y = np.frombuffer(body, np.uint8, w * h).reshape(h, w)
            u = np.frombuffer(body, np.uint8, cw * ch, w * h).reshape(ch, cw)
            v = np.frombuffer(body, np.uint8, cw * ch, w * h + cw * ch).reshape(ch, cw)
            yield y, u, v


def check(name):
    path = os.path.join(FOLDER, name)
    if not os.path.isfile(path):
        print('%-40s missing' % name)
        return None
    d = open(path, 'rb').read()
    frames = R.mov_video(d) if name.lower().endswith('.mov') else find_frames(d)
    del d
    if not frames:
        print('%-40s no DIF frames found' % name)
        return False
    inf = info(frames[0])
    kind = ('DVCPRO HD %d' % inf[5] if inf[5] else 'DVCPRO50') + ' %dx%d, %d channels, %d picture%s a frame' % (
        inf[0], inf[1], inf[4], inf[6], 's' if inf[6] > 1 else '')
    play = path
    out = os.path.join(D.ROOT, 'build', os.path.basename(name) + '.yuv')
    if os.path.exists(out):
        os.remove(out)
    pictures = len(frames) * inf[6]
    r = subprocess.run([R.GVG, '--compare', play, '--software', '--yuv', out, '--frames', str(pictures + 5)],
                       capture_output=True, text=True, errors='replace', timeout=1800)
    said = [ln.split('] ', 1)[-1] for ln in r.stderr.splitlines() if 'dv: ' in ln and ' fps' in ln][:1]
    trouble = unread = same = played = 0
    fields = inf[5] != 720
    got = yuv_frames(out) if os.path.exists(out) else iter(())
    for fr in frames:
        fi = info(fr)
        if fi is None or fi[:7] != inf[:7]:
            unread += 1
            continue
        for p in range(fi[6]):
            (y, cb, cr), bad = decode(fr, fi, p)
            trouble += bad != 0
            g = next(got, None)
            if g is None:
                continue
            played += 1
            gy, gu, gv = g
            same += (gy.shape == y.shape and np.array_equal(gy, y) and np.array_equal(gu, nv12_chroma(cb, fields))
                     and np.array_equal(gv, nv12_chroma(cr, fields)))
    played += sum(1 for _ in got)
    if os.path.exists(out):
        os.remove(out)
    good = not trouble and not unread and played == pictures and same == pictures
    print('%-40s %d frames, %s; %d pictures with segments in trouble%s' % (
        os.path.basename(name), len(frames), kind, trouble, ', %d frames unreadable or of another kind' % unread
        if unread else ''))
    print('%-40s the player %d pictures, %d of %d the same as ours%s' % ('', played, same, pictures,
                                                                          '' if good else '  <-- look'))
    print('%-40s %s' % ('', said[0] if said else 'no dv: line (%s)' % ((r.stderr.strip().splitlines() or ['?'])[-1])))
    return good


def main():
    only = sys.argv[sys.argv.index('--only') + 1] if '--only' in sys.argv else None
    fails = sum(check(n) is False for n in NAMES if not only or os.path.basename(n) == only)
    print('all files as they should be' if not fails else '%d files to look at' % fails)
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
