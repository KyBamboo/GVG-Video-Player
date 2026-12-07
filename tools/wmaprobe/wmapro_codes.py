# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA Pro's codes and default channel matrices, measured from Windows' decoder (tools/wmaprobe).

Every code is walked codeword by codeword: a prefix is a word when a frame
built around it parses (Windows drops a frame that doesn't end where its
length says) and decodes to the value the word must stand for, read back
from the output with a forward MDCT; otherwise both of its extensions are
walked. Each code comes out complete (Kraft sum 1). In order, each using
the ones before:

  bootstrap  both channels of a frame-long stereo subframe transmit with no
             vector-coded coefficients and every scale factor delta the same
             word c, each channel's coefficients just a word e: the shortest
             c and e that parse are the delta 0 and the end of block of each
             run/level table
  coef0/1    the run/level codes: a word is followed by a sign bit and the
             end of block, giving one coefficient (run = its bin, level = its
             size over a level-1 escape's); the escape takes an 8-bit large
             value, a 0 (no run) and a sign
  sf         the scale factor deltas (a channel's first subframe): band 1's
             delta is the word, every other band's 0; level-1 coefficients at
             the first bins of bands 0 and 1 come out in the ratio of their
             scale factors (1 dB a step)
  sfrl       the scale factor changes of a later subframe (two 1024-sample
             subframes; the second changes the first's): a word, a sign bit
             and the end word (found first) change one band by whole dB;
             level-1 coefficients at every band's first bin show which band
  vec4       one vector-coded group (the subframe's count of vector-coded
             coefficients set to 4): a word and a sign bit per nonzero value;
             its escape is the prefix after which two repeated words give a
             repeated pair (two 2-vector words)
  vec2       after the 4-vector escape, the word under test and a known
             2-vector word; the 2-vector escape is the prefix after which
             many different repeated words give a repeated value
  vec1       after both escapes, the word under test and a known 1-vector
             word; its escape is followed by a large value (100 more)
  matrices   the default matrices of groups of 3 to 8 channels (5.1 and 7.1
             streams): a level-1 coefficient in one input channel alone
             gives a column of the matrix
Results go to build\\wmaprobe\\wmapro_codes.json; --tables writes
src\\wmapro_tables.h from them, --check compares them with it.
Usage: wmapro_codes.py [walk|tables|check] [--out DIR]
"""
import json, math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as w

N = 2048
RATE = 44100
NB = len(w.band_offsets(N, RATE)) - 1  # 26

class Measured:
    """The codes as measured so far, and frame builders that use them (not src/wmapro_tables.h)."""
    def __init__(self):
        self.zero = None      # the scale factor delta 0
        self.eob = {}         # table -> end of block
        self.coef = {}        # table -> {word: (run, level) or 'eob' or 'escape'}
        self.sf = {}          # word -> delta
        self.sfrl = {}        # word -> (run, level) or 'end' or 'escape'
        self.vec = {}         # 'vec4' ... -> {word: values or 'escape'}

    def word(self, run, level):
        for P, v in self.coef[0].items():
            if v == (run, level):
                return P
        return None

    def esc(self, table=0):
        return [P for P, v in self.coef[table].items() if v == 'escape'][0]

    def coefs(self, bins_levels, n, table=0):
        out, at = str(table), 0
        for b, lv in bins_levels:
            P = self.word(b - at, abs(lv)) if table == 0 else None
            if P is not None:
                out += P + ('1' if lv < 0 else '0')
            else:
                run = b - at
                r = '0' if run == 0 else '10' + format(run - 1, '02b') if run <= 4 else \
                    '110' + format(run - 4, '0%db' % (n - 1).bit_length())
                out += self.esc(table) + w.large(abs(lv)) + r + ('1' if lv < 0 else '0')
            at = b + 1
        return out + (self.eob[table] if at < n else '')

    def flat(self, nb=NB):
        return '00' + self.zero * nb

def sub(n, transmit, sf, co, vec=None, table_bits=None):
    """stereo subframe bits: no extended header, no transform, quantiser step 90"""
    s = '000' + '10' + ''.join(map(str, transmit))
    if vec is None:
        s += '1' + '0' * w.num_vec_bits(n) * 2
    else:
        s += '1' + ''.join(format(v // 4, '0%db' % w.num_vec_bits(n)) for v in vec)
    s += '000000' + '000' + '00' + sf[0] + sf[1] + ''.join(co)
    return s

def body(subs, sizes=None):
    return w.stereo_frame(subs, sizes)

def read(y, offset=0, n=N, ch=0):
    return w.block(y, offset, n, ch) / w.UNIT

# ---------------------------------------------------------------------------

def bootstrap(m):
    hits = []
    for c in w.strings(3):
        for e in w.strings(8):
            for table in (0, 1):
                sf = '00' + c * NB
                if w.parses(body([sub(N, (1, 1), (sf, sf), (str(table) + e, str(table) + e))])):
                    y = w.decode_frames([body([sub(N, (1, 1), (sf, sf), (str(table) + e, str(table) + e))])])
                    if float(np.abs(y).max()) == 0:
                        hits.append((len(c), len(e), c, table, e))
    hits.sort()
    m.zero = hits[0][2]
    for table in (0, 1):
        m.eob[table] = min(((len(e), e) for lc, le, c, tb, e in hits if c == m.zero and tb == table))[1]
    print('scale factor delta 0: %s; end of block: table 0 %s, table 1 %s' % (m.zero, m.eob[0], m.eob[1]), flush=True)

def walk_coef(m, table):
    eob = m.eob[table]
    flat = m.flat()
    def single(coefbits):
        b = body([sub(N, (1, 0), (flat, flat), (str(table) + coefbits,))])
        if not w.parses(b):
            return None
        c = read(w.decode_frames([b]))
        mx = np.abs(c).max()
        nz = np.nonzero(np.abs(c) > 1e-3 * mx)[0] if mx > 0 else []
        return (int(nz[0]), float(c[nz[0]])) if len(nz) == 1 else 'parse'
    codes, stack = {eob: 'eob'}, ['']
    while stack:
        P = stack.pop()
        if P == eob:
            continue
        if len(P) > 28:
            raise RuntimeError('a word longer than 28 bits at %s' % P)
        if P:
            a, b = single(P + '0' + eob), single(P + '1' + eob)
            if isinstance(a, tuple) and isinstance(b, tuple) and a[0] == b[0] and a[1] > 0 > b[1]:
                codes[P] = (a[0], a[1])
                continue
            if a is None and b is None:  # the escape: an 8-bit large value, no run, a sign
                e = single(P + '0' + format(37, '08b') + '0' + '0' + eob)
                if isinstance(e, tuple) and e[0] == 0:
                    codes[P] = 'escape'
                    unit = e[1] / 37
                    continue
            if a is not None or b is not None:
                raise RuntimeError('unexpected at %s: %s / %s' % (P, a, b))
        stack += [P + '1', P + '0']
    esc = [P for P, v in codes.items() if v == 'escape'][0]
    unit = single(esc + '0' + format(1, '08b') + '0' + '0' + eob)[1]
    out = {}
    for P, v in codes.items():
        if isinstance(v, tuple):
            lv = v[1] / unit
            if abs(lv - round(lv)) > 1e-3:
                raise RuntimeError('level %.4f at %s' % (lv, P))
            out[P] = (v[0], int(round(lv)))
        else:
            out[P] = v
    m.coef[table] = out
    kraft = sum(2.0 ** -len(P) for P in out)
    print('coefficient code %d: %d words, Kraft sum %.6f, longest %d bits' % (table, len(out), kraft,
                                                                           max(map(len, out))), flush=True)

def walk_sf(m):
    flat = m.flat()
    co = m.coefs([(0, 1), (8, 1)], N)  # bins 0 and 8: the first of bands 0 and 1
    def measure(word):
        b = body([sub(N, (1, 0), ('00' + m.zero + word + m.zero * (NB - 2), flat), (co,))])
        if not w.parses(b):
            return None
        c = read(w.decode_frames([b]))
        return 20 * math.log10(abs(c[8]) / abs(c[0])) if c[0] and c[8] else 'zero'
    codes, stack = {}, ['']
    while stack:
        P = stack.pop()
        if len(P) > 28:
            raise RuntimeError('too deep at %s' % P)
        r = measure(P) if P else None
        if r is not None:
            if isinstance(r, str) or abs(r - round(r)) > 1e-3:
                raise RuntimeError('delta %s at %s' % (r, P))
            codes[P] = int(round(r))
            continue
        stack += [P + '1', P + '0']
    m.sf = codes
    print('scale factor deltas: %d words, Kraft sum %.6f, from %d to %d dB' % (
        len(codes), sum(2.0 ** -len(P) for P in codes), min(codes.values()), max(codes.values())), flush=True)

def walk_sfrl(m):
    n = 1024
    edges = w.band_offsets(n, RATE)[:-1]
    nb = len(edges)
    co = m.coefs([(b, 1) for b in edges], n)
    s1 = sub(n, (1, 0), (m.flat(nb), m.flat(nb)), (co,))
    def test(bits):
        s2 = sub(n, (1, 0), ('1' + bits, '0'), (co,))
        b = body([s1, s2], [n, n])
        if not w.parses(b):
            return None
        c = w.block(w.decode_frames([b]), n, n) / (2 * w.UNIT)
        mx = np.abs(c).max()
        if list(np.nonzero(np.abs(c) > 1e-5 * mx)[0]) != edges:
            return 'bins'
        db = 20 * np.log10(np.abs(c[edges]))
        return db - np.median(db)
    end = None
    for E in w.strings(10):
        r = test(E)
        if r is not None and not isinstance(r, str) and np.abs(r).max() < 1e-3:
            end = E
            break
    def one_band(r):
        if r is None or isinstance(r, str):
            return None
        ch = np.nonzero(np.abs(r) > 1e-3)[0]
        return (int(ch[0]), float(r[ch[0]])) if len(ch) == 1 else None
    codes, stack = {end: 'end'}, ['']
    while stack:
        P = stack.pop()
        if P == end:
            continue
        if len(P) > 28:
            raise RuntimeError('too deep at %s' % P)
        if P:
            a, b = one_band(test(P + '0' + end)), one_band(test(P + '1' + end))
            if a and b and a[0] == b[0] and b[1] > 0 > a[1]:  # sign bit 1: up
                codes[P] = (a[0], int(round(b[1])))
                continue
            if a is None and b is None:  # the escape: 8 bits of level, 5 of bands skipped, a sign
                e = one_band(test(P + format(5 << 6 | 2 << 1 | 1, '014b') + end))
                if e and e[0] == 2 and abs(e[1] - 5) < 1e-3:
                    codes[P] = 'escape'
                    continue
        stack += [P + '1', P + '0']
    m.sfrl = codes
    print('scale factor changes: %d words (end %s), Kraft sum %.6f' % (len(codes), end,
                                                                      sum(2.0 ** -len(P) for P in codes)), flush=True)

def vec_values(m, bits, nvec=4):
    b = body([sub(N, (1, 0), (m.flat(), m.flat()), ('0' + bits + m.eob[0],), vec=(nvec, 0))])
    if not w.parses(b):
        return None
    c = read(w.decode_frames([b]))
    nz = np.nonzero(np.abs(c) > 1e-3)[0]
    if len(nz) and nz[-1] >= nvec:
        return 'beyond'
    return [round(float(c[i]), 3) for i in range(nvec)]

def walk_vec(m, prefix, suffix, width, fixed_tail, escape_test, maxdepth=24):
    """Words P such that prefix + P + suffix + sign bits gives `width` values (then fixed_tail)."""
    def leaf(P):
        for k in range(width + 1):
            v = vec_values(m, prefix + P + suffix + '0' * (k + sum(1 for x in fixed_tail if x)))
            if not isinstance(v, list) or v[width:] != list(fixed_tail) or sum(1 for x in v[:width] if x) != k:
                continue
            if k:
                u = vec_values(m, prefix + P + suffix + '1' + '0' * (k - 1 + sum(1 for x in fixed_tail if x)))
                first = [i for i in range(width) if v[i]][0]
                if not isinstance(u, list) or u[first] != -v[first] or v[first] < 0:
                    continue
            return tuple(int(round(abs(x))) for x in v[:width])
        return None
    codes, stack = {}, ['']
    while stack:
        P = stack.pop()
        if len(P) > maxdepth:
            raise RuntimeError('too deep at %s' % P)
        if P:
            r = leaf(P)
            if r is not None:
                codes[P] = r
                continue
            if escape_test(P):
                codes[P] = 'escape'
                continue
        stack += [P + '1', P + '0']
    return codes

def walk_vectors(m):
    # the 4-vector escape: two repeated words after it give a repeated pair
    def repeated_pairs(E, maxlen=8):
        hits = []
        for S in w.strings(maxlen):
            for k in range(5):
                v = vec_values(m, E + S + S + '0' * k)
                if isinstance(v, list) and sum(1 for x in v if x) == k and v[0] == v[2] and v[1] == v[3]:
                    hits.append((S, tuple(abs(x) for x in v[:2])))
        return hits
    E4 = None
    for E in w.strings(6):
        if len(repeated_pairs(E, 5)) >= 4:
            E4 = E
            break
    pairs = sorted(repeated_pairs(E4, 6), key=lambda h: len(h[0]))
    W2, P2 = pairs[0][0], pairs[0][1]  # a 2-vector word and its pair
    vec4 = walk_vec(m, '', '', 4, (), lambda P: P == E4)
    m.vec['vec4'] = vec4
    print('4-vector code: %d words (escape %s), Kraft sum %.6f' % (len(vec4), E4, sum(2.0 ** -len(P) for P in vec4)),
          flush=True)
    # the 2-vector escape: of the code's internal nodes (to 7 bits), the one after which a repeated word gives a
    # repeated value for the most words
    def hits2(C):
        n = 0
        for V in w.strings(5):
            for k in (0, 2):
                v = vec_values(m, E4 + C + V + V + W2 + '0' * (k + sum(1 for x in P2 if x)))
                if isinstance(v, list) and tuple(abs(x) for x in v[2:]) == P2 and v[0] == v[1] and \
                        sum(1 for x in v[:2] if x) == k:
                    n += 1
        return n
    shallow = walk_vec(m, E4, W2, 2, [float(x) for x in P2], lambda P: len(P) >= 7, maxdepth=7)
    internal = sorted({P[:i] for P in shallow for i in range(1, len(P) + 1)} - set(shallow) | {''}) [1:]
    E2 = max(internal, key=hits2)
    vec2 = walk_vec(m, E4, W2, 2, [float(x) for x in P2], lambda P: P == E2)
    E2 = [P for P, v in vec2.items() if v == 'escape'][0]
    m.vec['vec2'] = vec2
    print('2-vector code: %d words (escape %s), Kraft sum %.6f' % (len(vec2), E2, sum(2.0 ** -len(P) for P in vec2)),
          flush=True)
    # a 1-vector word to follow the one under test: the shortest that a repeated pair finds
    W1 = V1 = None
    for V in w.strings(6):
        v = vec_values(m, E4 + E2 + V + V + W2 + '0' * (2 + sum(1 for x in P2 if x)))
        if isinstance(v, list) and v[0] == v[1] and v[0] > 0 and tuple(abs(x) for x in v[2:]) == P2:
            W1, V1 = V, abs(v[0])
            break
    def escape1(C):
        got = []
        for big in (5, 300):
            v = vec_values(m, E4 + E2 + C + w.large(big) + W1 + W2 + '0' * (2 + sum(1 for x in P2 if x)))
            got.append(abs(v[0]) if isinstance(v, list) and v[1] == V1 else None)
        return got == [105, 400]
    vec1 = walk_vec(m, E4 + E2, W1 + W2, 1, [float(V1)] + [float(x) for x in P2], escape1)
    m.vec['vec1'] = vec1
    print('1-vector code: %d words, Kraft sum %.6f' % (len(vec1), sum(2.0 ** -len(P) for P in vec1)), flush=True)

def matrices(m):
    out = {}
    for nch, t in ((6, w.Made(48000, 6)), (8, w.Made(48000, 8))):
        silent = '1' + '0' + '0' + '00000000' + '0' + '000' + '1' * nch + '0' + '0' * nch + '1'
        def dec(bodyb):
            fs = [w.frame(t, silent), w.frame(t, bodyb), w.frame(t, silent), w.frame(t, silent)]
            return w.decode(t, w.packets(t, fs, tail=1))
        ref = len(dec(silent))
        for k in range(3, nch + 1):
            if str(k) in out:
                continue
            cols = []
            for j in range(k):
                s = '1' + '0' + '0' + '00000000' + '0' + '000'
                s += '1' * k + '0' * (nch - k) + '10' + '1'  # group 0..k-1, the default matrix, every band
                rest = nch - k
                s += ('1' * rest + '0') if rest > 2 else ('10' if rest == 2 else '')
                s += '1' * nch + '1' + '0' * w.num_vec_bits(N) * nch + '000000' + '000' + '0' * nch
                s += m.flat() * nch
                for c in range(nch):
                    s += m.coefs([(0, 1)] if c == j else [], N)
                s += '1'
                y = dec(s)
                if len(y) != ref:
                    raise RuntimeError('the %d-channel default matrix frame does not decode' % k)
                cols.append([float(read(y, ch=c)[0]) for c in range(k)])
            M = np.array(cols).T
            if np.abs(M * 256 - np.round(M * 256)).max() > 1e-3:
                raise RuntimeError('a %d-channel matrix not in 1/256' % k)
            out[str(k)] = [[int(round(x * 256)) for x in row] for row in M]
            print('default matrix of %d channels: measured (in 1/256)' % k, flush=True)
    return out

# ---------------------------------------------------------------------------
# src/wmapro_tables.h

def table_rows(words, kind):
    rows = []
    for P, v in sorted(words.items(), key=lambda kv: (len(kv[0]), kv[0])):
        c = (int(P, 2), len(P))
        if kind in ('coef', 'sfrl'):
            if v in ('eob', 'end'):
                rows.append(c + (1, 0))
            elif v == 'escape':
                rows.append(c + (0, 0))
            else:
                rows.append(c + tuple(v))
        elif kind == 'sf':
            rows.append(c + (v,))
        else:
            if v == 'escape':
                rows.append(c + (0xffff,))
            else:
                packed = 0
                for x in v:
                    packed = packed << 4 | x
                rows.append(c + ((v[0] if len(v) == 1 else packed),))
    return rows

def emit(name, ctype, rows, fmt):
    out = ['static const %s %s[%d] = {' % (ctype, name, len(rows))]
    line = '   '
    for r in rows:
        item = ' ' + fmt % r + ','
        if len(line) + len(item) > 118:
            out.append(line)
            line = '   '
        line += item
    out += [line, '};', '']
    return out

def header(res):
    L = ['// wmapro_tables.h - WMA Pro\'s codes and default channel matrices, measured from Windows\' WMA decoder',
         '// (tools/wmaprobe: wmapro_codes.py walks every code codeword by codeword; written by its --tables).',
         '// Codes are {code, length, ...}, the code\'s bits in the low `length` bits, first bit highest.',
         '#pragma once', '#include "rt.h"', '',
         'typedef struct WmaProRl {', '    uint32_t code;', '    uint8_t len, run, level;', '} WmaProRl;', '',
         'typedef struct WmaProVal {', '    uint32_t code;', '    uint8_t len;', '    int32_t value;', '} WmaProVal;', '']
    for tb in (0, 1):
        L += ['// run/level coefficient code %d (its sign bit follows, 0: positive)' % tb]
        L += emit('wmapro_coef%d' % tb, 'WmaProRl', table_rows(res['coef%d' % tb], 'coef'), '{ 0x%x, %d, %d, %d }')
    L += ['// scale factor deltas (dB at step 1), band to band']
    L += emit('wmapro_sf', 'WmaProVal', table_rows(res['sf'], 'sf'), '{ 0x%x, %d, %d }')
    L += ['// scale factor changes in a later subframe: bands skipped, dB (its sign bit follows, 1: up)']
    L += emit('wmapro_sfrl', 'WmaProRl', table_rows(res['sfrl'], 'sfrl'), '{ 0x%x, %d, %d, %d }')
    for name, what in (('vec4', 'four coefficients, 4 bits each'), ('vec2', 'two coefficients, 4 bits each'),
                       ('vec1', 'one coefficient')):
        L += ['// %s-vector code: %s (then a sign bit per nonzero one, 0: positive); 0xffff: escape' % (name[-1], what)]
        L += emit('wmapro_%s' % name, 'WmaProVal', table_rows(res[name], 'vec'), '{ 0x%x, %d, 0x%x }')
    L += ['// the default channel matrices of groups of 3 to 8 channels, in 1/256: row = output channel']
    for k in range(3, 9):
        L += emit('wmapro_default%d' % k, 'int16_t', [(v,) for row in res['matrices'][str(k)] for v in row], '%d')
    return '\n'.join(L)

def to_json(m, mats):
    j = lambda d: {P: (list(v) if isinstance(v, tuple) else v) for P, v in d.items()}
    return {'coef0': j(m.coef[0]), 'coef1': j(m.coef[1]), 'sf': m.sf, 'sfrl': j(m.sfrl),
            'vec4': j(m.vec['vec4']), 'vec2': j(m.vec['vec2']), 'vec1': j(m.vec['vec1']), 'matrices': mats}

def from_json(d):
    t = lambda x: tuple(x) if isinstance(x, list) else x
    return {k: ({P: t(v) for P, v in d[k].items()} if k != 'matrices' else d[k]) for k in d}

if __name__ == '__main__':
    args = sys.argv[1:]
    what = args[0] if args and not args[0].startswith('--') else 'walk'
    out = w.results_dir(args)
    path = os.path.join(out, 'wmapro_codes.json')
    if what == 'walk':
        m = Measured()
        bootstrap(m)
        for tb in (0, 1):
            walk_coef(m, tb)
        walk_sf(m)
        walk_sfrl(m)
        walk_vectors(m)
        mats = matrices(m)
        json.dump(to_json(m, mats), open(path, 'w'))
        print('written', path)
    else:
        res = from_json(json.load(open(path)))
        src = header(res)
        target = os.path.join(w.SRC, 'wmapro_tables.h')
        if what == 'tables':
            open(target, 'w', newline='\n').write(src)
            print('wrote', target)
        else:
            same = open(target).read() == src
            print('src/wmapro_tables.h is %s the measurement' % ('the same as' if same else 'NOT the same as'))
