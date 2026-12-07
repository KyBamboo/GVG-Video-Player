# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The pattern code of a macroblock whose first chroma block (U) alone has AC, and short codes ending a chroma block,
from an encoder frame with one cosine in the first U block: its first macroblock is pattern code + AC prediction 0 +
four luma DC zeros (1) + U's DC zero (00) + U's AC codes + V's DC zero (00). Each split is tried by rebuilding the
macroblock (Windows must give the encoder's U block); then, under the found pattern code, short strings in U's place.

  python chroma_bootstrap.py      writes data/chroma_bootstrap.json
"""
import itertools, json, math, os
import numpy as np
import w8lib as L, w7lab as K

w = h = 32
u = bytearray([128] * 256)
for r in range(8):
    for c in range(8):
        u[r * 16 + c] = int(round(128 + 20 * math.cos((2 * c + 1) * math.pi / 16)))
frame = bytes([128]) * (w * h) + bytes(u) + bytes([128]) * 256
units, keys, times, priv = L.encode('WMV1', frame * 2, w, h, 40)
bits = L.bits_of(units[0])
r = L.Reader(bits)
hdr = dict(q=None)
r.u(2)
hdr['q'] = r.u(5)
r.u(5 + 5 + 11 + 1)
sel = []
for _ in range(2):
    v = 0 if r.peek(1) == '0' else (1 if r.peek(2) == '10' else 2)
    r.pos += 1 if v == 0 else 2
    sel.append(v)
rl_chroma, rl = sel
dc = r.u(1)
rest = bits[r.pos:]
cut = rest.rfind(K.ZERO_MB * 3)
mb0 = rest[:cut]
print('encoder: q %d rl_chroma %d rl %d dc %d; first macroblock %s' % (hdr['q'], rl_chroma, rl, dc, mb0))
ref = L.decode('WMV1', w, h, priv, units[:1])[0][0]


def build(pat, ac, sel_c=rl_chroma, q=hdr['q']):
    mb = pat + '0' + '1111' + '00' + ac + '00'
    f, _ = K.i_frame(mb + K.ZERO_MB * 3, w=w, h=h, q=q, kbit=40, slice_code=23, rl=rl, rl_chroma=sel_c)
    return f


found = None
for n in range(1, 12):
    pat = mb0[:n]
    if mb0[n:n + 7] != '0' + '1111' + '00' or not mb0.endswith('00'):
        continue
    ac = mb0[n + 7:-2]
    f = build(pat, ac)
    if f is not None and all((a == b).all() for a, b in zip(f, ref)):
        found = (pat, ac)
        print('pattern code %s, U AC codes %s: Windows gives the encoder frame' % (pat, ac))
        break
if not found:
    raise SystemExit('no split gives the encoder frame')
pat = found[0]
out = {'pattern_u': pat, 'terminators': {}}
for sel_c in (0, 1, 2):
    for n in range(2, 10):
        hit = None
        for bb in itertools.product('01', repeat=n):
            P = ''.join(bb)
            a, b = build(pat, P + '0', sel_c, 6), build(pat, P + '1', sel_c, 6)
            if a is None or b is None:
                continue
            ok = all((p == 128).all() for p in (a[0], a[2], b[0], b[2]))
            da, db = a[1][:8, :8].astype(int) - 128, b[1][:8, :8].astype(int) - 128
            rest_a, rest_b = a[1].astype(int).copy(), b[1].astype(int).copy()
            rest_a[:8, :8] = 128
            rest_b[:8, :8] = 128
            if ok and da.any() and np.abs(da + db).max() <= 1 and (rest_a == 128).all() and (rest_b == 128).all():
                hit = P
                break
        if hit:
            out['terminators'][str(sel_c)] = hit
            print('chroma selector %d: a code ending the block: %s' % (sel_c, hit))
            break
json.dump(out, open(os.path.join(L.DATA, 'chroma_bootstrap.json'), 'w'), indent=1)
