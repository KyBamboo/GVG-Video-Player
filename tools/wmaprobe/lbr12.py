# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (0x20c6): extended headers changed by hand and put through Windows' decoder.

Windows refuses a header when the bits its parse leaves are not all zero (reading past the end goes unnoticed), so a
header that is accepted, but refused with a 1 appended, parses to its end: substitutions show the code tables.

  lbr12.py walk SIGNAL FRAME POS LEN [MAX [PREFIX [EDITS]]]   every string that can stand for ext[POS:POS+LEN] (a prefix code walk)
  lbr12.py try SIGNAL FRAME EDIT...          edits POS:LEN:BITS (BITS '-' for none): accepted or not, what moved
"""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr, lbr4, lbr10, lbr11, lbr32

F = 2048
SPREAD = int(os.environ.get('SPREAD', '1'))
# Windows refuses a header only when bits its parse left are not all zero; reading past the end goes unnoticed. With
# STRICT (the default), a header must also be refused once a 1 is appended: its parse then ends on its last bit (or
# among the zeros it ends with).
STRICT = os.environ.get('STRICT', '1') == '1'
_signals = None


def signal(kind):
    global _signals
    if _signals is None:
        _signals = lbr11.signals()
    return _signals[kind]


def encoded(t, kind):
    """Windows' encode of a synthetic signal. The encoder doesn't always give the same stream for the same input, so
    with CACHE=DIR set the first encode of each signal is kept there and used from then on."""
    cache = os.environ.get('CACHE')
    path = os.path.join(cache, 'enc_%s.bin' % kind) if cache else None
    if path and os.path.exists(path):
        data = open(path, 'rb').read()
        return [data[i:i + t.block_align] for i in range(0, len(data), t.block_align)]
    pk = L.encode(t, signal(kind))
    if path:
        open(path, 'wb').write(b''.join(pk))
    return pk


class Lab:
    def __init__(self, kind, k, extra=int(os.environ.get("EXTRA", "6"))):
        self.t = lbr.lbr_types()[0]
        self.pk = encoded(self.t, kind)
        self.info = lbr.parsed(self.t, self.pk)
        self.k = k
        self.frames = [b for _, b, _ in self.info][:k + extra]
        log = self.info[k][2]
        sub = os.environ.get('SUB')  # a split frame: the subframe whose header is changed
        if sub is None:
            assert log and len(log) == 1 and log[0]['n'] == F, 'frame %d is not one whole block' % k
            self.ext = log[0]['ext']
        else:
            self.ext = log[int(sub)]['ext']
        self.base = L.decode(self.t, L.packets(self.t, self.frames, tail=1))
        # where frame k's high band starts, from the stereo parts since the last key frame
        whole = [(lg[0]['ext'] if lg and len(lg) == 1 and lg[0]['n'] == F else None) for _, _, lg in self.info[:k + 1]]
        ch = lbr32.stereo_chain(whole)
        self.hb_at = ch[k][1] if ch[k] else None

    def ext_of(self, i):
        return self.info[i][2][0]['ext']

    def run(self, new, edits=None):
        """Frame k's header replaced by new; with edits (and SPREAD=n), frames k+1..k+n-1 get the same edits."""
        f = list(self.frames)
        f[self.k] = lbr4.replaced(self.t, f[self.k], self.ext, new)
        for i in range(self.k + 1, self.k + SPREAD):
            if edits is not None:
                e = self.ext_of(i)
                f[i] = lbr4.replaced(self.t, f[i], e, edited(e, edits))
        o = L.decode(self.t, L.packets(self.t, f, tail=1))
        if len(o) != len(self.base):
            return None
        if STRICT and frame_sentinel(self, f, new):
            return None
        return o

    def core(self):
        if not hasattr(self, '_core'):
            self._core, _ = L.ours(lbr.core_of(self.t), L.packets(self.t, self.frames, tail=1))
        return self._core

    def fit(self, y, fo=0, edges=lbr10.EDGES):
        """Per band and channel: y = Re(a Z) + rest, Z the core's MDCT + j MDST at frame k + fo: (a, rest share)."""
        c = self.core()
        M = np.array([L.coefs_at(c, (self.k - 2 + fo + i) * F, F, 0) for i in range(3)])
        Q = lbr10.mdst_of(M)[1]
        m = M[1]
        out = []
        for ch in (0, 1):
            o = self.coefs(y, ch, fo)
            row = []
            for a, b in zip(edges, edges[1:]):
                A = np.stack([m[a:b], -Q[a:b]], 1)
                h, *_ = np.linalg.lstsq(A, o[a:b], rcond=None)
                r = o[a:b] - A @ h
                row.append((complex(h[0], h[1]), float(np.sqrt((r @ r) / max(m[a:b] @ m[a:b], 1e-30)))))
            out.append(row)
        return out

    def coefs(self, y, ch, fo=0):
        return L.coefs_at(y, (self.k - 1 + fo) * F, F, ch)

    def moved(self, o):
        out = []
        for fo in range(int(os.environ.get("FOS", "2"))):
            parts = []
            for ch in (0, 1):
                d = self.coefs(o, ch, fo) - self.coefs(self.base, ch, fo)
                if np.abs(d).max() < 1e-9:
                    parts.append('-')
                    continue
                w = np.nonzero(np.abs(d) > 0.05 * np.abs(d).max())[0]
                parts.append('%d-%d' % (w.min(), w.max() + 1))
            out.append('f%+d %s' % (fo, '/'.join(parts)))
        return '  '.join(out)


def frame_sentinel(lab, f, new):
    """True if frame k's header with a 1 appended is still accepted (so its parse reads past the end)."""
    g = list(f)
    g[lab.k] = lbr4.replaced(lab.t, lab.frames[lab.k], lab.ext, new + '1')
    o = L.decode(lab.t, L.packets(lab.t, g, tail=1))
    return len(o) == len(lab.base)


def walk(lab, p, n, limit=12, budget=600, prefix='', base=None):
    e = base or lab.ext
    print('in place: %s' % e[p:p + n])
    todo, found = [prefix + '0', prefix + '1'], []
    t0 = time.time()
    while todo and time.time() - t0 < budget:
        q = todo.pop(0)
        o = lab.run(e[:p] + q + e[p + n:])
        if o is not None:
            found.append(q)
            print('%-16s %s' % (q, lab.moved(o)), flush=True)
        elif len(q) < limit:
            todo += [q + '0', q + '1']
    print('found %d, kraft %.4f, %d left' % (len(found), sum(2.0 ** -len(c) for c in found), len(todo)))
    return found


def edited(e, edits):
    """edits: (pos, len, bits), applied from the last position back so positions are the original's."""
    for p, n, b in sorted(edits, reverse=True):
        e = e[:p] + b + e[p + n:]
    return e


def main():
    cmd = sys.argv[1]
    if cmd == 'walk':
        lab = Lab(sys.argv[2], int(sys.argv[3]))
        base = None
        if len(sys.argv) > 8:  # edits made first (behind POS, so POS stays put)
            base = edited(lab.ext, [(int(p), int(n), '' if b == '-' else b) for p, n, b in (x.split(':') for x in sys.argv[8].split(','))])
        walk(lab, int(sys.argv[4]), int(sys.argv[5]), int(sys.argv[6]) if len(sys.argv) > 6 else 12,
             prefix=sys.argv[7] if len(sys.argv) > 7 else '', base=base)
    if cmd == 'fit':
        lab = Lab(sys.argv[2], int(sys.argv[3]))
        for a in ['none'] + sys.argv[4:]:
            eds = []
            if a != 'none':
                for one in a.split(','):
                    p, n, b = one.split(':')
                    eds.append((int(p), int(n), '' if b == '-' else b))
            o = lab.run(edited(lab.ext, eds), eds)
            if o is None:
                print(a, 'refused')
                continue
            f = lab.fit(o, int(os.environ.get("FO", "0")))
            print(a)
            for ch in (0, 1):
                print('  ch%d ' % ch + ' '.join('%4.2f%+4.0f/%3.0f' % (abs(x), np.degrees(np.angle(x)), 100 * r) for x, r in f[ch]))
    if cmd == 'try':
        lab = Lab(sys.argv[2], int(sys.argv[3]))
        print('ext %d: %s' % (len(lab.ext), lab.ext))
        for a in sys.argv[4:]:
            eds = []
            for one in a.split(','):
                p, n, b = one.split(':')
                eds.append((int(p), int(n), '' if b == '-' else b))
            o = lab.run(edited(lab.ext, eds), eds)
            print('%-40s %s' % (a, 'refused' if o is None else lab.moved(o)), flush=True)


if __name__ == '__main__':
    main()
