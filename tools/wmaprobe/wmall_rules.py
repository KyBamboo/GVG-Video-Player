# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The rules src/wmall.c follows, measured from Windows (tools/wmaprobe).

  framing     Windows' encoder output: the packet header (a sequence number, a bit set when a seekable frame begins
              in the packet, a count of bits that finish the frame begun before), a frame's last bit, the settings
              the encoder sends, how often it sends them; and that its streams decode back to the input
  residues    the residue code's running sum: written with one rule, read back through Windows' decode (the LMS
              filter run forward over its output gives back the residues it read) and fitted: where the sum
              starts (the average sent, times 64), its mean and its update, for every average scale
  speed       the LMS update speed: candidate rules for the transient counter against Windows on whole frames,
              split frames, raw subframes, channels not coded and seekable subframes; and, without the 0x100
              option, which update values a speed change rescales
  arithmetic  wrapping and clipping: 32-bit sums at 24 bits, the rounding term at LMS scaling 0, 16-bit
              coefficients at 16 bits, the history clipped to 24 bits at 20, outputs clipped to the sample size
  lpc         LPC from impulses: the prediction, the fixed predictors a seekable subframe starts with, the
              history, its place among the filters, and that a later subframe's LPC runs over the frame's first
              n samples (n its length)
  mclms       how sent MCLMS coefficients are scaled
  limits      the largest settings Windows decodes (it loses the stream past them), the layouts it can't decode
              (subframes that differ between channels), and that it ignores start skips
Usage: wmall_rules.py framing|residues|speed|arithmetic|lpc|mclms|limits
"""
import itertools, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as w
import wmalllib as L
import wmall_model as M

F = 2048

def bits_of(b):
    return ''.join(format(x, '08b') for x in b)

def build(t, layouts, sub=None, lms=None, seek_kw=None, seed=4, scale=3):
    """Frames of random residues: layouts per frame, a seekable first subframe, sub(k, j, n, rng) extras."""
    rng = np.random.default_rng(seed)
    wr = L.Writer(t)
    frames, seeks = [], []
    for k, lens in enumerate(layouts):
        subs = []
        for j, n in enumerate(lens):
            kw = dict(res=L.random_residues(rng, t.channels, n, scale, 5), ave=[1] * t.channels)
            if (k, j) == (0, 0):
                kw['seek'] = L.settings(t.channels, **dict(dict(ac=None, inter=0,
                                        lms=[lms or [(16, 12, None)]] * t.channels), **(seek_kw or {})))
            if sub:
                kw.update(sub(k, j, n, rng))
            subs.append(kw)
        frames.append(wr.frame(lens, subs))
        seeks.append('seek' in subs[0])
    return L.pack(t, frames, seeks)

def same(t, data, decoder=M.Decoder):
    y = L.decode(t, data)
    z, nf = decoder(t.rate, t.channels, t.bits, t.codec_data, t.block_align).decode(data)
    return L.first_difference(y, z) is None

# ---------------------------------------------------------------------------

def framing():
    t = L.lossless(44100, 2, 16)
    x = w.signal(44100, 2, 6, seed=3) // 8  # several frames to a packet
    data, st = L.encode(t, x)
    A = t.block_align
    d = M.Decoder(t.rate, t.channels, t.bits, t.codec_data, A)
    hdr = 6 + d.L
    starts, seek = [], []
    orig = d.frame
    def frame(b):
        starts.append(b.pos)
        seek.append(None)
        return orig(b)
    d.frame = frame
    osub = d.subframe
    def subframe(b, n, off):
        if seek[-1] is None:
            seek[-1] = b.s[b.pos] == '1'
        return osub(b, n, off)
    d.subframe = subframe
    y, nf = d.decode(data)
    P = A * 8 - hdr
    flag_ok = 0
    for k in range(len(data) // A):
        flag = data[k * A] >> 3 & 1
        begin = [s for s, f in zip(starts, seek) if k * P <= s < (k + 1) * P]
        firsts = [f for s, f in zip(starts, seek) if k * P <= s < (k + 1) * P]
        flag_ok += flag == (bool(firsts) and firsts[0])
    print('%s: %d packets, %d frames; the packet bit says the first frame begun in it is seekable: %d of %d agree'
          % (t, len(data) // A, nf, flag_ok, len(data) // A))
    print('the model decodes the encoder output back to the input: %s; seekable frames: %d (every %.1f frames)' % (
        np.array_equal(y, x), sum(seek), nf / max(1, sum(seek))))
    s = bits_of(data[:16])[hdr:]
    print('the first frame starts %s: tiles, an 8-bit gain, no skip, then the settings Windows always sends:' % s[:7])
    print('  fixed filter order 1, scaling 6, coefficient 61; mid/side; one LMS filter of order 16, scaling 12 a'
          ' channel; average scale 5; quantiser step 1 (src/wmall.c reads them all from the stream)')

def residues():
    """Fit where the running sum starts, its mean and its update, against Windows."""
    t = L.Made(channels=2)
    def lms_residues(y, order, scaling, speed=16):
        f = M.Lms(order, scaling)
        out = []
        for v in y:
            rc = f.recent
            acc = sum(f.coefs[k] * f.prev[rc + k] for k in range(order))
            pred = ((1 << scaling) >> 1) + acc
            resid = int(v) - (pred >> scaling)
            s = M.sign(resid)
            for k in range(order):
                f.coefs[k] += s * f.upd[rc + k]
            if f.recent:
                f.recent -= 1
            else:
                f.prev[order:] = f.prev[:order]
                f.upd[order:] = f.upd[:order]
                f.recent = order - 1
            rc = f.recent
            f.prev[rc] = int(v)
            f.upd[rc] = M.sign(int(v)) * speed
            f.upd[rc + (order >> 4)] >>= 2
            f.upd[rc + (order >> 3)] >>= 1
            out.append(resid)
        return out
    def parse(bits, n, m, init, mean, update):
        b = M.Bits(bits)
        b.get(1)
        S = init(b.get(16), m)
        out = [b.sget(16)]
        for i in range(1, n):
            q = 0
            while b.get(1):
                q += 1
            if q >= 32:
                q += b.get(b.get(5) + 1)
            a = mean(S, m)
            r = q if a <= 1 else (q << M.ceil_log2(a)) + b.get(M.ceil_log2(a))
            S = update(S, r, m)
            out.append((r >> 1) ^ -(r & 1))
        return out
    inits = {'A<<6': lambda a, m: a << 6, 'A<<(m+1)': lambda a, m: a << (m + 1), 'A<<m': lambda a, m: a << m}
    means = {'(S+2^m)>>(m+1)': lambda S, m: (S + (1 << m)) >> (m + 1),
             '(S+2^m>>1)>>(m+1)': lambda S, m: (S + ((1 << m) >> 1)) >> (m + 1)}
    updates = {'S+r-(S>>m)': lambda S, r, m: S + r - (S >> m),
               'S+r-(S>>(m+1))': lambda S, r, m: S + r - (S >> (m + 1))}
    rng = np.random.default_rng(5)
    res0 = [0] + [int(v) for v in rng.integers(-40, 40, 60)] + [int(v) for v in rng.integers(-3, 3, 60)] + \
        [0] * (F - 121)
    score = {}
    cases = 0
    for m in range(1, 8):
        for A in (1, 3, 20):
            wr = L.Writer(t)
            seek = L.settings(2, movave=m, ac=None, inter=0, lms=[[(8, 12, None)]] * 2)
            f = wr.frame([F], [dict(seek=seek, res=[res0, [0] * F], ave=[A, 0], coded=[1, 0])])
            data = L.pack(t, [f], [True])
            y = L.decode(t, data)
            if not len(y):
                continue
            wr2 = L.Writer(t)
            wr2.tiles([F])
            wr2.put(0, 8)
            wr2.put(0, 1)
            wr2.settings(seek)
            wr2.put(0, 1); wr2.put(1, 1); wr2.put(0, 1); wr2.put(0, 1); wr2.put(0, 1)
            start = len(''.join(wr2.bits))
            got = lms_residues(y[:, 0], 8, 12)[:140]
            cases += 1
            for (ni, i), (nm, mm), (nu, u) in itertools.product(inits.items(), means.items(), updates.items()):
                try:
                    if parse(f[start:], 140, m, i, mm, u) == got:
                        score[(ni, nm, nu)] = score.get((ni, nm, nu), 0) + 1
                except EOFError:
                    pass
    best = [k for k, v in score.items() if v == cases]
    print('%d streams (average scales 1-7, averages 1, 3, 20); rules that fit all: %s' % (cases, best))
    print('src/wmall.c: the sum starts at the average << 6, mean (sum + 2^m) >> (m + 1), sum += r - (sum >> m)')
    print('(average scale 0 fits none: Windows parses it its own way, and its encoder writes 5)')

def counter_variant(clear_on_seek=True, raw_runs=False, uncoded_runs=False, tr_value='n/2'):
    """The transient counter under candidate rules: a seekable subframe clears every channel's (a coded channel's
    filters then set it to n), or sets every channel's to n; raw subframes and channels not coded leave it, or run
    it down by n."""
    class V(M.Decoder):
        def subframe(self, b, n, off):
            self.cur_n, self.cur_seek = n, b.s[b.pos] == '1'
            return super().subframe(b, n, off)
        def cascade(self, c, r, seekable, tr, pos):
            n = len(r)
            cnt = n if seekable else self.counter[c]
            speeds = []
            for i in range(n):
                if tr and i == pos:
                    cnt = max(cnt, n // 2 if tr_value == 'n/2' else self.F // 2)
                speeds.append(16 if cnt > 0 else 8)
                cnt = max(0, cnt - 1)
            self.counter[c] = cnt
            for f in reversed(self.lms[c]):
                self.lms_run(f, r, speeds)
        def count_down(self, n, raw, coded):
            for c in range(self.nch):
                if not raw and coded[c]:
                    continue  # its filters ran
                if self.cur_seek and not clear_on_seek:
                    self.counter[c] = n
                if raw and raw_runs or not raw and not coded[c] and uncoded_runs:
                    self.counter[c] = max(0, self.counter[c] - n)
    return V

def speed():
    tr = lambda nch, p: [(1, p)] * nch
    def mk(nch, layout, kws, flags=0x1a1, lms=None):
        t = L.Made(channels=nch, flags=flags)
        def sub(k, j, n, rng):
            e = dict(kws.get((k, j), {}))
            if e.pop('seekable', False):
                e['seek'] = L.settings(nch, ac=None, inter=0, lms=[lms or [(16, 12, None)]] * nch)
            if e.get('raw'):
                e['res'] = [[int(v) for v in rng.integers(-99, 99, n)] for _ in range(nch)]
            return e
        return t, build(t, layout, sub, lms)
    cases = {
        'whole frames, transient at 300': mk(1, [[F]] * 3, {(1, 0): dict(transient=tr(1, 300))}),
        'whole frames, transient at 1500 (runs on)': mk(1, [[F]] * 3, {(1, 0): dict(transient=tr(1, 1500))}),
        '512 1536, transients': mk(1, [[F], [512, 1536], [F]], {(1, 0): dict(transient=tr(1, 100)),
                                                                (1, 1): dict(transient=tr(1, 900))}),
        'seekable 1024 then 1024': mk(1, [[1024, 1024], [F]], {}),
        'counter into a channel not coded': mk(1, [[128, 128, 512, 1280], [F]],
                                               {(0, 1): dict(transient=tr(1, 117)), (0, 2): dict(coded=[0])}),
        'counter into a raw subframe': mk(1, [[128, 128, 512, 1280], [F]],
                                          {(0, 1): dict(transient=tr(1, 117)), (0, 2): dict(raw=1)}),
        'seekable raw, counter running': mk(1, [[128, 128, 512, 1280], [F]],
                                            {(0, 1): dict(transient=tr(1, 117)), (0, 2): dict(seekable=1, raw=1)}),
        'seekable with a channel not coded': mk(2, [[F], [F], [F]], {(1, 0): dict(seekable=1, coded=[0, 1]),
                                                                     (2, 0): dict(transient=[(0, 0), (1, 900)])}),
    }
    rules = {}
    for clear, rr, ur, tv in itertools.product((True, False), (False, True), (False, True), ('n/2', 'F/2')):
        name = '%s at a seekable subframe; a transient sets %s; %s%s' % (
            "every counter cleared (a coded channel's set to n)" if clear else 'every counter set to n', tv,
            'runs down in raw' if rr else 'stands still in raw', ', runs down when not coded' if ur else '')
        rules[name] = counter_variant(clear, rr, ur, tv)
    fits = {k: 0 for k in rules}
    ys = {name: L.decode(t, data) for name, (t, data) in cases.items()}
    for rn, V in rules.items():
        for name, (t, data) in cases.items():
            z, nf = V(t.rate, t.channels, t.bits, t.codec_data, t.block_align).decode(data)
            fits[rn] += np.array_equal(z, ys[name])
    for rn, k in sorted(fits.items(), key=lambda kv: -kv[1])[:4]:
        print('%d of %d: %s' % (k, len(cases), rn))
    print("src/wmall.c's: a seekable subframe clears every counter and sets a coded channel's to its length; a"
          ' transient sets it to at least half its subframe; it runs down only where the filters run')
    # without 0x100: which update values a speed change rescales
    for flags in (0x0a1, 0x1a1):
        t, data = mk(1, [[128, 128, 512, 1280], [512, 1536]], {(0, 1): dict(transient=tr(1, 117)),
                                                               (0, 3): dict(transient=tr(1, 31))}, flags=flags,
                     lms=[(16, 7, None), (64, 9, None)])
        print('options 0x%03x: the model (rescaling the %s update values) %s Windows' % (
            flags, 'first' if not flags & 0x100 else "current window's", 'matches' if same(t, data) else 'differs from'))

def arithmetic():
    cases = [('24-bit, LMS order 16: 32-bit sums', L.Made(bits=24), dict(lms=[(16, 12, None)]), 3000),
             ('16-bit, LMS scaling 0: rounding term 2^31', L.Made(), dict(lms=[(8, 0, None)]), 2),
             ('16-bit, 4 LMS of order 64, scaling 1: coefficients wrap at 16 bits', L.Made(),
              dict(lms=[(64, 1, None)] * 4), 6),
             ('20-bit, order 256, scaling 2: history clipped to 24 bits, output to 20', L.Made(bits=20),
              dict(lms=[(256, 2, None)]), 60)]
    for name, t, kw, scale in cases:
        data = build(t, [[F]] * 3, lms=kw['lms'], scale=scale)
        print('%-72s %s' % (name, 'the model matches Windows' if same(t, data) else 'DIFFERS'))

def lpc():
    t = L.Made(channels=1)
    def imp(lens, lpcs, imps, seeks=((0, 0),), nframes=1):
        def sub(k, j, n, rng):
            r = [0] * n
            for p, v in imps.get((k, j), []):
                r[p] = v
            e = dict(res=[r], ave=[0])
            if (k, j) in lpcs:
                o, sc, c = lpcs[(k, j)]
                e['lpc'] = (o, sc, 2, [c])
            if (k, j) in seeks and (k, j) != (0, 0):
                e['seek'] = L.settings(1, ac=None, inter=0, lms=[[(8, 12, None)]])
            return e
        data = build(t, [lens] * nframes, sub, lms=[(8, 12, None)])
        return L.decode(t, data)[:, 0], data
    y, _ = imp([F], {(0, 0): (1, 8, [128])}, {(0, 0): [(0, 1000)]})
    print('order 1, coefficient 128 / 2^8, an impulse of 1000: %s (x -= (c x[-1]) >> scaling)' % y[:6].tolist())
    y, _ = imp([F], {(0, 0): (4, 8, [0] * 4)}, {(0, 0): [(0, 1000), (1, 7), (2, 3), (3, -2), (4, 5)]})
    print('order 4, coefficients 0, residues 1000 7 3 -2 5: %s (a seekable subframe: none, x[-1], 2x[-1] - x[-2]'
          ' until order samples)' % y[:6].tolist())
    y, _ = imp([F], {(0, 0): (2, 8, [128, 64]), (1, 0): (2, 8, [128, 64])},
               {(0, 0): [(F - 3, 300), (F - 1, 50)], (1, 0): [(0, 100)]}, nframes=2)
    print('two frames with LPC: the second starts %s (its history the first one\'s last samples)' % y[F:F + 4].tolist())
    for lens, lp, imps, what in [
            ([512, 1536], {(0, 1): (1, 8, [-256])}, {(0, 0): [(100, 1000), (300, 500), (510, 300), (511, 50)]},
             '512 1536, an integrating LPC (-1) in the second: it starts at the sum of the first subframe, 1850'),
            ([1024, 1024], {(0, 1): (1, 8, [128])}, {(0, 1): [(0, 100), (700, 400)]},
             '1024 1024, LPC in the second: nothing (its frame range [0, 1024) has none of it)')]:
        y, data = imp(lens, lp, imps)
        print('%s: %s; the model %s' % (what, y[lens[0]:lens[0] + 3].tolist(),
                                        'matches' if same(t, data) else 'DIFFERS'))
    # its place among the filters
    t2 = L.Made()
    def lpc_kw(k, j, n, rng):
        o = int(rng.integers(1, 6))
        return dict(lpc=(o, 9, 2, [[int(v) for v in rng.integers(-200, 200, o)] for _ in range(2)]))
    for name, kw in [('fixed filter and mid/side', {}), ('quantiser step 3', dict(quant=3)),
                     ('MCLMS', dict(mclms=dict(order=2, scaling=8)))]:
        data = build(t2, [[F]] * 4, lpc_kw, seek_kw=dict(dict(ac=(1, 6, [61]), inter=1), **kw), scale=2)
        print('LPC last (after the quantiser step, before the shift), with %s: the model %s' % (
            name, 'matches' if same(t2, data) else 'DIFFERS'))

def mclms():
    t = L.Made()
    rng = np.random.default_rng(9)
    for order, scaling, nb in [(2, 8, 4), (4, 10, 6), (6, 12, 3), (2, 3, 2)]:
        coefs = [int(v) for v in rng.integers(-(1 << (nb - 1)), 1 << (nb - 1), order * 4)]
        cross = [int(rng.integers(-(1 << (nb - 1)), 1 << (nb - 1)))]
        data = build(t, [[F]] * 2, seek_kw=dict(mclms=dict(order=order, scaling=scaling, send=(nb, coefs, cross))),
                     scale=2)
        print('MCLMS order %d, scaling %d, %d-bit coefficients (signed, << scaling + 2 - bits): the model %s' % (
            order, scaling, nb, 'matches' if same(t, data) else 'DIFFERS'))

def limits():
    def takes(t, **kw):
        data = build(t, [[F]] * 2, seek_kw=kw, scale=1)
        return len(L.decode(t, data)) > 0
    t = L.Made()
    print('quantiser step:', [(q, takes(t, quant=q)) for q in (127, 128, 129, 200)])
    print('fixed filter order (scaling 6):', [(o, takes(t, ac=(o, 6, [2] * o))) for o in (3, 4, 5)])
    print('fixed filter scaling:', [(s, takes(t, ac=(1, s, [1]))) for s in (11, 12, 13)])
    print('LMS scaling:', [(s, takes(t, lms=[[(16, s, None)]] * 2)) for s in (11, 12, 13)])
    print('LMS order:', [(o, takes(t, lms=[[(o, 12, None)]] * 2)) for o in (128, 256, 512)])
    print('LMS filters a channel:', [(n, takes(t, lms=[[(8, 12, None)] * n] * 2)) for n in (3, 4, 5)])
    print('subframes that differ between channels: Windows loses the stream from there (src/wmall.c refuses the'
          ' frame and waits for a seekable one)')
    t3 = L.Made()
    wr = L.Writer(t3)
    rng = np.random.default_rng(2)
    frames = [wr.frame([F], [dict(seek=L.settings(2), res=L.random_residues(rng, 2, F), ave=[1, 1])], skip=(300, 700))]
    data = L.pack(t3, frames, [True])
    print('a frame with a start skip of 300 and an end skip of 700: Windows gives %d samples (F - 700: the start'
          ' skip ignored)' % len(L.decode(t3, data)))

if __name__ == '__main__':
    what = sys.argv[1] if len(sys.argv) > 1 else ''
    funcs = {'framing': framing, 'residues': residues, 'speed': speed, 'arithmetic': arithmetic, 'lpc': lpc,
             'mclms': mclms, 'limits': limits}
    if what not in funcs:
        sys.exit(__doc__)
    funcs[what]()
