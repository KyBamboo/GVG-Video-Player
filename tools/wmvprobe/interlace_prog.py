# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's VC-1 decoder (build/vc1test.dll) on interlaced sequences as they are, against Windows' decoder: CODING 0
(progressive pictures only) and CODING 1 (interlaced frames) at several sizes, B frame counts, contents and options; and
CODING 2 (field pairs).

  python interlace_prog.py [0] [1] [2]      (the CODING values to check; all by default)
"""
import sys
import numpy as np
import wmvlib as W, vc1_interlace as V
import compare_frames as C

OPTIONS = {'none': (), 'extended dmv': ((V.W.prop('4e91bf89-665a-49da-bb94-88c550cfcd28', 47, 1, 3)),),
           'dquant': ((V.W.prop('4e91bf89-665a-49da-bb94-88c550cfcd28', 67, 1, 3)),),
           'headers in units': ((V.W.prop('4e91bf89-665a-49da-bb94-88c550cfcd28', 84, 2, 3)),)}


def run(w, h, nb, content, extra=(), coding=0, n=12):
    fr = V.woven(w, h, n) if content == 'woven' else V.still(w, h, n) if content == 'still' else None
    if fr is None:
        import check_streams as S
        fr = S.pan(w, h, n)
    units, keys, times, priv = V.encode(fr, w, h, 3000 if w <= 720 else 8000, coding=coding, bframes=nb, extra=extra)
    a, _, fails, _ = W.decode('WVC1', w, h, priv, units)
    b, damaged = C.ours('WVC1', w, h, priv, units)
    same = sum(all(np.array_equal(f[k], g[k]) for k in range(3)) for f, g in zip(a, b))
    return len(a), len(b), damaged, same


SIZES = {0: ((320, 240), (720, 480), (322, 242)),
         1: ((176, 144), (320, 240), (720, 480), (322, 242), (100, 76), (1280, 720)),
         2: ((176, 144), (320, 240), (720, 480), (322, 242), (100, 76), (1280, 720))}

def check(c):
    total = good = 0
    def one(label, *args, **kw):
        nonlocal total, good
        na, nbb, dmg, same = run(*args, coding=c, **kw)
        total += 1
        good += na == nbb == same and not dmg
        print('CODING %d %s: Windows %2d frames, GVG %2d (%d damaged), %2d the same' % (c, label, na, nbb, dmg, same), flush=True)
    for w, h in SIZES[c]:
        for nb in (0, 1, 2):
            for content in ('woven', 'pan'):
                one('%dx%d B %d %-5s' % (w, h, nb, content), w, h, nb, content)
    for name, extra in OPTIONS.items():
        for nb in ((1,) if c == 0 else (1, 2)):
            one('320x240 B %d option %-16s' % (nb, name), 320, 240, nb, 'woven', extra)
    print('%d of %d CODING %d streams the same throughout' % (good, total, c), flush=True)
    return good, total

if __name__ == '__main__':
    cs = [int(x) for x in sys.argv[1:]] or [0, 1, 2]
    res = [check(c) for c in cs]
    for c, (g, t) in zip(cs, res):
        print('CODING %d: %d of %d' % (c, g, t))
