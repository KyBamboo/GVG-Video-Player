# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The first frame where GVG's decoder and Windows' differ on an encoder stream, macroblock by macroblock.

  python dbg_frame.py W H KBPS [B_FRAMES] [--noloop] [--tag TAG] [-n FRAMES]
"""
import sys
import numpy as np
import wmvlib as W, compare_frames as C
import check_streams as S

def args():
    a = sys.argv[1:]
    noloop = '--noloop' in a
    if noloop:
        a.remove('--noloop')
    tag = 'WMV3'
    if '--tag' in a:
        i = a.index('--tag')
        tag = a[i + 1]
        del a[i:i + 2]
    n = 16
    if '-n' in a:
        i = a.index('-n')
        n = int(a[i + 1])
        del a[i:i + 2]
    return int(a[0]), int(a[1]), int(a[2]), int(a[3]) if len(a) > 3 else 0, noloop, tag, n

def main():
    w, h, kbps, nb, noloop, tag, n = args()
    frames = S.pan(w, h, n)
    props = [W.prop(S.BFRAMES, -1, nb)] if nb else []
    units, keys, times, priv = W.encode(tag, frames, w, h, kbps=kbps, props=props)
    if noloop:
        if tag == 'WMV3':
            priv = bytes([priv[0], priv[1] & ~8]) + priv[2:]
        else:
            k = priv.index(bytes([0, 0, 1, 14])) + 4
            priv = priv[:k] + bytes([priv[k] & ~8]) + priv[k + 1:]
    print('private', priv.hex(), 'units', [len(u) for u in units][:16], 'keys', keys[:16])
    a, _, fails, _ = W.decode(tag, w, h, priv, units)
    b, damaged = C.ours(tag, w, h, priv, units)
    print('Windows %d frames, %d failures; GVG %d frames, %d damaged' % (len(a), fails, len(b), damaged))
    same = [all(np.array_equal(a[i][c], b[i][c]) for c in range(3)) for i in range(min(len(a), len(b)))]
    print('identical:', ''.join('1' if x else '0' for x in same))
    if all(same):
        return
    first = same.index(False)
    print('frame', first)
    mbs = C.diff_mbs(a[first], b[first], w, h)
    print(len(mbs), 'macroblocks differ of', ((w + 15) // 16) * ((h + 15) // 16))
    unit = C.decode_index(units, nb, first)
    print('access unit', unit, 'first bits', ''.join('{:08b}'.format(x) for x in units[unit][:6]))
    try:
        info, extra = C.probe(tag, w, h, priv, units, unit)
    except AttributeError:
        info, extra = None, None
    print('rnd, mode, pq, tt', extra)
    mbw = (w + 15) // 16
    for (mx, my, ny, nc, mx_d) in mbs[:24]:
        line = 'MB %d,%d: luma %d chroma %d max %d' % (mx, my, ny, nc, mx_d)
        if info:
            i = info[my * mbw + mx]
            line += ' | skip %d four %d intra %s pat %s split %s mv %s cmv %s way %d direct %d' % (i['skip'], i['four'], ''.join(map(str, i['intra'])), i['pat'], ''.join(map(str, i['split'])), i['mv'] if i['four'] or nb else i['mv'][0], i['cmv'], i['way'], i['direct'])
        print(line)
        if ny and ny <= 8:
            d = a[first][0][my * 16:my * 16 + 16, mx * 16:mx * 16 + 16].astype(int) - b[first][0][my * 16:my * 16 + 16, mx * 16:mx * 16 + 16].astype(int)
            ys, xs = np.nonzero(d)
            print('   at', [(int(x), int(y), int(a[first][0][my * 16 + y, mx * 16 + x]), int(b[first][0][my * 16 + y, mx * 16 + x])) for y, x in zip(ys, xs)])

if __name__ == '__main__':
    main()
