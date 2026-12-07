# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""A real .wmv file through both decoders: its video track's access units, Windows' decoder against GVG's, and with --seek a
start from each later key frame against the same frames from a start at the beginning.

  python check_file.py FILE [--seek]
"""
import sys
import numpy as np
import asfread as A, wmvlib as W, compare_frames as C

def tag_of(info):
    return 'WVC1' if info['fourcc'] in ('WVC1', 'WMVA') else info['fourcc']

def main():
    path = sys.argv[1]
    units, info = A.read(path)
    tag, w, h, priv = tag_of(info), info['width'], info['height'], info['config']
    data = [u[0] for u in units]
    print(info['fourcc'], '%dx%d' % (w, h), 'private', priv.hex(), len(units), 'units, keys at', [i for i, u in enumerate(units) if u[2]][:10])
    a, _, fails, _ = W.decode(tag, w, h, priv, data)
    b, damaged = C.ours(tag, w, h, priv, data)
    same = [all(np.array_equal(a[i][c], b[i][c]) for c in range(3)) for i in range(min(len(a), len(b)))]
    print('Windows %d frames (failures %d), GVG %d (damaged %d), identical %d' % (len(a), fails, len(b), damaged, sum(same)))
    if False in same:
        f = same.index(False)
        ms = C.diff_mbs(a[f], b[f], w, h)
        print('first bad frame %d: %d macroblocks, %d luma, %d chroma, max %d, e.g. %s' % (f, len(ms), sum(m[2] for m in ms), sum(m[3] for m in ms), max(m[4] for m in ms), [tuple(int(v) for v in m[:2]) for m in ms[:4]]))
    if '--seek' in sys.argv:
        for k in [i for i, u in enumerate(units) if u[2]][1:]:
            s, _ = C.ours(tag, w, h, priv, data[k:])
            found = next((j for j in range(len(b)) if all(np.array_equal(b[j][c], s[0][c]) for c in range(3))), None)
            run = 0
            if found is not None:
                while run < len(s) and found + run < len(b) and all(np.array_equal(b[found + run][c], s[run][c]) for c in range(3)):
                    run += 1
            print('from key frame at unit %d: %d frames; the first is frame %s of the whole; %d in a row from there' % (k, len(s), found, run))

if __name__ == '__main__':
    main()
