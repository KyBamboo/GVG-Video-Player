# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The first macroblock of ac_bootstrap.py's encoder frames split as pattern code 010101 (block 0 has AC), AC
prediction 0, DC difference 0 ('1'), then the block's AC codes: rebuilt by hand, does Windows give the encoder's block?
Then a search for short codes ending block 0 (one coefficient, the sign bit after the code flips it)."""
import itertools
import numpy as np
import w8lib as L, w7lab as K

PAT0 = '010101'
TAIL = '111' + '0000'
ZMB = K.ZERO_MB


def frame(ac, rl=0, q=5):
    f, _ = K.i_frame(PAT0 + '0' + '1' + ac + TAIL + ZMB * 3, w=32, h=32, q=q, kbit=40, slice_code=23, rl=rl, rl_chroma=0)
    return f


def rest_flat(f):
    """Everything but luma block 0 at 128."""
    if f is None:
        return False
    y = f[0].astype(int).copy()
    y[:8, :8] = 128
    return (y == 128).all() and (f[1] == 128).all() and (f[2] == 128).all()


for name, ac, rl in (('fx=1 (rl 0)', '00101100011000000101011', 0), ('fy=1 (rl 2)', '00000111000101100', 2)):
    f = frame(ac, rl)
    print(name, K.describe(f), 'rest flat' if rest_flat(f) else 'rest NOT flat',
          'row0', list(int(v) for v in f[0][0, :8]) if f is not None else '', 'col0',
          list(int(v) for v in f[0][:8, 0]) if f is not None else '')

for rl in (0, 1, 2):
    found = []
    for n in range(2, 9):
        for bb in itertools.product('01', repeat=n):
            P = ''.join(bb)
            a, b = frame(P + '0', rl), frame(P + '1', rl)
            if rest_flat(a) and rest_flat(b):
                da = a[0][:8, :8].astype(int) - 128
                db = b[0][:8, :8].astype(int) - 128
                if da.any() and np.abs(da + db).max() <= 1:
                    found.append((P, int(da[0, 0]), int(da[0, 1]), int(da[1, 0])))
        if len(found) >= 4:
            break
    print('rl %d: short codes ending the block (code, sample [0,0], [0,1], [1,0] with sign 0):' % rl, found[:8])
