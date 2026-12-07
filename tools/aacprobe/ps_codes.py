# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The parametric stereo codes, walked codeword by codeword through Windows' decoder (as sbr_codes.py walks SBR's).

Every stream is a mono core of noise with HE-AAC v2 signalled and SBR of one band (start values only), its PS data
holding the value under test: IID values set the level of left against right, ICC values their correlation, both
per parameter band, so a value of the first band and the second shows in the output. P is taken to be a codeword
of value v when Windows decodes a stream coding a value as P and GVG's decoder, given P as v (src/ps.c's probe
hook), puts out the same two channels, and no neighbouring value does.

Windows' decoder takes a stream whose parametric stereo starts with fine IID for plain AAC, but takes fine IID
after coarse: the fine tables' streams start with LEAD frames of coarse IID.

  python ps_codes.py TABLE | all | --check      as sbr_codes.py (names as in pstables.py)

Needs build/aacoracle.dll and build/aactest.dll (build.bat).
"""
import json, os, sys, time
import numpy as np
import aaclib as A
import sbrlib as S
from pstables import CODES

DATA = os.path.join(A.HERE, 'data', 'ps_codes.json')
RATE = 22050
FS = 2 * RATE
INDEX = {name: i for i, (name, lo, n) in enumerate(CODES)}
LO = {name: lo for name, lo, n in CODES}
SIZE = {name: n for name, lo, n in CODES}
ORDER = ['iid_df', 'iid_dt', 'iid_df_fine', 'iid_dt_fine', 'icc_df', 'icc_dt']
NFR = 8
LEAD = 2  # coarse frames before fine ones
HEADER = S.Header(amp_res=1, start=3, stop=14, xover=4, freq_scale=0, alter=1, noise_bands=0)

_core = None

def core():
    global _core
    if _core is None:
        rng = np.random.default_rng(7)
        _core = A.spectra(rng.standard_normal(NFR * 1024) * 2000)[:NFR]
    return _core

def ps_data(iid_mode=None, icc_mode=None, nenv=1, iid=(), icc=(), frame_class=0, ext=False):
    """ps_data() with a header: iid / icc as (dt, bits) per envelope; frame class 1 sends the borders (evenly
    spread); ext adds an empty extension (its count, 0)."""
    s = '1'
    s += ('1' + A.ub(iid_mode, 3)) if iid_mode is not None else '0'
    s += ('1' + A.ub(icc_mode, 3)) if icc_mode is not None else '0'
    s += A.ub(ext, 1)
    if frame_class:
        s += '1' + A.ub(nenv - 1, 2) + ''.join(A.ub((e + 1) * 32 // nenv - 1, 5) for e in range(nenv))
    else:
        s += '0' + A.ub({0: 0, 1: 1, 2: 2, 4: 3}[nenv], 2)
    for dt, bits in iid:
        s += A.ub(dt, 1) + bits
    for dt, bits in icc:
        s += A.ub(dt, 1) + bits
    if ext:
        s += '0000'
    return s

def aligned(iid_mode=None, icc_mode=None, nenv=1, iid=(), icc=()):
    """ps_data() laid out to end on the last bit of its SBR extension (with the 2-bit extension id, a whole number
    of bytes): a reading that takes a bit more than written then runs past the end, which both decoders refuse.
    The length is set by sending the borders, an empty extension, and the other parameter set at all zeros."""
    for extra in (False, True):
        for fc in (0, 1):
            for ext in (False, True):
                i, c, im, cm = list(iid), list(icc), iid_mode, icc_mode
                if extra and im is None:
                    im, i = 0, [(0, '0' * 10)] * nenv
                elif extra and cm is None:
                    cm, c = 0, [(0, '0' * 10)] * nenv
                elif extra:
                    continue
                ps = ps_data(im, cm, nenv, i, c, fc, ext)
                if (2 + len(ps)) % 8 == 0:
                    return ps
    raise ValueError('no layout')

def units_for(ps, lead=None):
    """The access units, each with ps (the first LEAD with lead instead, if given)."""
    def unit(i, q):
        fr = dict(cls=0, env=1, res=[0], df_env=[0], df_noise=[0], invf=[0], env_bits=[A.ub(30, 7)],
                  noise_bits=[A.ub(20, 5)], harm=None, ext=[(2, lead if lead and i < LEAD else ps)])
        return A.access_unit([q], A.RATES.index(RATE), S.extension(HEADER, S.sce(fr)))
    return [unit(i, q) for i, q in enumerate(core())]

def coarse_lead(known, a=0):
    """Coarse IID frames, band 0 at a and the rest the same."""
    code = next(c for c, v in known['iid_df'].items() if v == a)
    zero = next(c for c, v in known['iid_df'].items() if v == 0)
    return aligned(iid_mode=0, nenv=1, iid=[(0, code + zero * 9)])

class Table:
    def __init__(self, name, known):
        self.name, self.known = name, known
        self.lo, self.size = LO[name], SIZE[name]
        self.hi = self.lo + self.size - 1
        self.time = '_dt' in name
        self.icc = name.startswith('icc')
        self.fine = name.endswith('fine')
        self.lim = (0, 7) if self.icc else (-15, 15) if self.fine else (-7, 7)  # the values' own range
        self.failed = set()  # (P, start) pairs already tried in vain
        self.whole = set()   # whole codewords whose values are not known yet

    def code(self, table, value):
        return next((c for c, v in self.known[table].items() if v == value), None)

    def starts(self):
        """First values to step from, so that steps of either sign stay within the values' range: 0 and the
        values furthest from it that the frequency direction's code has so far."""
        df = 'icc_df' if self.icc else ('iid_df_fine' if self.fine else 'iid_df')
        lim = self.lim
        have = [v for v in self.known.get(df, {}).values() if lim[0] <= v <= lim[1]]
        return sorted({0, min(have, default=0), max(have, default=0)}, key=abs)

    def stream(self, P, K, a):
        """Ten bands: band 0 at a (coded in frequency), band 1 at a + P's value, the rest following the trailer K
        (P itself while there is no trailer yet: then a is 0)."""
        mode = 3 if self.fine else 0
        df = 'icc_df' if self.icc else ('iid_df_fine' if self.fine else 'iid_df')
        if K is None and (a != 0 or self.time):
            return None
        first = self.code(df, a)
        if first is None:
            return None
        # ICC is tried at band 5 of 10 (QMF bands 7-8): the decorrelation of QMF bands 0-1 is not yet Windows'
        at = 5 if self.icc else 1
        zero = self.code(df, 0)
        if not self.time:
            bits = P * 10 if K is None else first + zero * (at - 1) + P + K * (9 - at)
            env, nenv = [(0, bits)], 1
        else:
            env = [(0, first + zero * 9), (1, K * at + P + K * (9 - at))]
            nenv = 2
        ps = aligned(icc_mode=0, nenv=nenv, icc=env) if self.icc else aligned(iid_mode=mode, nenv=nenv, iid=env)
        return units_for(ps, coarse_lead(self.known) if self.fine else None)

def cfg():
    return A.asc(RATE, 1, sbr=True, ps=True, signal='explicit')

def windows(units):
    pcm, rate = A.mf_decode(cfg(), RATE, 1, units)
    return pcm if rate == FS and pcm.shape[1] == 2 and len(pcm) >= (NFR - 1) * 2048 else None

def gvg(units):
    pcm, rate, dmg = A.ours(cfg(), units)
    return pcm if rate == FS and pcm.shape[1] == 2 and not dmg and len(pcm) >= (NFR - 1) * 2048 else None

def install(table, codes):
    A.set_ps_code(INDEX[table], LO[table], codes)

def snr(a, b, low=0):
    """The worst frame's SNR (from frame 2 on, each against its own energy): a quiet frame counts as much as a
    loud one. With low, only above that many QMF bands (of 64)."""
    n = min(len(a), len(b))
    a, b = a[:n].astype(float), b[:n].astype(float)
    worst = 200.0
    for i in range(2 * 2048, n - 2047, 2048):
        if low:  # (a Hann window: the low bands' differences don't leak up)
            win = np.hanning(2048)[:, None] if a.ndim > 1 else np.hanning(2048)
            A_ = np.fft.rfft(a[i:i + 2048] * win, axis=0)[low * 16:]
            B_ = np.fft.rfft(b[i:i + 2048] * win, axis=0)[low * 16:]
            sig, err = (np.abs(A_) ** 2).sum(), (np.abs(A_ - B_) ** 2).sum()
        else:
            sig, err = (a[i:i + 2048] ** 2).sum(), ((a[i:i + 2048] - b[i:i + 2048]) ** 2).sum()
        if sig > 1e-20 and err > 0:
            worst = min(worst, 10 * np.log10(sig / err))
    return worst

def value_of(tab, P, K):
    """P's value, or None; tab.whole gets P when P is a whole codeword whose value no start so far can tell (its
    step lands outside the values' range, where the decoders clamp, or on a value already taken)."""
    codes = tab.known[tab.name]
    if K is not None and (P in codes or any(c.startswith(P) or P.startswith(c) for c in codes)):
        return None
    for a in tab.starts():
        if (P, a) in tab.failed:
            continue
        units = tab.stream(P, K, a)
        if units is None:
            continue
        tab.failed.add((P, a))  # (a codeword found is not tried again anyway)
        w = windows(units)
        if w is None:
            continue
        out = {}

        def ours(v):
            if v not in out:
                install(tab.name, {P: v} if K is None else dict(codes, **{P: v}))
                out[v] = gvg(units)
            return out[v]
        taken = set(codes.values()) if K is not None else set()  # each value has one codeword
        # only steps that land inside the values' range from a (beyond it the decoders clamp: no telling them apart)
        reach = range(max(tab.lo, tab.lim[0] - a), min(tab.hi, tab.lim[1] - a) + 1)
        cands = sorted((v for v in reach if v not in taken), key=abs)
        low = 4 if tab.icc else 0  # (above QMF band 3 for ICC: see Table.stream)
        # the best value (a neighbour can come within 70 dB: where the two clamp in some bands)
        best = max(((snr(w, ours(v), low), v) for v in cands if ours(v) is not None), default=(-100, None))
        found = best[1] if best[0] > 60 else None
        if found is None:
            if K is not None and any(ours(v) is not None and snr(w, ours(v), low) > 60
                                     for v in range(tab.lo, tab.hi + 1) if v not in cands):
                tab.whole.add(P)  # a whole codeword (it reads as one): no deeper
            continue
        rivals = [snr(w, ours(v), low) if ours(v) is not None else -100 for v in (found - 1, found + 1)
                  if tab.lo <= v <= tab.hi]
        if max(rivals, default=-100) < snr(w, ours(found), low) - 30:
            install(tab.name, codes)
            return found
    install(tab.name, codes)
    return None

def zero_code(tab):
    """A fine table's codeword for 0: of '0' and '1', the one that, every band coded with it after coarse frames
    with the left far louder (IID +7), leaves the channels equal in Windows' output. (A misreading is an error,
    after which Windows holds the last values: the left stays louder.) The time direction's steps from an
    envelope at 0."""
    for c in ('0', '1'):
        if tab.time:
            env = [(0, tab.code('iid_df_fine', 0) * 10), (1, c * 10)]
        else:
            env = [(0, c * 10)]
        w = windows(units_for(aligned(iid_mode=3, nenv=len(env), iid=env), coarse_lead(tab.known, 7)))
        if w is None:
            continue
        frames = [w[i:i + 2048] for i in range((LEAD + 1) * 2048, len(w) - 2047, 2048)]
        if max(abs(10 * np.log10(((f[:, 0] ** 2).mean() + 1e-20) / ((f[:, 1] ** 2).mean() + 1e-20)))
               for f in frames) < 0.5:
            return c
    raise ValueError('%s: no one-bit codeword for 0' % tab.name)

def walk(name, known, verbose=True):
    t0 = time.time()
    known[name] = {}
    tab = Table(name, known)
    for t, c in known.items():
        if t != name:
            install(t, c)
    for t in ('iid_df', 'icc_df'):  # aligned() may send the other set's parameters at all zeros
        if t != name and t not in known:
            install(t, {'0': 0})
    # The codeword for 0 is taken to be '0' (a frame coding every band as '0' leaves the channels equal in
    # Windows' output): a stream of only one code cannot tell 0 from a value out of range, which leaves them
    # equal too. Every codeword found after it is tested with '0's after it, so a wrong guess finds none.
    # The fine tables' is found (see zero_code).
    K = zero_code(tab) if tab.fine else '0'
    known[name][K] = 0
    install(name, known[name])
    tests, before = 0, -1
    while len(known[name]) != before:  # again while codewords turn up: new ones give new start values
      before = len(known[name])
      # no deeper than a little past the longest codeword so far: the subtrees of codewords for values out of
      # reach from every start so far would otherwise be searched to the end, at seconds a test
      depth = min(22, max(len(c) for c in known[name]) + 4)
      stack = ['0', '1']
      while stack:
          P = stack.pop()
          codes = known[name]
          if P in codes or any(P.startswith(c) for c in codes):
              continue
          if sum(2.0 ** -len(c) for c in codes if c.startswith(P)) >= 2.0 ** -len(P):
              continue
          tests += 1
          v = value_of(tab, P, K) if not any(c.startswith(P) for c in codes) else None
          if v is not None:
              codes[P] = v
              tab.whole.discard(P)
              install(name, codes)
              if verbose:
                  print('  %s = %d (%d codewords, %.0f s)' % (P, v, len(codes), time.time() - t0), flush=True)
              continue
          if P in tab.whole:
              continue
          if len(P) < depth:
              stack += [P + '1', P + '0']
    codes = known[name]
    vals = sorted(codes.values())
    if verbose:
        print('%s: %d codewords (values %d..%d, %d of %d), kraft %.6f, %d tests, %.0f s' % (
            name, len(codes), vals[0], vals[-1], len(set(vals)), tab.size, sum(2.0 ** -len(c) for c in codes),
            tests, time.time() - t0), flush=True)
    return codes

def save(known):
    out = {t: {'codes': [next(c for c, v in known[t].items() if v == x) for x in range(LO[t], LO[t] + SIZE[t])],
               'source': 'walked through Windows (tools/aacprobe/ps_codes.py)'}
           for t in known if len(known[t]) == SIZE[t] and len(set(known[t].values())) == SIZE[t]}
    old = json.load(open(DATA)) if os.path.exists(DATA) else {}
    old.update(out)
    json.dump(old, open(DATA, 'w'), indent=1)
    print('saved', ', '.join(out))

def load():
    if not os.path.exists(DATA):
        return {}
    d = json.load(open(DATA))
    return {t: {c: i + LO[t] for i, c in enumerate(d[t]['codes'])} for t in d}

if __name__ == '__main__':
    args = sys.argv[1:]
    if not args:
        sys.exit(__doc__)
    if args[0] == '--check':
        saved, known, bad = load(), {}, 0
        for t in ORDER:
            walk(t, known)
            if known[t] != saved.get(t):
                print('  differs from data/ps_codes.json')
                bad += 1
        sys.exit(1 if bad else print('all match data/ps_codes.json'))
    known = load()
    for t in (ORDER if args[0] == 'all' else args):
        walk(t, known)
        save(known)
