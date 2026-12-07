# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the eight AC coefficient codes through Windows' decoder: hand-built I frames whose first block holds the bit
string under test (for the four chroma tables, the first chroma block), the other blocks no AC. The output block is
read back through the inverse transform (vc1model.py) as coefficient positions and values.

A string that gives one coefficient with either sign bit, the frame otherwise as it should be, is a code ending the
block; one that gives two when a known code ending the block follows is a code that doesn't; one that gives a single
coefficient when followed by '1' + a known code and by '01' + a known code is the escape.

  python ac_codes.py          walks them all, writes data/ac_codes.json (and the intra scan order)
"""
import itertools, json, os, sys, time
import numpy as np
import wmvlib as W, wmvlab as L, vc1model as M

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data', 'ac_codes.json')
D = json.load(open(os.path.join(HERE, 'data', 'dc_codes.json')))
ZL = next(c for c, v in D['luma0']['codes'].items() if v == 0)
ZC = next(c for c, v in D['chroma0']['codes'].items() if v == 0)
ZMB = '1' + '0' + ZL * 4 + ZC * 2
CBP_Y0 = '010101'  # (from an encoder frame) the first luma block only

# The tables, as the frame's selectors choose them: name, chroma or luma, PQINDEX, the selector's value
TABLES = [('hr_intra', False, 3, 0), ('lm_intra', False, 9, 0), ('hm_intra', False, 3, 1), ('mr_intra', False, 3, 2),
          ('hr_inter', True, 3, 0), ('lm_inter', True, 9, 0), ('hm_inter', True, 3, 1), ('mr_inter', True, 3, 2)]
TINV = np.linalg.inv(M.T8.astype(float))

class Block:
    """Reads a block's coefficients back: DC from a short search, the AC by the transform's inverse, the whole
    verified against the model to the pixel."""
    def __init__(self, pq, uniform, dc_list):
        self.q, self.nu, self.dc_list = pq, 0 if uniform else 1, dc_list

    def read(self, block):
        b = block.astype(np.int64)
        for dc in self.dc_list:
            base = M.idct8(np.array([[dc] + [0] * 7] + [[0] * 8] * 7))
            d = (b - base).astype(float)
            est = 1024.0 * TINV.T @ d @ TINV
            c = np.zeros((8, 8), dtype=np.int64)
            c[0, 0] = dc
            out = {}
            for v in range(8):
                for u in range(8):
                    if not (u or v):
                        continue
                    e = abs(est[v, u])
                    if e > self.q * (1.0 + self.nu * 0.5):
                        lv = int(round((e / self.q - self.nu) / 2))
                        if lv >= 1:
                            val = (2 * lv + self.nu) * self.q * (1 if est[v, u] > 0 else -1)
                            c[v, u] = val
                            out[(v, u)] = lv if val > 0 else -lv
            if out and np.array_equal(np.clip(M.idct8(c), 0, 255), b):
                return out
        return None

class Table:
    def __init__(self, name, chroma, pq, sel, cbp, known_scan=None):
        self.name, self.chroma, self.pq, self.sel, self.cbp = name, chroma, pq, sel, cbp
        self.priv = L.seq()
        # (PQINDEX 3 is itself and uniform; 9 is PQUANT 6, not uniform)
        self.reader = Block(3, True, [1024]) if pq == 3 else Block(6, False, list(range(1000, 1050)))
        self.tests = 0
        self.scan = known_scan

    def frame(self, ac):
        """Windows' output with these AC bits in the block under test: (block, rest as it should be)."""
        if self.chroma:
            mb = self.cbp + '0' + ZL * 4 + ZC + ac + ZC
        else:
            mb = self.cbp + '0' + ZL + ac + ZL * 3 + ZC * 2
        self.tests += 1
        hdr = dict(ac=self.sel, ac2=0) if self.chroma else dict(ac=0, ac2=self.sel)
        f, fails = L.i_frame(mb + ZMB * 3, priv=self.priv, pq=self.pq, **hdr)
        if f is None:
            return None, False
        y, u, v = f
        if self.chroma:
            ok = y.min() == y.max() and v.min() == v.max() and u[8:].min() == u[8:].max() and \
                 u[0:8, 8:].min() == u[0:8, 8:].max()
            return u[:8, :8], ok
        ok = u.min() == u.max() and v.min() == v.max() and y[8:].min() == y[8:].max() and y[0:8, 8:].min() == y[0:8, 8:].max()
        return y[:8, :8], ok

    def coefs(self, ac):
        b, ok = self.frame(ac)
        if b is None or not ok:
            return None
        return self.reader.read(b)

def find_terminators(t, count=1):
    """A short code ending the block: the first string with a single coefficient under both sign bits."""
    for n in range(1, 16):
        for bb in itertools.product('01', repeat=n):
            P = ''.join(bb)
            a, b = t.coefs(P + '0'), t.coefs(P + '1')
            if a and b and len(a) == 1 and len(b) == 1 and list(a) == list(b) and list(a.values())[0] == -list(b.values())[0]:
                return P, list(a)[0], abs(list(a.values())[0])
    raise ValueError('no code ending the block')

def measure_scan(t, run0):
    """The scan order: a code of run 0 that doesn't end the block, repeated, then one ending it: each repeat one more
    coefficient. Returns the positions from 1 on."""
    term, tpos, _ = t.term
    scan = [(0, 0)]
    prev = set()
    for k in range(1, 63):
        c = t.coefs((run0 + '0') * k + term + '0')
        if c is None:
            break
        new = set(c) - prev
        new.discard(None)
        # the k-th coefficient is the new one that isn't the terminator's (which sits one or more further on)
        scan.append(sorted(new))
        prev = set(c)
    return scan

def walk(t):
    """{code: [last, position, level]} by position (the run follows once the scan order is known), and the escape."""
    t0 = time.time()
    t.term = find_terminators(t)
    term, tpos, tlev = t.term
    print('%s: first code ending a block: %s at %s, level %d' % (t.name, term, tpos, tlev), flush=True)
    codes, esc, left = {}, None, []
    frontier = ['0', '1']
    while frontier:
        P = frontier.pop(0)
        a, b = t.coefs(P + '0'), t.coefs(P + '1')
        if a and b and len(a) == 1 and len(b) == 1 and list(a) == list(b) and list(a.values())[0] == -list(b.values())[0]:
            pos = list(a)[0]
            codes[P] = [1, list(pos), abs(a[pos])]
            continue
        a, b = t.coefs(P + '0' + term + '0'), t.coefs(P + '1' + term + '0')
        if a and b and len(a) == 2 and len(b) == 2 and set(a) == set(b):
            # the code's coefficient is the one that changes with its sign bit
            diff = [p for p in a if a[p] == -b[p]]
            if len(diff) == 1:
                pos = diff[0]
                codes[P] = [0, list(pos), abs(a[pos]), [list(p) for p in a if p != pos][0]]
                continue
        if esc is None and len(P) >= 4:
            # mode 1 keeps the known code's place and raises its level; mode 2 keeps its level and moves it on
            a, b = t.coefs(P + '1' + term + '0'), t.coefs(P + '01' + term + '0')
            if a and b and len(a) == 1 and len(b) == 1 and list(a)[0] == tpos and a[tpos] > tlev and \
                    list(b)[0] != tpos and list(b.values())[0] == tlev:
                esc = P
                print('  escape %s: mode 1 gives %s, mode 2 %s' % (P, a, b), flush=True)
                continue
        # no deeper than a little past the longest code so far: a string whose code can't be read is left open
        if len(P) < max(map(len, codes), default=12) + 3:
            frontier += [P + '0', P + '1']
        else:
            left.append(P)
    if left:
        print('  left open: %d strings of up to %d bits, e.g. %s' % (len(left), max(map(len, left)), left[:6]), flush=True)
    kraft = sum(2.0 ** -len(c) for c in codes) + (2.0 ** -len(esc) if esc else 0)
    print('%s: %d codes (%d ending a block), longest %d, escape %s, kraft %.6f, %d tests, %.0f s' % (
        t.name, len(codes), sum(1 for c in codes.values() if c[0]), max(map(len, codes)), esc, kraft, t.tests,
        time.time() - t0), flush=True)
    return codes, esc

def cbp_chroma():
    """The coded pattern of the first chroma block alone, from an encoder frame: a step in the first chroma block."""
    w, h = 32, 32
    y = bytes([128]) * (w * h)
    u = np.full((16, 16), 128, dtype=np.uint8)
    u[:8, 4:8] = 170
    v = bytes([128]) * (16 * 16)
    units, keys, times, priv = W.encode('WMV3', (y + u.tobytes() + v) * 2, w, h, kbps=4000)
    s = ''.join('{:08b}'.format(x) for x in units[0])
    # header: count, type, buffer, PQINDEX, half step if <= 8, range, two selectors, DC table
    at = 15 + (1 if int(s[10:15], 2) <= 8 else 0) + 1
    for _ in range(2):
        at += 1 if s[at] == '0' else 2
    at += 1
    inv = {v: k for k, v in D['luma0']['codes'].items()}
    want = '0' + inv[14] + '1' + '111'  # no AC prediction, luma -14, three zeros
    i = s.find(want, at)
    if i < at or i - at > 16:
        raise ValueError('coded pattern not found')
    return s[at:i]

def main():
    out = {}
    if os.path.exists(DATA):
        out = json.load(open(DATA))
    cbpc = cbp_chroma()
    print('coded pattern of the first chroma block alone:', cbpc, flush=True)
    for name, chroma, pq, sel in TABLES:
        if name in out:
            continue
        t = Table(name, chroma, pq, sel, cbpc if chroma else CBP_Y0)
        codes, esc = walk(t)
        out[name] = {'codes': codes, 'escape': esc}
        json.dump(out, open(DATA, 'w'), indent=0)

if __name__ == '__main__':
    main()
