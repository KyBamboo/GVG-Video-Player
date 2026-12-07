# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The SBR envelope and noise codes, walked codeword by codeword through Windows' decoder.

Every stream (its SBR data padded with 1s, so that a misread running past the data shows) has a silent core and
five SBR bands of one subband each (a linear master table without alter scale),
each with a sinusoid, so the output is the sum of one tone per band at a level set by that band's envelope value;
the noise codes are walked with the sinusoids off, the output then being the noise floor itself. A bit string P is
taken to be a codeword of value v when Windows decodes a stream that codes one value as P (followed by known
codewords) and GVG's decoder, given P as v (src/sbr.c's probe hook, build/aactest.dll), puts out the same signal.
The walk goes down the code tree from the root: a string that is no codeword is extended by a 0 and by a 1, until
the codewords found fill the tree (their 2^-length sum to 1).

  python sbr_codes.py TABLE         walk one table (names as in sbrtables.py) and save it in data/sbr_codes.json
  python sbr_codes.py all           all ten, each with the tables it needs walked before it
  python sbr_codes.py --check       walk all ten afresh and compare them with data/sbr_codes.json

A table's walk needs the tables before it in ORDER (the time-direction codes are tested against an envelope coded
in frequency, the noise codes after flat envelopes). Needs build/aacoracle.dll and build/aactest.dll (build.bat).
"""
import json, os, sys, time
import numpy as np
import aaclib as A
import sbrlib as S
from sbrtables import CODES

DATA = os.path.join(A.HERE, 'data', 'sbr_codes.json')
RATE = 22050
FS = 2 * RATE
SILENT = (np.zeros(1024, dtype=int), 0)
INDEX = {name: i for i, (name, lav) in enumerate(CODES)}
LAV = dict(CODES)
ORDER = ['f_env_1_5dB', 't_env_1_5dB', 'f_env_3_0dB', 't_env_3_0dB', 'f_env_bal_1_5dB', 't_env_bal_1_5dB',
         'f_env_bal_3_0dB', 't_env_bal_3_0dB', 't_noise_3_0dB', 't_noise_bal_3_0dB']
NFR = 8

def header(amp_res, noise_bands=0):
    # k0 8, k2 16: eight master bands of one subband each; crossover band 3: five high bands, subbands 11-15
    return S.Header(amp_res=amp_res, start=0, stop=14, xover=3, freq_scale=0, alter=0, noise_bands=noise_bands,
                    lim_bands=0)

# Sinusoids: in frequency the band under test is band 1 (band 0 holds the start value; its tone off, so that a
# loud or quiet band 0 hides nothing), in time band 0 alone (the others follow the trailer)
FREQ_TONES, TIME_TONES = [0, 1, 1, 1, 1], [1, 0, 0, 0, 0]

def frame(nenv, env_bits, noise_bits, df_env, df_noise, harm=FREQ_TONES, nq=1):
    return dict(cls=0, env=nenv, res=[1], df_env=df_env, df_noise=df_noise, invf=[0] * nq, env_bits=env_bits,
                noise_bits=noise_bits, harm=harm)

def transient(env_bits, noise_bits, df_env, harm):
    """A FIXVAR frame of two envelopes (time slots 0-8, 8-16) whose second is the transient one: a sinusoid not in
    the frame before starts there, so the tone shows the second envelope's level alone."""
    return dict(cls=1, var1=0, rel1=[8], ptr=2, res=[1, 1], df_env=df_env, df_noise=[0, 0], invf=[0],
                env_bits=env_bits, noise_bits=noise_bits, harm=harm)

class Table:
    """How to test codewords of one table: stream(P, trailer, start) gives the access units of a stream whose value
    under test is coded as P, followed by the trailer codewords where the syntax wants more."""

    def __init__(self, name, known):
        self.name = name
        self.lav = LAV[name]
        self.known = known  # {table: {code: value}} walked so far, this one included
        self.time = name.startswith('t_')
        self.balance = '_bal_' in name
        self.noise = 'noise' in name
        self.amp_res = 0 if name.endswith('1_5dB') else 1
        self.channels = 2 if self.balance else 1

    def zero(self, table):
        """The codeword for 0 of an already walked table."""
        return self.code(table, 0)

    def code(self, table, value):
        return next(c for c, v in self.known[table].items() if v == value)

    def starts(self):
        """Start values to try: the middle, then each end of what Windows accepts, for the large steps (noise floors
        it keeps within 0-35; a start is 5 bits)."""
        if self.noise:
            return (6, 0, 12) if self.balance else (15, 0, 31)
        if self.balance:
            return (12, 0, 24) if self.amp_res == 0 else (6, 0, 12)
        return (35, 0, 70) if self.amp_res == 0 else (17, 0, 35)

    def stream(self, P, K, s0):
        n = self.name
        f15, f30 = 'f_env_1_5dB', 'f_env_3_0dB'
        if not self.balance and not self.noise:
            sb = 7 if self.amp_res == 0 else 6
            if not self.time:
                env = A.ub(s0, sb) + P + K * 3
                nenv = 1 if self.amp_res == 0 else 2
                fr = frame(nenv, [env] * nenv, [A.ub(30, 5)] * nenv, [0] * nenv, [0] * nenv)
                frames = [fr] * NFR
            else:
                # frames alternate: two flat envelopes without sinusoids, then a flat envelope in frequency and P in
                # time after it, a sinusoid in band 0 starting in the second
                flat = A.ub(s0, sb) + self.zero(f15 if self.amp_res == 0 else f30) * 4
                off = frame(2, [flat, flat], [A.ub(30, 5)] * 2, [0, 0], [0, 0], None)
                test = transient([flat, P + K * 4], [A.ub(30, 5)] * 2, [0, 1], TIME_TONES)
                frames = [off if i % 2 == 0 else test for i in range(NFR)]
            h = header(self.amp_res)
            return [A.access_unit([SILENT], A.RATES.index(RATE), S.extension(h, S.sce(f)), pad='1') for f in frames]
        if self.noise and not self.balance:
            # no sinusoids; noise floors over two noise bands (subband 11, subbands 12-15), floor 0 in frequency,
            # floor 1 with P in time; envelope 0 quiet, envelope 1 loud, and noise band 1 at the quietest floor,
            # so that the output is mostly noise band 0 in envelope 1
            env = [A.ub(0, 6) + self.zero(f30) * 4, A.ub(30, 6) + self.zero(f30) * 4]
            fr = frame(2, env, [A.ub(s0, 5) + self.code(f30, 30 - s0), P + K], [0, 0], [0, 1], harm=None, nq=2)
            h = header(1, noise_bands=3)
            return [A.access_unit([SILENT], A.RATES.index(RATE), S.extension(h, S.sce(fr)), pad='1')] * NFR
        # balance codes: a coupled pair, channel 1 carrying the balance values under test
        fb15, fb30 = 'f_env_bal_1_5dB', 'f_env_bal_3_0dB'
        if self.noise:
            # as the noise floor walk, the floors of channel 1 (balance) holding P: noise band 0 loud in envelope 1
            lvl = [A.ub(0, 6) + self.zero(f30) * 4, A.ub(30, 6) + self.zero(f30) * 4]
            q0 = A.ub(0, 5) + self.code(f30, 30)
            f0 = frame(2, lvl, [q0, q0], [0, 0], [0, 0], harm=None, nq=2)
            bal = [A.ub(6, 5) + self.zero(fb30) * 4] * 2
            f1 = frame(2, bal, [A.ub(s0, 5) + self.code(fb30, 6 - s0), P + K], [0, 0], [0, 1], harm=None, nq=2)
            pl = S.extension(header(1, noise_bands=3), S.cpe(f0, f1, coupling=True))
            return [A.access_unit([SILENT, SILENT], A.RATES.index(RATE), pl, pad='1')] * NFR
        nenv = 1 if self.amp_res == 0 else 2
        sb, bsb = (7, 6) if self.amp_res == 0 else (6, 5)
        level = A.ub(30 if self.amp_res == 0 else 15, sb) + self.zero(f15 if self.amp_res == 0 else f30) * 4
        hd = header(self.amp_res)
        if not self.time:
            def pair(env1, df1):
                f0 = frame(nenv, [level] * nenv, [A.ub(30, 5)] * nenv, [0] * nenv, [0] * nenv, FREQ_TONES)
                f1 = frame(nenv, env1, [A.ub(6, 5)] * nenv, df1, [0] * nenv, FREQ_TONES)
                return S.extension(hd, S.cpe(f0, f1, coupling=True))
            payloads = [pair([A.ub(s0, bsb) + P + K * 3] * nenv, [0] * nenv)] * NFR
        else:
            # as the time walk above, in channel 1's balance values (the pair shares the grid)
            flat = A.ub(s0, bsb) + self.zero(fb15 if self.amp_res == 0 else fb30) * 4
            off0 = frame(2, [level] * 2, [A.ub(30, 5)] * 2, [0, 0], [0, 0], None)
            off1 = frame(2, [flat] * 2, [A.ub(6, 5)] * 2, [0, 0], [0, 0], None)
            test0 = transient([level] * 2, [A.ub(30, 5)] * 2, [0, 0], TIME_TONES)
            test1 = transient([flat, P + K * 4], [A.ub(6, 5)] * 2, [0, 1], TIME_TONES)
            payloads = [S.extension(hd, S.cpe(off0, off1, coupling=True)) if i % 2 == 0 else
                        S.extension(hd, S.cpe(test0, test1, coupling=True)) for i in range(NFR)]
        return [A.access_unit([SILENT, SILENT], A.RATES.index(RATE), p, pad='1') for p in payloads]

def cfg(channels):
    return A.asc(RATE, channels, sbr=True, signal='explicit')

def windows(units, channels):
    pcm, rate = A.mf_decode(cfg(channels), RATE, channels, units)
    if rate != FS or len(pcm) < (NFR - 1) * 2048 or not np.any(pcm):
        return None
    return pcm[:, :channels] if pcm.shape[1] >= channels else None

def gvg(units, channels):
    pcm, rate, dmg = A.ours(cfg(channels), units)
    return pcm if rate == FS and not dmg else None

def install(known):
    for t, codes in known.items():
        A.set_code(INDEX[t], LAV[t], codes)

def matches(a, b, floor=60):
    n = min(len(a), len(b))
    if n < (NFR - 1) * 2048:
        return False
    a, b = a[:n].astype(float), b[:n].astype(float)
    err = ((a - b) ** 2).sum()
    return err == 0 or 10 * np.log10((a ** 2).sum() / err) > floor

def feature(tab, pcm):
    """A level the value under test moves: the output's energy (for balance values the second channel's over the
    first's), in dB."""
    seg = pcm[2 * 2048:].astype(float)
    if tab.balance:
        return 10 * np.log10(((seg[:, 1] ** 2).sum() + 1e-30) / ((seg[:, 0] ** 2).sum() + 1e-30))
    return 10 * np.log10((seg[:, 0] ** 2).sum() + 1e-30)

def snr(a, b):
    """The worst frame's SNR (from frame 2 on, each against its own energy): a quiet frame counts as much as a
    loud one."""
    n = min(len(a), len(b))
    a, b = a[:n].astype(float), b[:n].astype(float)
    worst = 200.0
    for i in range(2 * 2048, n - 2047, 2048):
        sig, err = (a[i:i + 2048] ** 2).sum(), ((a[i:i + 2048] - b[i:i + 2048]) ** 2).sum()
        if sig > 1e-20 and err > 0:
            worst = min(worst, 10 * np.log10(sig / err))
    return worst

def value_of(tab, P, K):
    """P's value if it is a codeword: Windows and GVG agree on a stream with it as that value (and no value already
    taken: each has one codeword, and a stream Windows cannot read keeps the last envelope, which looks like a step of
    0), the value fitting best by far, its neighbours 20 dB worse. Values whose level comes nearest Windows' are tried
    first; a near-exact fit ends the search."""
    codes = tab.known[tab.name]
    if K is not None and (P in codes or any(c.startswith(P) or P.startswith(c) for c in codes)):
        return None
    taken = set(codes.values()) if K is not None else set()
    for s0 in tab.starts():
        units = tab.stream(P, K if K is not None else P, s0)
        w = windows(units, tab.channels)
        if w is None:
            continue
        out, fit = {}, {}

        def score(v):
            if v not in fit:
                install({tab.name: {P: v} if K is None else dict(codes, **{P: v})})
                o = gvg(units, tab.channels)
                ok = o is not None and len(o) >= (NFR - 1) * 2048
                out[v] = o if ok else None
                fit[v] = snr(w, o) if ok else -100.0
            return fit[v]
        fw = feature(tab, w)
        grid = sorted(set(list(range(-tab.lav, tab.lav + 1, 4)) + [tab.lav]))
        near = sorted((abs(feature(tab, out[v]) - fw), v) for v in grid if score(v) > -100)
        first = [v for _, v in near[:2]]
        order = sorted((v for v in range(-tab.lav, tab.lav + 1) if v not in taken),
                       key=lambda v: min(abs(v - b) for b in first) if first else abs(v))
        best = None
        for v in order:
            if score(v) > 110:  # near-exact: no other value comes close
                best = v
                break
        if best is None:
            cands = [v for v in order if fit.get(v, -100) > 60] or [max(order, key=score)]
            best = max(cands, key=score)
        if score(best) < 60:
            continue
        rivals = [score(v) for v in (best - 1, best + 1) if -tab.lav <= v <= tab.lav]
        if max(rivals, default=-100) < score(best) - 20:
            install({tab.name: codes})
            return best
    install({tab.name: codes})
    return None

def by_elimination(codes, lav):
    """The values no stream can test (a balance step beyond the values' range) get the leaves left in the code tree: one value, one leaf; two, and the larger is the leaf of all 1s (as every
    code walked ends). Returns what it assigned."""
    def leaves(prefix=''):
        if prefix in codes or any(prefix.startswith(c) for c in codes):
            return []
        if not any(c.startswith(prefix) for c in codes):
            return [prefix]
        return leaves(prefix + '0') + leaves(prefix + '1')
    left = leaves()
    missing = sorted(set(range(-lav, lav + 1)) - set(codes.values()))
    out = {}
    if len(left) == len(missing) == 1:
        out[left[0]] = missing[0]
    elif len(left) == len(missing) == 2 and any(set(c) == {'1'} for c in left):
        ones = next(c for c in left if set(c) == {'1'})
        out[ones] = missing[1]
        out[next(c for c in left if c != ones)] = missing[0]
    codes.update(out)
    return out

def walk(name, known, verbose=True):
    t0 = time.time()
    known[name] = {}
    tab = Table(name, known)
    for t, c in known.items():
        if t != name:
            install({t: c})
    # the codeword for 0 first, repeated in place of the trailer
    stack = ['0', '1']
    K = None
    while K is None and stack:
        P = stack.pop(0)
        v = value_of(tab, P, None)
        if v == 0:
            K = P
            known[name][P] = 0
        elif len(P) < 8:
            stack += [P + '0', P + '1']
    if K is None:
        sys.exit('%s: no codeword for 0 found' % name)
    stack = ['0', '1']
    tests = 0
    while stack:
        P = stack.pop()
        codes = known[name]
        if P in codes or any(P.startswith(c) for c in codes):
            continue
        # a subtree already full of codewords needs no test
        inside = sum(2.0 ** -len(c) for c in codes if c.startswith(P))
        if inside >= 2.0 ** -len(P):
            continue
        tests += 1
        if verbose and tests % 25 == 0:
            print('  %s: %d tests, %d codewords, at %s' % (name, tests, len(codes), P), flush=True)
        v = value_of(tab, P, K) if not any(c.startswith(P) for c in codes) else None
        if v is not None:
            codes[P] = v
            install({name: codes})
            continue
        if len(P) < 20:
            stack += [P + '1', P + '0']
    codes = known[name]
    eliminated = by_elimination(codes, tab.lav)
    if eliminated and verbose:
        print('  %s by elimination: %s' % (name, ', '.join('%d = %s' % (v, c) for c, v in eliminated.items())))
    kraft = sum(2.0 ** -len(c) for c in codes)
    vals = sorted(codes.values())
    if verbose:
        print('%s: %d codewords (values %d..%d, %d of %d), kraft %.6f, %d tests, %.0f s' % (
            name, len(codes), vals[0], vals[-1], len(set(vals)), 2 * tab.lav + 1, kraft, tests, time.time() - t0),
            flush=True)
    return codes

def save(known):
    out = {t: {'lav': LAV[t], 'codes': [next(c for c, v in known[t].items() if v == x) for x in range(-LAV[t], LAV[t] + 1)],
               'source': 'walked through Windows (tools/aacprobe/sbr_codes.py)'} for t in ORDER if t in known
           and len(known[t]) == 2 * LAV[t] + 1}
    old = json.load(open(DATA)) if os.path.exists(DATA) else {}
    old.update(out)
    json.dump(old, open(DATA, 'w'), indent=1)
    print('saved', ', '.join(out))

def load():
    if not os.path.exists(DATA):
        return {}
    d = json.load(open(DATA))
    return {t: {c: i - d[t]['lav'] for i, c in enumerate(d[t]['codes'])} for t in d if 'walked' in d[t].get('source', '')}

if __name__ == '__main__':
    args = sys.argv[1:]
    if not args:
        sys.exit(__doc__)
    if args[0] == '--check':
        saved, known = load(), {}
        bad = 0
        for t in ORDER:
            walk(t, known)
            if known[t] != saved.get(t):
                print('  differs from data/sbr_codes.json')
                bad += 1
        sys.exit(1 if bad else print('all ten match data/sbr_codes.json'))
    known = load()
    for t in (ORDER if args[0] == 'all' else args):
        walk(t, known)
        save(known)
