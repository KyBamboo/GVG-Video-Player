# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Real Microsoft MPEG-4 v1, v2 and v3 files (build/samples/msmpeg4, downloaded from FFmpeg's public sample site):
each file's frames, read here (AVI chunks; ASF through tools/wmvprobe/asfread.py), decoded by GVG's decoder
(build/wmv8test.dll) and by Windows' (wmvoracle.dll, every sample a clean point), picture by picture.

    py -3.11 real_files.py [frames]

Fed the same frames, the two must agree; the only known exception is msmpeg4-bug.avi's frame 80, a damaged frame
(FFmpeg's decoder errs on it too) after which Windows repeats the picture before while ours keeps the 102
macroblocks it could read, so the pictures differ until the next key frame. (Windows' own playback of these files can
differ in what it shows when: it leaves out the first picture of some old ASF files and repeats pictures to fill
gaps in the timestamps; the pictures themselves are the same.)"""
import ctypes, os, struct, sys
import numpy as np
import m2lib as M2

ROOT = os.path.dirname(os.path.dirname(M2.HERE))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'wmvprobe'))
import asfread  # noqa: E402

DLL = ctypes.CDLL(os.path.join(ROOT, 'build', 'wmv8test.dll'))
DLL.w8_decode.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p,
                          ctypes.POINTER(ctypes.c_int32), ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t,
                          ctypes.POINTER(ctypes.c_int32)]
TAG = {'MPG4': 'MPG4', 'MP41': 'MPG4', 'DIV1': 'MPG4', 'MP42': 'MP42', 'DIV2': 'MP42'}  # the rest: MP43


def avi_units(path):
    """(frames, width, height, fourcc) of an AVI's first video stream (empty chunks left out)."""
    d = open(path, 'rb').read()
    info, units = {}, []

    def walk(at, end):
        while at + 8 <= end:
            cid, size = d[at:at + 4], struct.unpack('<I', d[at + 4:at + 8])[0]
            if cid in (b'RIFF', b'LIST'):
                walk(at + 12, min(end, at + 8 + size))
            elif cid == b'strf' and 'fourcc' not in info and size >= 40:
                info['w'], info['h'] = struct.unpack('<ii', d[at + 12:at + 20])
                info['fourcc'] = d[at + 24:at + 28].decode('latin1').upper()
            elif cid[:2] == b'00' and cid[2:] in (b'dc', b'db') and size:
                units.append(d[at + 8:at + 8 + size])
            at += 8 + size + (size & 1)
    walk(0, len(d))
    return units, info['w'], abs(info['h']), info['fourcc']


def ours(units, w, h, tag):
    fourcc = int.from_bytes(tag.encode(), 'little')
    sizes = (ctypes.c_int32 * len(units))(*[len(u) for u in units])
    fs = w * h + 2 * ((w + 1) // 2) * ((h + 1) // 2)
    cap = fs * (len(units) + 1)
    out = np.zeros(cap, np.uint8)
    info = (ctypes.c_int32 * 2)()
    r = DLL.w8_decode(fourcc, w, h, b'', 0, b''.join(units), sizes, len(units), out.ctypes.data_as(ctypes.c_void_p), cap,
                      info)
    cw, ch = (w + 1) // 2, (h + 1) // 2
    return [(out[i * fs:i * fs + w * h].reshape(h, w), out[i * fs + w * h:i * fs + w * h + cw * ch].reshape(ch, cw),
             out[i * fs + w * h + cw * ch:(i + 1) * fs].reshape(ch, cw)) for i in range(max(r, 0))]


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 300
    folder = os.path.join(ROOT, 'build', 'samples', 'msmpeg4')
    names = sorted(os.listdir(folder)) if os.path.isdir(folder) else []
    bad = 0
    for name in names:
        path = os.path.join(folder, name)
        if name.lower().endswith('.avi'):
            units, w, h, fourcc = avi_units(path)
        elif name.lower().endswith(('.asf', '.wmv')):
            units, info = asfread.read(path)
            units, w, h, fourcc = [u[0] for u in units], info['width'], info['height'], info['fourcc'].upper()
        else:
            continue
        units = units[:n]
        tag = TAG.get(fourcc, 'MP43')
        mine = ours(units, w, h, tag)
        theirs, _, _ = M2.decode(units, w, h, tag)
        k = min(len(mine), len(theirs))
        same = [all(np.array_equal(a[i], b[i]) for i in range(3)) for a, b in zip(mine[:k], theirs[:k])]
        first = same.index(False) if False in same else None
        known = name == 'v3_msmpeg4_bug.avi' and first == 80
        ok = len(mine) == len(theirs) and (first is None or known)
        bad += not ok
        print('%-26s %s %4dx%-4d %4d frames: %s' % (name, tag, w, h, len(units), 'all the same as Windows' if first is None
              and len(mine) == len(theirs) else '%d of %d the same, first different %s%s' % (
                  sum(same), k, first, ' (the known damaged frame)' if known else '')))
    print('no files in %s' % folder if not names else 'all as expected' if not bad else '%d files NOT' % bad)
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
