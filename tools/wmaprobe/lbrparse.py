# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate: the extended header parsed as src/wmapro.c parses it, for looking at frames.

  lbrparse.py frame SIGNAL INDEX FRAME   a frame's blocks: each band as sent, and what Windows' output shows there
"""
import json, math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr, lbr3, lbr6

M = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'lbr_measured.json')))
FIRST, DELTA = M['first'], M['delta']
TOPS = {44100: [1236, 1288, 1340, 1393, 1445, 1497, 1550, 1602, 1655, 1707, 1759, 1812, 1864, 1917, 1969, 2021],
        48000: [1221, 1274, 1328, 1381, 1434, 1488, 1541, 1594, 1648, 1701, 1754, 1808, 1861, 1914, 1968, 2021]}


class Bits:
    def __init__(self, s):
        self.s, self.p = s, 0

    def get(self, n):
        if self.p + n > len(self.s):
            raise EOFError
        v = self.s[self.p:self.p + n]
        self.p += n
        return v

    def num(self, n):
        return int(self.get(n), 2) if n else 0


def code(b, table):
    c = ''
    while len(c) < 30:
        c += b.get(1)
        if c in table:
            return table[c]
        if c == M['first_escape'] and table is FIRST:
            return 30 + b.num(6)
        if table is DELTA and c == M['delta_up']:
            return 107 + 2 * b.num(6)
        if table is DELTA and c == M['delta_down']:
            return 2 * b.num(6) - 233
    raise ValueError('no code ' + c)


FLOOR = -140


class State:
    top = None
    equal = False
    bands = 11


def src_bits(r):
    if r <= 1:
        return 0
    n = 0
    while n < 6 and (1 << n) < r:
        n += 1
    return n


def starts_of(s, rate):
    """Where each channel's extension starts: above its last coefficient, or if it has a transform the last of its group."""
    tops = s['tops']
    out = {c: tops[c] for c in tops}
    for members, kind, flags in s['groups']:
        if kind:
            m = max(tops[c] for c in members)
            for c in members:
                out[c] = m
    return [out[c] for c in sorted(out)]


def active_of(s):
    """The channels with anything in them: one that doesn't transmit still has what its group's transform gives it."""
    on = [bool(s['transmit'][c]) for c in (0, 1)]
    for members, kind, flags in s['groups']:
        if kind and any(s['transmit'][c] for c in members):
            for c in members:
                on[c] = True
    return on


def parse(e, n, starts, st, rate=44100, F=2048, active=(True, True)):
    """Bands per channel, and the header's fields."""
    k = int(round(math.log2(F // n)))
    b = Bits(e)
    if b.get(2) != '01':
        raise ValueError('start')
    if b.get(1) == '1':
        st.top = TOPS[rate][b.num(4)]
        if b.get(3) != '000':
            raise ValueError('after the top')
        if all(active) and b.get(1) != '0':
            raise ValueError('after the top')
    chans = [c for c in range(2) if active[c]]
    fields = [None, None]
    for c in chans:
        fields[c] = b.get(3)
    if b.get(1) != '0':
        raise ValueError('field')
    if b.get(1) == '1':
        if b.get(5) != '10000':
            raise ValueError('field')
        mid = '0110000'
    else:
        if b.get(2) != '00':
            raise ValueError('field')
        mid = '0000'
    if b.get(1) != '1':
        raise ValueError('no bands')
    kind = b.get(2)
    if kind == '11':
        raise ValueError('layout')
    if kind == '01':
        st.equal = b.get(1) == '1'
    bands = b.num(6 if st.equal and kind != '00' else 5) + 1
    if kind != '00' and b.get(1) != '1':
        raise ValueError('after count')
    units = [1 if st.equal else 1 if i < 2 else 2 if i < 4 else 4 if i < 8 else 8 for i in range(bands)]
    total = sum(units)
    top = st.top >> k
    out = [[], []]
    window = None
    first = lv = 0
    seen = False
    for ch in chans:
        s = starts[ch]
        span = max(top - s, 0)
        step = span * 65536 // total
        ed, u, at = [s], 0, 0
        for j, w in enumerate(units):
            u += w
            to = span if j == bands - 1 else (u * step) >> 16
            ed.append(ed[-1] + min(to - at, 769))
            at = to
        m_, x_, s_ = [f == '1' for f in fields[ch]]
        rows = []
        for j in range(bands):
            if not seen:
                seen = True
                first = lv = code(b, FIRST)
            else:
                lv = (lv if j else first) + code(b, DELTA)
            if lv <= FLOOR:  # silent: nothing more for this band
                rows.append({'band': j, 'a': ed[j], 'b': ed[j + 1], 'level': lv, 'noise': False, 'mixed': False, 'power': 1, 'silent': True})
                continue
            r = {'band': j, 'a': ed[j], 'b': ed[j + 1], 'level': lv, 'noise': b.get(1) == '1'}
            r['mixed'] = x_ and not r['noise'] and b.get(1) == '1'
            if not r['noise'] and window is None:
                window = b.num(2)
                r['window'] = window
            r['power'] = 1
            if not r['mixed'] and m_:
                r['power'] = (2 if b.get(1) == '1' else 1) if b.get(1) == '1' else 0
            r['negative'] = s_ and b.get(1) == '1'
            w = ed[j + 1] - ed[j]
            A = s + 1 - w
            rng = A if not window else min({1: max((A + 1) // 2, 64), 2: 128, 3: 256}[window], A)
            r['A'], r['range'] = A, rng
            if r['noise']:
                r['tpos'] = 4 * b.num(6)
            else:
                v = b.num(src_bits(rng))
                r['v'] = v
                r['src'] = A - rng + (((2 * v + 1) * rng + 64) >> 7 if rng > 64 else min(v, max(rng - 1, 0)))
                if r['mixed']:
                    r['tpos'] = 4 * b.num(6)
                    r['ratio'] = code(b, DELTA)
            rows.append(r)
        out[ch] = rows
    return {'fields': fields, 'mid': mid, 'bands': out, 'window': window, 'end': b.p, 'len': len(e)}


def show_frame(t, x, k):
    pk = L.encode(t, x)
    info = lbr.parsed(t, pk)
    y = L.decode(t, pk)
    z, _ = L.ours(t, pk)
    F = 2048
    st = State()
    seq = [(i, s) for i, b, log in info if log for s in log]
    for q, (i, s) in enumerate(seq):
        tops = s['tops']
        starts = starts_of(s, t.rate)
        p = None
        if s['ext']:
            try:
                p = parse(s['ext'], s['n'], starts, st, t.rate, active=active_of(s))
            except Exception as ex:
                p = None
                err = ex
        if i != k:
            continue
        print('frame', i, 'off', s['off'], 'n', s['n'], 'tops', tops, 'groups', [g[1] for g in s['groups']], 'ext', len(s['ext']))
        if not s['ext'] or p is None:
            print('  no parse', s['ext'][:60])
            continue
        print('  fields', p['fields'], p['mid'], 'window', p['window'], 'end', p['end'], 'of', p['len'])
        m = s['n']
        nl = seq[q - 1][1]['n'] if q else m
        nr = seq[q + 1][1]['n'] if q + 1 < len(seq) else m
        at = i * F - F // 2 + s['off'] - m // 2
        w = lbr6.window(m, nl, nr)
        for ch in range(2):
            X = L.coefs_at(y, at, m, ch, w)
            Z = L.coefs_at(z, at, m, ch, w)
            print('  channel', ch)
            for r in p['bands'][ch]:
                a, b = r['a'], r['b']
                e = np.abs(X[a:b] - Z[a:b]).max() if b > a else 0
                rx = np.sqrt((X[a:b] ** 2).mean()) if b > a else 0
                rz = np.sqrt((Z[a:b] ** 2).mean()) if b > a else 0
                print('    %s  rms ours %.6f Windows %.6f, largest difference %.2e' % ({q_: r[q_] for q_ in r if q_ not in ('band',)}, rz, rx, e))


def main():
    if sys.argv[1] == 'frame':
        t = lbr.lbr_types()[int(sys.argv[3])]
        show_frame(t, lbr6.signals(t)[sys.argv[2]], int(sys.argv[4]))


if __name__ == '__main__':
    main()
