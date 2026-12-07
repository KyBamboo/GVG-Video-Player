# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate: crafted extended headers put through Windows' decoder.

  lbr4.py tree SIGNAL FRAME POS LEN [MAX]   walks the prefix code at ext[POS:POS+LEN]: every codeword and what it does
"""
import math, os, sys, time, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr, lbr3

F = 2048


def replaced(t, bits, ext, new):
    """A frame with its extended header replaced (both its lengths put right)."""
    pos = bits.find(ext)
    assert pos >= 0 and bits.find(ext, pos + 1) < 0
    for w in range(1, 16):
        if bits[pos - w - 7:pos - w] == '100' + format(w, '04b') and bits[pos - w:pos] == format(len(ext) - 1, '0%db' % w):
            break
    else:
        raise ValueError('no count before the extended header')
    v = max(w, len(format(len(new) - 1, 'b')))
    out = bits[:pos - w - 4] + format(v, '04b') + format(len(new) - 1, '0%db' % v) + new + bits[pos + len(ext):]
    n = L.frame_len_field(t)
    return format(len(out), '0%db' % n) + out[n:]


class Lab:
    def __init__(self, kind, k, index=12, extra=5):
        self.t = lbr.lbr_types()[index]
        self.pk = L.encode(self.t, lbr.steady(kind, self.t))
        self.info = lbr.parsed(self.t, self.pk)
        self.z, _ = L.ours(lbr.core_of(self.t), self.pk)
        self.k = k
        self.frames = [b for _, b, _ in self.info][:k + extra]
        self.ext = self.info[k][2][0]['ext']
        self.base = L.decode(self.t, L.packets(self.t, self.frames, tail=1))
        self.edges = lbr3.edges_for()

    def run(self, new):
        f = list(self.frames)
        f[self.k] = replaced(self.t, f[self.k], self.ext, new)
        o = L.decode(self.t, L.packets(self.t, f, tail=1))
        return o if len(o) == len(self.base) else None

    def table(self, y):
        return lbr3.table(y, self.z, self.k, self.edges)

    def coefs(self, y, ch):
        return L.coefs_at(y, (self.k - 1) * F, F, ch)


def rms_steps(a, b):
    return 20 * math.log10(max(b, 1e-12) / max(a, 1e-12)) / lbr3.STEP


LIFT = '0001010110100101' + '010000'  # a level code raising what follows by 73 half steps, about 51 dB


def shaped(lab, ch, band, rec, y):
    """How well a band of y follows its source as read in rec (source, sign, power, ...): correlation, rms."""
    a, b = lab.edges[band], lab.edges[band + 1]
    x = lab.coefs(y, ch)[a:b]
    c = lab.coefs(lab.z, ch)[rec[0]:rec[0] + b - a]
    s = rec[1] * np.sign(c) * np.abs(c) ** rec[2]
    den = math.sqrt((x @ x) * (s @ s))
    return (x @ s) / den if den > 0 else 0.0, float(np.sqrt((x * x).mean()))


def first_code(lab, p, t0):
    """The first band's level code replaced by p: (in step?, level of band 1 in half steps from the original)."""
    e = lab.ext
    for lift_ch1 in ('', LIFT):
        for lift_b1 in ('', LIFT):
            o = lab.run(e[:31] + p + e[42:52] + (lift_b1 or e[52:56]) + e[56:178] + (lift_ch1 or e[178:182]) + e[182:])
            if o is None:
                return None, None
            r1 = [shaped(lab, 1, b, t0[1][b], o) for b in range(11) if len(t0[1][b]) == 6]
            if max(r[1] for r in r1) < 1e-6 and not lift_ch1:
                break  # too quiet to tell: lift channel 1
            if not all(r[0] > 0.98 for r in r1):
                return False, None
            r0 = shaped(lab, 0, 1, t0[0][1], o)
            if r0[1] < 1e-6 and not lift_b1:
                continue  # too quiet to measure: lift band 1
            r2 = [shaped(lab, 0, b, t0[0][b], o) for b in range(1, 11) if len(t0[0][b]) == 6]
            if not all(r[0] > 0.98 for r in r2):  # codes fall back into step by themselves: channel 1 alone doesn't show it
                return False, None
            lv = rms_steps(t0[0][1][4], r0[1]) - (70 if lift_b1 else 0)
            return True, lv
    return False, None


def strict_first(lab, p, refs, variants):
    """The first band's level code replaced by p, the band itself made a plain copy so it can be checked:
    (in step?, level in half steps from the original). Codes that fall back in step on their own show here."""
    e = lab.ext
    level = None
    for i, src in enumerate(variants):
        rec = '0' + '00' + '10' + '0' + src
        base = e[:31] + p + rec + e[52:56] + '0' + e[59:]
        o = lab.run(base)
        if o is None:
            return None, None
        seen = 0
        for ch in range(2):
            for b in range(11):
                if len(refs[i][ch][b]) != 6:
                    continue
                r, rms = shaped(lab, ch, b, refs[i][ch][b], o)
                if rms < 2e-7:
                    continue
                seen += 1
                if r < 0.98:
                    return False, None
                if ch == 0 and b == 0:
                    level = rms_steps(refs[i][0][0][4], rms)
        if not seen or level is None:
            # too quiet to see: lift what follows
            o = lab.run(e[:31] + p + rec + LIFT + '0' + e[59:178] + LIFT + e[182:])
            if o is None:
                return None, None
            seen = 0
            for ch in range(2):
                for b in range(1 if ch == 0 else 0, 11):
                    if len(refs[i][ch][b]) != 6:
                        continue
                    r, rms = shaped(lab, ch, b, refs[i][ch][b], o)
                    if rms >= 2e-7:
                        seen += 1
                        if r < 0.98:
                            return False, None
                        if ch == 0 and b == 1:
                            level = rms_steps(refs[i][0][1][4], rms) - 73 + 3
            if not seen:
                return False, None
    return True, level


def strict_delta(lab, p, refs, variants, raised):
    """Band 5's level code replaced by p, the band above it raised so low levels can be measured:
    (in step?, level in half steps from the original code)."""
    e = lab.ext
    level = None
    for i, src in enumerate(variants):
        o = lab.run(e[:91] + raised + e[94:104] + p + e[108] + e[109:111] + src + e[117:178] + LIFT + e[182:])
        if o is None:
            return None, None
        for ch, b in [(1, x) for x in range(11)] + [(0, 5), (0, 6), (0, 8), (0, 9), (0, 10)]:
            if len(refs[i][ch][b]) != 6:
                continue
            r, rms = shaped(lab, ch, b, refs[i][ch][b], o)
            if rms < 2e-7 and ch == 0:
                continue
            if r < 0.98:
                return False, None
            if ch == 0 and b == 5:
                level = rms_steps(refs[i][0][5][4], rms)
    return True, level


def main():
    cmd = sys.argv[1]
    if cmd == 'delta2':
        kind, k = sys.argv[2], int(sys.argv[3])
        limit = int(sys.argv[4]) if len(sys.argv) > 4 else 16
        lab = Lab(kind, k)
        e = lab.ext
        code = e[104:108]
        raised = '10111010011'  # 37 half steps up
        variants = [e[111:117], '101001']
        refs = []
        for src in variants:
            o = lab.run(e[:91] + raised + e[94:104] + code + e[108] + e[109:111] + src + e[117:178] + LIFT + e[182:])
            refs.append(lab.table(o))
        print('in place', code, 'band 5 reads', refs[0][0][5], refs[1][0][5], flush=True)
        todo, found = ['0', '1'], {}
        t_start = time.time()
        while todo and time.time() - t_start < 500:
            q = todo.pop(0)
            sync, lv = strict_delta(lab, q, refs, variants, raised)
            if sync is None:
                print('%-24s refused' % q, flush=True)
            if sync:
                found[q] = lv
                print('%-24s %s' % (q, lv), flush=True)
            elif len(q) < limit:
                todo += [q + '0', q + '1']
            else:
                print('%-24s out of step at the limit' % q, flush=True)
        print('left', len(todo), 'found', len(found), 'kraft', sum(2.0 ** -len(c) for c in found), '%.0f s' % (time.time() - t_start))
        print(json.dumps(found))
        return
    if cmd == 'first2':
        kind, k = sys.argv[2], int(sys.argv[3])
        limit = int(sys.argv[4]) if len(sys.argv) > 4 else 16
        lab = Lab(kind, k)
        e = lab.ext
        code = e[31:42]
        variants = ['011011', '101001']
        refs = []
        for src in variants:
            o = lab.run(e[:31] + code + '0' + '00' + '10' + '0' + src + e[52:56] + '0' + e[59:])
            refs.append(lab.table(o))
        print('in place', code, 'band 0 reads', refs[0][0][0], refs[1][0][0], flush=True)
        todo, found = ['0', '1'], {}
        t_start = time.time()
        while todo and time.time() - t_start < 500:
            q = todo.pop(0)
            sync, lv = strict_first(lab, q, refs, variants)
            if sync is None:
                print('%-18s refused' % q, flush=True)
            if sync:
                found[q] = lv
                print('%-18s %.2f' % (q, lv), flush=True)
            elif len(q) < limit:
                todo += [q + '0', q + '1']
            else:
                print('%-18s out of step at the limit' % q, flush=True)
        print('left', len(todo), 'found', len(found), 'kraft', sum(2.0 ** -len(c) for c in found), '%.0f s' % (time.time() - t_start))
        print(json.dumps(found))
        return
    if cmd == 'first':
        kind, k = sys.argv[2], int(sys.argv[3])
        limit = int(sys.argv[4]) if len(sys.argv) > 4 else 16
        lab = Lab(kind, k)
        t0 = lab.table(lab.base)
        print('in place', lab.ext[31:42], flush=True)
        todo, found = ['0', '1'], {}
        t_start = time.time()
        while todo and time.time() - t_start < 400:
            p = todo.pop(0)
            sync, lv = first_code(lab, p, t0)
            if sync is None:
                print('%-18s refused' % p, flush=True)
            if sync:
                found[p] = lv
                print('%-18s %.2f' % (p, lv), flush=True)
            elif len(p) < limit:
                todo += [p + '0', p + '1']
            else:
                print('%-18s out of step at the limit' % p, flush=True)
        print('left', len(todo), 'found', len(found), 'kraft', sum(2.0 ** -len(c) for c in found), '%.0f s' % (time.time() - t_start))
        print(json.dumps(found))
        return
    if cmd == 'tree':
        kind, k, pos, n = sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])
        limit = int(sys.argv[6]) if len(sys.argv) > 6 else 14
        lab = Lab(kind, k)
        t0 = lab.table(lab.base)
        band = [i for i in range(11)]
        print('code in place', lab.ext[pos:pos + n], flush=True)
        rest = lab.ext[pos + n:]
        head = lab.ext[:pos]
        todo = ['0', '1']
        found = {}
        t_start = time.time()
        while todo:
            p = todo.pop(0)
            o = lab.run(head + p + rest)
            if o is None:
                print('%-16s refused' % p, flush=True)
                if len(p) < limit:
                    todo += [p + '0', p + '1']
                continue
            t1 = lab.table(o)
            # in step when channel 1's sources, signs and powers came through as they were
            same = all(a[:3] == b[:3] for a, b in zip(t0[1], t1[1]))
            if same:
                found[p] = [round(float(rms_steps(a[-2] if len(a) == 6 else a[1], b[-2] if len(b) == 6 else b[1])), 2) if len(a) > 1 and len(b) > 1 else None for a, b in zip(t0[0] + t0[1], t1[0] + t1[1])]
                print('%-16s %s' % (p, found[p][:11]), flush=True)
            elif len(p) < limit:
                todo += [p + '0', p + '1']
            else:
                print('%-16s out of step at the limit' % p, flush=True)
        print('%d codewords, %.0f s' % (len(found), time.time() - t_start))
        print(json.dumps(found))


if __name__ == '__main__':
    main()
