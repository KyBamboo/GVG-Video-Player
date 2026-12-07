# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks WMV 7's intra AC codes through Windows' decoder (tools/wmvprobe/ac_codes.py's method): a hand-built 32x32
key frame's first block holds the bit string under test, after its pattern code (010101: block 0 alone has AC), no AC
prediction and a DC difference of 0; every other block is flat. The output block is read back as coefficients by
fitting the 8x8 cosine basis (MPEG's scaling), with H.263's dequantisation: 2 q level + ((q - 1) | 1).

A string giving one coefficient that its sign bit negates is a code ending the block; one giving two when a known
code ending the block follows (the code's own coefficient negated by its sign bit) doesn't end it; one giving a
single coefficient when followed by '1' + a known code (level raised) and by '01' + a known code (moved on, same
level) is the escape.

  python ac_codes.py [TABLE...] [--q Q] [--deeper N]
      intra luma tables 0, 1, 2 (the header's luma selector), at quantiser Q (6); strings are followed N bits (3)
      past the longest code so far; writes data/ac_codes.json
"""
import itertools, json, math, os, sys, time
import numpy as np
import w8lib as L, w7lab as K

DATA = os.path.join(L.DATA, 'ac_codes.json')
ARGS = sys.argv[1:]
Q = int(ARGS[ARGS.index('--q') + 1]) if '--q' in ARGS else 6
DEEPER = int(ARGS[ARGS.index('--deeper') + 1]) if '--deeper' in ARGS else 3
QMUL, QADD = 2 * Q, (Q - 1) | 1
PAT0 = '010101'
A = np.array([[(math.sqrt(1 / 8) if k == 0 else 0.5) * math.cos((2 * n + 1) * k * math.pi / 16) for n in range(8)]
              for k in range(8)])


def idct(c):
    return A.T @ c @ A


PAT_U = '01001'  # chroma_bootstrap.py: the first chroma block alone has AC


class Table:
    def __init__(self, sel, chroma=False):
        self.sel, self.chroma, self.tests = sel, chroma, 0
        self.name = '%s %d' % ('intra chroma' if chroma else 'intra luma', sel)

    def frame(self, ac):
        self.tests += 1
        if self.chroma:
            mb = PAT_U + '0' + '1111' + '00' + ac + '00'
        else:
            mb = PAT0 + '0' + '1' + ac + '111' + '0000'
        f, _ = K.i_frame(mb + K.ZERO_MB * 3, w=32, h=32, q=Q, kbit=40, slice_code=23,
                         rl=0 if self.chroma else self.sel, rl_chroma=self.sel if self.chroma else 0)
        return f

    def coefs(self, ac):
        """{(v, u): level} read from the block under test, or None if the frame is broken or anything else isn't
        flat."""
        f = self.frame(ac)
        if f is None:
            return None
        k = 1 if self.chroma else 0
        y = f[k].astype(int)
        rest = y.copy()
        rest[:8, :8] = 128
        if not ((rest == 128).all() and all((f[i] == 128).all() for i in range(3) if i != k)):
            return None
        d = (y[:8, :8] - 128).astype(float)
        est = A @ d @ A.T
        c = np.zeros((8, 8))
        out = {}
        for v in range(8):
            for u in range(8):
                if (u or v) and abs(est[v, u]) > QADD + 0.4 * QMUL:
                    lv = max(1, int(round((abs(est[v, u]) - QADD) / QMUL)))
                    val = (QMUL * lv + QADD) * (1 if est[v, u] > 0 else -1)
                    c[v, u] = val
                    out[(v, u)] = lv if val > 0 else -lv
        if not out:
            return None
        rec = np.clip(np.round(idct(c) + 128), 0, 255)
        if np.abs(rec - y[:8, :8]).max() > 2:
            return None
        return out


def single(a, b):
    return a and b and len(a) == 1 and len(b) == 1 and list(a) == list(b) and list(a.values())[0] == -list(b.values())[0]


def find_terminator(t):
    for n in range(2, 12):
        for bb in itertools.product('01', repeat=n):
            P = ''.join(bb)
            a, b = t.coefs(P + '0'), t.coefs(P + '1')
            if single(a, b):
                pos = list(a)[0]
                return P, pos, abs(a[pos])
    raise ValueError('no code ending the block')


def walk(t):
    t0 = time.time()
    term, tpos, tlev = find_terminator(t)
    print('%s: a code ending the block: %s, coefficient %s level %d' % (t.name, term, tpos, tlev), flush=True)
    codes, esc, left = {}, None, []
    frontier = ['0', '1']
    while frontier:
        P = frontier.pop(0)
        a, b = t.coefs(P + '0'), t.coefs(P + '1')
        if single(a, b):
            pos = list(a)[0]
            codes[P] = [1, list(pos), abs(a[pos])]
            continue
        a, b = t.coefs(P + '0' + term + '0'), t.coefs(P + '1' + term + '0')
        if a and b and len(a) == 2 and len(b) == 2 and set(a) == set(b):
            diff = [p for p in a if a[p] == -b[p]]
            if len(diff) == 1:
                pos = diff[0]
                codes[P] = [0, list(pos), abs(a[pos]), [list(p) for p in a if p != pos][0]]
                continue
        if esc is None and len(P) >= 4:
            a, b = t.coefs(P + '1' + term + '0'), t.coefs(P + '01' + term + '0')
            if a and b and len(a) == 1 and len(b) == 1 and list(a)[0] == tpos and abs(a[tpos]) > tlev and \
                    list(b)[0] != tpos and abs(list(b.values())[0]) == tlev:
                esc = P
                print('  escape %s: mode 1 gives %s, mode 2 %s' % (P, a, b), flush=True)
                continue
        if len(P) < max(map(len, codes), default=12) + DEEPER:
            frontier += [P + '0', P + '1']
        else:
            left.append(P)
    if left:
        print('  left open: %d strings of up to %d bits, e.g. %s' % (len(left), max(map(len, left)), left[:6]),
              flush=True)
    kraft = sum(2.0 ** -len(c) for c in codes) + (2.0 ** -len(esc) if esc else 0)
    print('%s: %d codes (%d ending a block), longest %d, escape %s, kraft %.6f, %d tests, %.0f s' % (
        t.name, len(codes), sum(1 for c in codes.values() if c[0]), max(map(len, codes)), esc, kraft, t.tests,
        time.time() - t0), flush=True)
    return codes, esc, term


def main():
    out = json.load(open(DATA)) if os.path.exists(DATA) else {}
    sels = [int(a) for i, a in enumerate(ARGS) if a.isdigit() and (i == 0 or ARGS[i - 1] not in ('--q', '--deeper'))]
    sels = sels or [0, 1, 2]
    chroma = '--chroma' in ARGS
    for sel in sels:
        t = Table(sel, chroma)
        codes, esc, term = walk(t)
        out['intra_%s%d' % ('chroma' if chroma else 'luma', sel)] = {'codes': codes, 'escape': esc, 'terminator': term}
        json.dump(out, open(DATA, 'w'), indent=0)


if __name__ == '__main__':
    main()
