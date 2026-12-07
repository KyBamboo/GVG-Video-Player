# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Where DV's compressed macroblocks go, and the pictures DC-only frames should make (layout_check).

From SMPTE 314M: video block n of DIF sequence s is compressed macroblock CM i,j,k with k = n / 5 and, by n % 5,
superblock column j = 2, 1, 3, 0, 4 and row i = s + 2, 6, 8, 0, 4 (mod the rows: 10 for 525/60, 12 for 625/50).
525/60 (4:1:1): a superblock is 4.5 columns of 32x8 macroblocks by 6 rows, k down the first column, up the next and
so on (figure 26): columns 0 and 2 end with the top half of a shared column, 1 and 3 start with its bottom half;
column 4 ends with three 16x16 macroblocks at the right edge. 625/50 (4:2:0, IEC 61834): a superblock is 9 columns
of 16x16 macroblocks by 3 rows, k serpentine the same way (found on Windows' decoder)."""
import numpy as np

ROW_OF_Q = (2, 6, 8, 0, 4)
COL_OF_Q = (2, 1, 3, 0, 4)


def cm_of(pal, s, n):
    """(i, j, k) of video block n of DIF sequence s."""
    rows = 12 if pal else 10
    q = n % 5
    return (s + ROW_OF_Q[q]) % rows, COL_OF_Q[q], n // 5


def mb_place_ntsc(i, j, k):
    """(x, y, kind) of macroblock i,j,k in a 525/60 frame: kind 'wide' (32x8) or 'square' (16x16, the right edge)."""
    y0 = 48 * i
    if j == 4 and k >= 24:
        return 704, y0 + 16 * (k - 24), 'square'
    if j % 2 == 0:  # (0, 2, 4): four full columns then (0, 2) the shared column's top half
        c, r = divmod(k, 6)
        if c % 2:
            r = 5 - r
        col = {0: 0, 2: 9, 4: 18}[j] + c
        return 32 * col, y0 + 8 * r, 'wide'
    if k < 3:  # (1, 3): the shared column's bottom half first
        col = {1: 4, 3: 13}[j]
        return 32 * col, y0 + 8 * (3 + k), 'wide'
    c, r = divmod(k - 3, 6)
    if c % 2 == 0:
        r = 5 - r
    col = {1: 5, 3: 14}[j] + c
    return 32 * col, y0 + 8 * r, 'wide'


def mb_place_pal(i, j, k):
    c, r = divmod(k, 3)
    if c % 2:
        r = 2 - r
    return 16 * (9 * j + c), 16 * (3 * i + r), 'square'


def blocks_of_mb(pal, x, y, kind):
    """The six DCT blocks' places: luma (x, y) of each 8x8 Y block, then the chroma block's place in the native
    chroma plane (4:1:1: 180 wide; 4:2:0: 360x288) as (x, y, shape) with shape 'square' or 'tall' (16 x 4, the
    4:1:1 right edge, folded to 8x8: its lower 8 lines the right half)."""
    if pal:
        ys = [(x, y), (x + 8, y), (x, y + 8), (x + 8, y + 8)]
        c = (x // 2, y // 2, 'square')
    elif kind == 'wide':
        ys = [(x + 8 * b, y) for b in range(4)]
        c = (x // 4, y, 'square')
    else:
        ys = [(x, y), (x + 8, y), (x, y + 8), (x + 8, y + 8)]
        c = (x // 4, y, 'tall')
    return ys, c


def dc_frame(pal, rng):
    """A DC-only frame with random DCs, and the planes it should make: Y (720 wide), Cr, Cb natively sampled."""
    import dvlib as D
    h = 576 if pal else 480
    cw, ch = (360, 288) if pal else (180, 480)
    planes = [np.zeros((h, 720), int), np.zeros((ch, cw), int), np.zeros((ch, cw), int)]
    data = {}
    for s in range(12 if pal else 10):
        for n in range(135):
            i, j, k = cm_of(pal, s, n)
            x, y, kind = mb_place_pal(i, j, k) if pal else mb_place_ntsc(i, j, k)
            ys, (cx, cy, shape) = blocks_of_mb(pal, x, y, kind)
            dcs = [rng.randrange(-250, 251) & ~1 for _ in range(6)]  # (even: whole sample values)
            for b, (bx, by) in enumerate(ys):
                planes[0][by:by + 8, bx:bx + 8] = 128 + dcs[b] // 2
            for p, dc in ((1, dcs[4]), (2, dcs[5])):  # block 4 CR, block 5 CB (figure 30's order)
                if shape == 'tall':
                    planes[p][cy:cy + 16, cx:cx + 4] = 128 + dc // 2
                else:
                    planes[p][cy:cy + 8, cx:cx + 8] = 128 + dc // 2
            data[(s, n)] = D.areas([D.dc_block(dc) for dc in dcs])
    return D.frame(pal, lambda s, n: data[(s, n)]), planes


def to422(pal, plane):
    """A native chroma plane as Windows' YUY2 has it, by repeating samples (the hypothesis for flat blocks)."""
    if pal:
        return np.repeat(plane, 2, axis=0)
    return np.repeat(plane, 2, axis=1)


def layout_check(n=3, seed=1):
    import random, dvlib as D
    rng = random.Random(seed)
    for pal in (False, True):
        for t in range(n):
            f, want = dc_frame(pal, rng)
            got = D.decode([f], pal)[0]
            y_ok = np.array_equal(got[0].astype(int), want[0])
            cr_ok = np.array_equal(got[2].astype(int), to422(pal, want[1]))
            cb_ok = np.array_equal(got[1].astype(int), to422(pal, want[2]))
            print('%s frame %d: luma %s, Cr %s, Cb %s' % ('PAL ' if pal else 'NTSC', t, 'exact' if y_ok else 'WRONG',
                                                         'exact' if cr_ok else 'WRONG', 'exact' if cb_ok else 'WRONG'))


if __name__ == '__main__':
    layout_check()
