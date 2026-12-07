# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Theora encoder for tests, written from Xiph.Org's "Theora Specification" (version 3.2.1), section numbers its.

It makes streams that use what the format offers rather than streams that compress well: the setup header's
quantization ranges (new, copied from the plane before, copied from the other quantization type), Huffman trees of
every shape (codes up to 31 bits), every macro block mode and mode coding scheme, both motion vector codings,
INTER_MV_FOUR with uncoded luma blocks, golden frame prediction, up to three qi values per frame chosen per block,
every DCT token, EOB runs across blocks, passes and planes (and the zero-length run meaning "all the rest"), zero
runs that end a block, the 4129-long runs of long run bit strings, 4:2:0, 4:2:2 and 4:4:4, picture regions offset
inside the frame, and 0-byte packets (the frame repeated). Choices are random, from a seed.

The encoder reconstructs each frame exactly as a decoder does (7.9 to 7.10: integer inverse DCT, DC-only blocks,
half-pixel predictors, the loop filter), so its pictures are what a correct decoder outputs: recon() gives them,
the bottom row first as Theora keeps them.

Use: enc = Encoder(...); packets = enc.headers() + [enc.encode(planes, ...) ...]; ogg(...) makes the file.
"""
import heapq, random, struct
import numpy as np

PAD = 32

# Figure 2.8: zig-zag index of each natural-order coefficient
ZIGZAG = [0, 1, 5, 6, 14, 15, 27, 28, 2, 4, 7, 13, 16, 26, 29, 42, 3, 8, 12, 17, 25, 30, 41, 43, 9, 11, 18, 24, 31,
          40, 44, 53, 10, 19, 23, 32, 39, 45, 52, 54, 20, 22, 33, 38, 46, 51, 55, 60, 21, 34, 37, 47, 50, 56, 59, 61,
          35, 36, 48, 49, 57, 58, 62, 63]
NATURAL = [0] * 64  # natural index of each zig-zag position
for _ci, _zz in enumerate(ZIGZAG):
    NATURAL[_zz] = _ci

SB_HX = [0, 1, 1, 0, 0, 0, 1, 1, 2, 2, 3, 3, 3, 2, 2, 3]  # Figure 2.4
SB_HY = [0, 0, 1, 1, 2, 3, 3, 2, 2, 3, 3, 2, 1, 1, 0, 0]
MB_HX = [0, 0, 1, 1]  # Figure 2.6
MB_HY = [0, 1, 1, 0]

NOMV, INTRA, MV, MV_LAST, MV_LAST2, GOLD_NOMV, GOLD_MV, MV_FOUR = range(8)
MODE_REF = [1, 0, 1, 1, 1, 2, 2, 1]  # Table 7.46
SCHEMES = [None, [3, 4, 2, 0, 1, 5, 6, 7], [3, 4, 0, 2, 1, 5, 6, 7], [3, 2, 4, 0, 1, 5, 6, 7],
           [3, 2, 0, 4, 1, 5, 6, 7], [0, 3, 4, 2, 1, 5, 6, 7], [0, 5, 3, 4, 2, 1, 6, 7]]  # Table 7.19
DC_WEIGHTS = [(0, 0, 0, 0), (1, 0, 0, 0), (0, 1, 0, 0), (1, 0, 0, 0), (0, 0, 1, 0), (1, 0, 1, 0), (0, 0, 1, 0),
              (29, -26, 29, 0), (0, 0, 0, 1), (75, 0, 0, 53), (0, 1, 0, 1), (75, 0, 0, 53), (0, 0, 1, 0),
              (75, 0, 0, 53), (0, 3, 10, 3), (29, -26, 29, 0)]  # Table 7.47
DC_DIV = [1, 1, 1, 1, 1, 2, 1, 32, 1, 128, 2, 128, 1, 128, 16, 32]
QMIN = [[16, 8], [32, 16]]  # Table 6.18


def ilog(a):
    n = 0
    while a > 0:
        n += 1
        a >>= 1
    return n


def trunc_div(a, b):  # the specification's //: towards 0
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b > 0) else -q


def round_div(a, n):  # round(a / n), ties away from 0
    return (2 * a + n) // (2 * n) if a >= 0 else -((-2 * a + n) // (2 * n))


class Bits:
    """Most significant bit first (chapter 5)."""

    def __init__(self):
        self.buf = bytearray()
        self.acc = 0
        self.n = 0

    def put(self, v, n):
        if not n:
            return
        assert 0 <= v < (1 << n), (v, n)
        self.acc = (self.acc << n) | v
        self.n += n
        while self.n >= 8:
            self.n -= 8
            self.buf.append((self.acc >> self.n) & 0xff)
        self.acc &= (1 << self.n) - 1

    def code(self, s):
        if s:
            self.put(int(s, 2), len(s))

    def data(self):
        out = bytearray(self.buf)
        if self.n:
            out.append((self.acc << (8 - self.n)) & 0xff)
        return bytes(out)


# ------------------------------------------------------------------ the setup header (6.4)

def huff_tree(weights, rng):
    """A full binary tree over {token: weight} (Huffman's merge, children in random order)."""
    heap = [(w, i, ('leaf', t)) for i, (t, w) in enumerate(weights.items())]
    heapq.heapify(heap)
    k = len(heap)
    while len(heap) > 1:
        a = heapq.heappop(heap)
        b = heapq.heappop(heap)
        node = ('node', a[2], b[2]) if rng.random() < 0.5 else ('node', b[2], a[2])
        heapq.heappush(heap, (a[0] + b[0], k, node))
        k += 1
    return heap[0][2]


def tree_codes(tree, prefix='', out=None):
    out = {} if out is None else out
    if tree[0] == 'leaf':
        out[tree[1]] = prefix
    else:
        tree_codes(tree[1], prefix + '0', out)
        tree_codes(tree[2], prefix + '1', out)
    return out


def tree_write(w, tree):
    if tree[0] == 'leaf':
        w.put(1, 1)
        w.put(tree[1], 5)
    else:
        w.put(0, 1)
        tree_write(w, tree[1])
        tree_write(w, tree[2])


class Setup:
    """LFLIMS, the quantization parameters and the 80 Huffman trees, and what they work out to."""

    def __init__(self, rng, deep_tables=(7, 40, 77), ranges=None, alt_sizes=False):
        self.lflims = [max(0, 40 - qi) if qi % 7 else 0 for qi in range(64)]  # (some 0: no loop filter)
        self.acscale = [int(1100 * 0.93 ** qi) + 8 for qi in range(64)]
        self.dcscale = [int(420 * 0.955 ** qi) + 12 for qi in range(64)]
        base = [16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56,
                14, 17, 22, 29, 51, 87, 80, 62, 18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92,
                49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99]
        flat = [16] * 64
        self.bms = [base, [min(255, v * 3 // 2) for v in base], [max(1, v // 2) for v in base], flat,
                    [rng.randint(8, 200) for _ in range(64)], [max(1, (v + 20) // 3) for v in base]]
        nb = len(self.bms)
        # quant ranges per [qti][pli]: ('new', bmis, sizes) or ('copy', rpqr). (No range here ends where 63 - qi
        # is a power of 2: Windows' decoder reads the next size in one bit more than the specification there.)
        self.ranges = ranges or [
            [('new', [0, 1, 2], [20, 43]), ('new', [3, 5, 1, 4], [10, 30, 23]), ('copy', 0)],
            [('copy', 1), ('new', [rng.randrange(nb) for _ in range(7)], [1, 9, 13, 18, 19, 3]), ('copy', 0)]]
        self.alt_sizes = alt_sizes  # write the sizes in ilog(63 - qi) bits, as Windows' decoder reads them
        # Huffman trees: random weights; a few tables degenerate (codes up to 31 bits)
        self.trees = []
        for hti in range(80):
            if hti in deep_tables:
                order = list(range(32))
                rng.shuffle(order)
                weights = {t: 2 ** i for i, t in enumerate(order)}
            else:
                weights = {t: rng.randint(1, 1000) * (8 if t in (0, 7, 9, 10, 23, 24) else 1) for t in range(32)}
            self.trees.append(huff_tree(weights, rng))
        self.codes = [tree_codes(t) for t in self.trees]
        self.resolve()

    def resolve(self):
        """6.4.2's copies, then 6.4.3's matrices: qmat[qti][pli][qi] (natural order)."""
        eff = [[None] * 3 for _ in range(2)]
        for qti in range(2):
            for pli in range(3):
                r = self.ranges[qti][pli]
                if r[0] == 'new':
                    eff[qti][pli] = (r[1], r[2])
                else:
                    if r[1]:
                        qtj, plj = qti - 1, pli
                    else:
                        qtj, plj = (3 * qti + pli - 1) // 3, (pli + 2) % 3
                    eff[qti][pli] = eff[qtj][plj]
        self.qmat = [[[None] * 64 for _ in range(3)] for _ in range(2)]
        for qti in range(2):
            for pli in range(3):
                bmis, sizes = eff[qti][pli]
                assert sum(sizes) == 63
                for qi in range(64):
                    qri, qistart = 0, 0
                    while qri < len(sizes) - 1 and qi > qistart + sizes[qri]:
                        qistart += sizes[qri]
                        qri += 1
                    size = sizes[qri]
                    qiend = qistart + size
                    bmi, bmj = self.bms[bmis[qri]], self.bms[bmis[qri + 1]]
                    m = []
                    for ci in range(64):
                        bm = (2 * (qiend - qi) * bmi[ci] + 2 * (qi - qistart) * bmj[ci] + size) // (2 * size)
                        qs = self.dcscale[qi] if ci == 0 else self.acscale[qi]
                        m.append(max(QMIN[qti][ci > 0], min(qs * bm // 100 * 4, 4096)))
                    self.qmat[qti][pli][qi] = m

    def write(self, w):
        nbits = max(ilog(v) for v in self.lflims)
        w.put(nbits, 3)
        for v in self.lflims:
            w.put(v, nbits)
        for table in (self.acscale, self.dcscale):
            nbits = max(ilog(v) for v in table)
            w.put(nbits - 1, 4)
            for v in table:
                w.put(v, nbits)
        w.put(len(self.bms) - 1, 9)
        for m in self.bms:
            for v in m:
                w.put(v, 8)
        bmbits = ilog(len(self.bms) - 1)
        for qti in range(2):
            for pli in range(3):
                r = self.ranges[qti][pli]
                if qti or pli:
                    w.put(1 if r[0] == 'new' else 0, 1)
                if r[0] == 'copy':
                    if qti:
                        w.put(r[1], 1)
                    else:
                        assert r[1] == 0
                    continue
                bmis, sizes = r[1], r[2]
                qi = 0
                w.put(bmis[0], bmbits)
                for k, size in enumerate(sizes):
                    w.put(size - 1, ilog((63 if self.alt_sizes else 62) - qi))
                    qi += size
                    w.put(bmis[k + 1], bmbits)
        for t in self.trees:
            tree_write(w, t)


# ------------------------------------------------------------------ geometry (chapter 2)

class Geometry:
    def __init__(self, fmbw, fmbh, pf):
        self.fmbw, self.fmbh, self.pf = fmbw, fmbh, pf
        self.pw = [16 * fmbw] + [16 * fmbw if pf == 3 else 8 * fmbw] * 2
        self.ph = [16 * fmbh] + [8 * fmbh if pf == 0 else 16 * fmbh] * 2
        self.nbw = [w // 8 for w in self.pw]
        self.nbh = [h // 8 for h in self.ph]
        self.nmbs = fmbw * fmbh
        self.nlbs = 4 * self.nmbs
        mb_at = {}
        mbi = 0
        for sby in range((fmbh + 1) // 2):
            for sbx in range((fmbw + 1) // 2):
                for j in range(4):
                    x, y = 2 * sbx + MB_HX[j], 2 * sby + MB_HY[j]
                    if x < fmbw and y < fmbh:
                        mb_at[(x, y)] = mbi
                        mbi += 1
        self.blk = []  # (pli, x, y, mbi)
        self.raster = [dict() for _ in range(3)]  # (x, y) -> bi
        self.sbs = []  # each super block's [first, last) block range
        for p in range(3):
            for sby in range((self.nbh[p] + 3) // 4):
                for sbx in range((self.nbw[p] + 3) // 4):
                    first = len(self.blk)
                    for j in range(16):
                        x, y = 4 * sbx + SB_HX[j], 4 * sby + SB_HY[j]
                        if x >= self.nbw[p] or y >= self.nbh[p]:
                            continue
                        if p == 0 or pf == 3:
                            mx, my = x // 2, y // 2
                        elif pf == 2:
                            mx, my = x, y // 2
                        else:
                            mx, my = x, y
                        self.raster[p][(x, y)] = len(self.blk)
                        self.blk.append((p, x, y, mb_at[(mx, my)]))
                    self.sbs.append((first, len(self.blk)))
        self.nbs = len(self.blk)
        self.mb_luma = [None] * self.nmbs  # raster order: lower left, lower right, upper left, upper right
        self.mb_chroma = [None] * self.nmbs  # Cb's then Cr's, each in raster order
        for (mx, my), mbi in mb_at.items():
            self.mb_luma[mbi] = [self.raster[0][(2 * mx + j % 2, 2 * my + j // 2)] for j in range(4)]
            ch = []
            for p in (1, 2):
                if pf == 0:
                    ch.append(self.raster[p][(mx, my)])
                elif pf == 2:
                    ch += [self.raster[p][(mx, 2 * my)], self.raster[p][(mx, 2 * my + 1)]]
                else:
                    ch += [self.raster[p][(2 * mx + j % 2, 2 * my + j // 2)] for j in range(4)]
            self.mb_chroma[mbi] = ch


# ------------------------------------------------------------------ transforms

def t16(x):
    return ((x + 0x8000) & 0xffff) - 0x8000


def idct1(y):
    """7.9.3.1 on a list of 8 int64 arrays (one per input coefficient)."""
    C1, C2, C3, C4, C5, C6, C7 = 64277, 60547, 54491, 46341, 36410, 25080, 12785
    S7, S6, S3 = C1, C2, C5
    t = [None] * 8
    t[0] = C4 * t16(y[0] + y[4]) >> 16
    t[1] = C4 * t16(y[0] - y[4]) >> 16
    t[2] = (C6 * y[2] >> 16) - (S6 * y[6] >> 16)
    t[3] = (S6 * y[2] >> 16) + (C6 * y[6] >> 16)
    t[4] = (C7 * y[1] >> 16) - (S7 * y[7] >> 16)
    t[5] = (C3 * y[5] >> 16) - (S3 * y[3] >> 16)
    t[6] = (S3 * y[5] >> 16) + (C3 * y[3] >> 16)
    t[7] = (S7 * y[1] >> 16) + (C7 * y[7] >> 16)
    r = t[4] + t[5]
    t[5] = C4 * t16(t[4] - t[5]) >> 16
    t[4] = r
    r = t[7] + t[6]
    t[6] = C4 * t16(t[7] - t[6]) >> 16
    t[7] = r
    t[0], t[3] = t[0] + t[3], t[0] - t[3]
    t[1], t[2] = t[1] + t[2], t[1] - t[2]
    t[6], t[5] = t[6] + t[5], t[6] - t[5]
    return [t16(t[0] + t[7]), t16(t[1] + t[6]), t16(t[2] + t[5]), t16(t[3] + t[4]), t16(t[3] - t[4]),
            t16(t[2] - t[5]), t16(t[1] - t[6]), t16(t[0] - t[7])]


def idct2(dqc):
    """7.9.3.2 for N blocks: dqc (N, 8, 8) natural order [row = vertical frequency] -> residuals (N, 8, 8)."""
    dqc = dqc.astype(np.int64)
    rows = idct1([dqc[:, :, c] for c in range(8)])  # each row: across its columns
    tmp = np.stack(rows, axis=2)
    cols = idct1([tmp[:, r, :] for r in range(8)])
    out = np.stack(cols, axis=1)
    return (out + 8) >> 4


_C = np.array([[(np.sqrt(1 / 8) if k == 0 else np.sqrt(2 / 8)) * np.cos((2 * n + 1) * k * np.pi / 16)
                for n in range(8)] for k in range(8)])


def fdct(blocks):
    """4 x the orthonormal DCT (what the inverse above undoes), (N, 8, 8) -> (N, 8, 8) floats."""
    return 4 * np.einsum('kn,inm,lm->ikl', _C, blocks, _C)


# ------------------------------------------------------------------ run-length bit strings (7.2)

LONG_CODES = [(1, 0, '0'), (2, 1, '10'), (4, 1, '110'), (6, 2, '1110'), (10, 3, '11110'), (18, 4, '111110'),
              (34, 12, '111111')]
SHORT_CODES = [(1, 1, '0'), (3, 1, '10'), (5, 1, '110'), (7, 2, '1110'), (11, 2, '11110'), (15, 4, '11111')]


def runs_of(bits):
    out = []
    for b in bits:
        if out and out[-1][0] == b:
            out[-1][1] += 1
        else:
            out.append([b, 1])
    return out


def put_run(w, codes, r):
    for start, nbits, code in reversed(codes):
        if r >= start:
            assert r - start < (1 << nbits), r
            w.code(code)
            w.put(r - start, nbits)
            return


def long_runs(w, bits):
    explicit = True
    for b, n in runs_of(bits):
        while n:
            r = min(n, 4129)
            if explicit:
                w.put(b, 1)
            put_run(w, LONG_CODES, r)
            n -= r
            explicit = r == 4129


def short_runs(w, bits):
    first = True
    for b, n in runs_of(bits):
        assert n <= 30, n
        if first:
            w.put(b, 1)
            first = False
        put_run(w, SHORT_CODES, n)


def mv_code(w, v, mvmode, rng):
    if mvmode:
        w.put(abs(v), 5)
        w.put(1 if v < 0 or (v == 0 and rng.random() < 0.5) else 0, 1)  # (both zeros)
        return
    a, s = abs(v), '1' if v < 0 else '0'
    if a == 0:
        w.code('000')
    elif a == 1:
        w.code('001' if v > 0 else '010')
    elif a == 2:
        w.code('011' + s)
    elif a == 3:
        w.code('100' + s)
    elif a <= 7:
        w.code('101' + format(a - 4, '02b') + s)
    elif a <= 15:
        w.code('110' + format(a - 8, '03b') + s)
    else:
        w.code('111' + format(a - 16, '04b') + s)


# ------------------------------------------------------------------ tokens (7.7)

def value_token(v):
    a, s = abs(v), 1 if v < 0 else 0
    if a == 1:
        return 10 if s else 9, []
    if a == 2:
        return 12 if s else 11, []
    if a <= 6:
        return 10 + a, [(s, 1)]
    for tok, lo, nb in ((17, 7, 1), (18, 9, 2), (19, 13, 3), (20, 21, 4), (21, 37, 5), (22, 69, 9)):
        if a < lo + (1 << nb):
            return tok, [(s, 1), (a - lo, nb)]
    raise ValueError(v)


def tokenize(z, rng, variety):
    """A block's zig-zag coefficients as tokens: (token, extra bits, span) with None for EOB; and NCOEFFS."""
    toks = []
    t = 0
    nz = [i for i in range(64) if z[i]]
    last = nz[-1] if nz else -1
    ncoeffs = 0
    while t <= last:
        j = t
        while not z[j]:
            j += 1
        zeros, v = j - t, z[j]
        a, s = abs(v), 1 if v < 0 else 0
        comb = None
        if zeros and not (variety and rng.random() < 0.25):
            if a == 1 and zeros <= 5:
                comb = (22 + zeros, [(s, 1)])
            elif a == 1 and zeros <= 9:
                comb = (28, [(s, 1), (zeros - 6, 2)])
            elif a == 1 and zeros <= 17:
                comb = (29, [(s, 1), (zeros - 10, 3)])
            elif a in (2, 3) and zeros == 1:
                comb = (30, [(s, 1), (a - 2, 1)])
            elif a in (2, 3) and zeros <= 3:
                comb = (31, [(s, 1), (a - 2, 1), (zeros - 2, 1)])
        if comb:
            toks.append((comb[0], comb[1], zeros + 1))
        else:
            while zeros:
                r = zeros if not variety or rng.random() < 0.7 else rng.randint(1, zeros)
                if r <= 8 and rng.random() < 0.7:
                    toks.append((7, [(r - 1, 3)], r))
                else:
                    toks.append((8, [(r - 1, 6)], r))
                zeros -= r
            tok, extra = value_token(v)
            toks.append((tok, extra, 1))
        t = j + 1
        ncoeffs = t
    if t < 64:
        u = rng.random() if variety else 1
        if u < 0.06:  # zero runs to the end: NCOEFFS stays where the run began
            ncoeffs = t
            while t < 64:
                r = rng.randint(1, 64 - t)
                toks.append((8, [(r - 1, 6)], r))
                if t + r < 64:
                    ncoeffs = t + r
                t += r
            return toks, ncoeffs
        if u < 0.12 and 64 - t > 1:  # a zero run, then the EOB: NCOEFFS counts the zeros
            r = rng.randint(1, min(64 - t - 1, 8))
            toks.append((7, [(r - 1, 3)], r))
            t += r
        toks.append(None)
        ncoeffs = t
    return toks, ncoeffs


# ------------------------------------------------------------------ the encoder

class Encoder:
    def __init__(self, fmbw, fmbh, pf=0, pic=None, fps=(30, 1), par=(1, 1), cs=0, kfgshift=6, seed=1,
                 setup=None):
        self.rng = random.Random(seed)
        self.geo = Geometry(fmbw, fmbh, pf)
        g = self.geo
        self.pf = pf
        self.pic = pic or (16 * fmbw, 16 * fmbh, 0, 0)
        self.fps, self.par, self.cs, self.kfgshift = fps, par, cs, kfgshift
        self.setup = setup or Setup(self.rng)
        self.golden = self.prev = None
        self.frames = 0  # frames coded (0-byte ones included)
        self.keyframe = 0  # the last key frame's number
        self.granules = []
        # per block: plane, pixel position
        self.bpl = np.array([b[0] for b in g.blk])
        self.bmb = np.array([b[3] for b in g.blk])

    # --- headers (6.2, 6.3, 6.4)
    def headers(self):
        g = self.geo
        w = Bits()
        for v in b'\x80theora':
            w.put(v, 8)
        for v, n in ((3, 8), (2, 8), (1, 8), (g.fmbw, 16), (g.fmbh, 16), (self.pic[0], 24), (self.pic[1], 24),
                     (self.pic[2], 8), (self.pic[3], 8), (self.fps[0], 32), (self.fps[1], 32), (self.par[0], 24),
                     (self.par[1], 24), (self.cs, 8), (0, 24), (40, 6), (self.kfgshift, 5), (self.pf, 2), (0, 3)):
            w.put(v, n)
        ident = w.data()
        vendor = b'GVG theora_enc.py'
        comments = [b'TITLE=test clip', b'ENCODER=tests/theora_enc.py']
        comment = b'\x81theora' + struct.pack('<I', len(vendor)) + vendor + struct.pack('<I', len(comments))
        for c in comments:
            comment += struct.pack('<I', len(c)) + c
        w = Bits()
        for v in b'\x82theora':
            w.put(v, 8)
        self.setup.write(w)
        return [ident, comment, w.data()]

    # --- frames
    def repeat(self):
        """A 0-byte packet: the previous frame again."""
        self.frames += 1
        self.granules.append(self.granule())
        return b''

    def granule(self):
        return ((self.keyframe + 1) << self.kfgshift) | (self.frames - 1 - self.keyframe)

    def recon(self):
        """The last frame decoded: three planes, the bottom row first, without their borders."""
        g = self.geo
        return [self.prev[p][PAD:PAD + g.ph[p], PAD:PAD + g.pw[p]].copy() for p in range(3)]

    def predict(self, p, bx, by, rfi, mvx, mvy):
        """7.9.1: the 8 x 8 predictor of a block at pixel (bx, by)."""
        if rfi == 0:
            return np.full((8, 8), 128, np.int64)
        ref = (self.golden if rfi == 2 else self.prev)[p]
        sx = 2 if p and self.pf != 3 else 1
        sy = 2 if p and self.pf == 0 else 1
        def parts(v, s):
            a = abs(v)
            m1, m2 = a >> s, (a + (1 << s) - 1) >> s
            return (-m1, -m2) if v < 0 else (m1, m2)
        x1, x2 = parts(mvx, sx)
        y1, y2 = parts(mvy, sy)
        r1 = ref[PAD + by + y1:PAD + by + y1 + 8, PAD + bx + x1:PAD + bx + x1 + 8].astype(np.int64)
        if x1 == x2 and y1 == y2:
            return r1
        r2 = ref[PAD + by + y2:PAD + by + y2 + 8, PAD + bx + x2:PAD + bx + x2 + 8].astype(np.int64)
        return (r1 + r2) >> 1

    def encode(self, src, intra, qis, o=None):
        """One frame from src (3 planes, the bottom row first, the whole coded frame). o: options."""
        o = dict(o or {})
        rng = self.rng
        g, st = self.geo, self.setup
        if self.prev is None:
            intra = True
        ftype = 0 if intra else 1
        nqis = len(qis)
        nbs = g.nbs
        coded = [1] * nbs
        mode = [INTRA] * g.nmbs
        mvs = [(0, 0)] * nbs
        mb_vectors = [[] for _ in range(g.nmbs)]  # the vectors each macro block codes
        if ftype:
            p_coded = o.get('p_coded', 0.85)
            weights = o.get('modes', [3, 1, 3, 2, 2, 1, 1, 2])
            hint = o.get('hint', (0, 0))
            last1 = last2 = (0, 0)
            def pick():
                u = rng.random()
                if u < 0.5:
                    return hint
                if u < 0.8:
                    return (max(-31, min(31, hint[0] + rng.randint(-3, 3))),
                            max(-31, min(31, hint[1] + rng.randint(-3, 3))))
                return rng.randint(-31, 31), rng.randint(-31, 31)
            for mbi in range(g.nmbs):
                lum, chm = g.mb_luma[mbi], g.mb_chroma[mbi]
                lc = [1 if rng.random() < p_coded else 0 for _ in range(4)]
                for j in range(4):
                    coded[lum[j]] = lc[j]
                for c in chm:
                    coded[c] = 1 if rng.random() < p_coded else 0
                if not any(lc):
                    mode[mbi] = NOMV
                    continue
                md = rng.choices(range(8), weights)[0]
                mode[mbi] = md
                if md == MV_FOUR:
                    v4 = []
                    for j in range(4):
                        v = pick() if lc[j] else (0, 0)
                        if lc[j]:
                            mb_vectors[mbi].append(v)
                            last = v
                        v4.append(v)
                        mvs[lum[j]] = v
                    if self.pf == 0:
                        cv = tuple(round_div(sum(v[k] for v in v4), 4) for k in range(2))
                        for c in chm:
                            mvs[c] = cv
                    elif self.pf == 2:
                        lo = tuple(round_div(v4[0][k] + v4[1][k], 2) for k in range(2))
                        hi = tuple(round_div(v4[2][k] + v4[3][k], 2) for k in range(2))
                        for i, c in enumerate(chm):
                            mvs[c] = hi if i & 1 else lo
                    else:
                        for i, c in enumerate(chm):
                            mvs[c] = v4[i & 3]
                    last2, last1 = last1, last
                    continue
                if md == GOLD_MV:
                    v = pick()
                    mb_vectors[mbi].append(v)
                elif md == MV_LAST2:
                    v = last2
                    last2, last1 = last1, v
                elif md == MV_LAST:
                    v = last1
                elif md == MV:
                    v = pick()
                    mb_vectors[mbi].append(v)
                    last2, last1 = last1, v
                else:
                    v = (0, 0)
                for b in lum + chm:
                    mvs[b] = v
        qii = [rng.randrange(nqis) if o.get('qii_random', True) else 0 for _ in range(nbs)]
        clist = [bi for bi in range(nbs) if coded[bi]]

        # predictors and quantized coefficients
        preds = {}
        coefs = {}
        blocks = []
        for bi in clist:
            p, x, y, mbi = g.blk[bi]
            md = mode[mbi]
            pr = self.predict(p, 8 * x, 8 * y, MODE_REF[md], *mvs[bi])
            preds[bi] = pr
            blocks.append(src[p][8 * y:8 * y + 8, 8 * x:8 * x + 8].astype(np.float64) - pr)
        if blocks:
            dct = fdct(np.array(blocks))
            for k, bi in enumerate(clist):
                p, x, y, mbi = g.blk[bi]
                qti = 0 if mode[mbi] == INTRA else 1
                qdc = st.qmat[qti][p][qis[0]]
                qac = st.qmat[qti][p][qis[qii[bi]]]
                c = dct[k].reshape(64)
                q = [0] * 64
                for ci in range(64):
                    v = int(np.rint(c[ci] / (qdc[0] if ci == 0 else qac[ci])))
                    if ci and o.get('sparse') and abs(v) <= 1 and rng.random() < 0.5:
                        v = 0
                    q[ci] = max(-580, min(580, v))
                coefs[bi] = [q[NATURAL[zz]] for zz in range(64)]  # zig-zag order

        # DC prediction (7.8), in raster order, on the values coded; residuals clamped to what a token holds
        for p in range(3):
            lastdc = [0, 0, 0]
            for y in range(g.nbh[p]):
                for x in range(g.nbw[p]):
                    bi = g.raster[p][(x, y)]
                    if not coded[bi]:
                        continue
                    rfi = MODE_REF[mode[g.blk[bi][3]]]
                    avail, pbi = 0, [0] * 4
                    for k, (dx, dy) in enumerate(((-1, 0), (-1, -1), (0, -1), (1, -1))):
                        nx, ny = x + dx, y + dy
                        if nx < 0 or ny < 0 or nx >= g.nbw[p]:
                            continue
                        bj = g.raster[p][(nx, ny)]
                        if coded[bj] and MODE_REF[mode[g.blk[bj][3]]] == rfi:
                            avail |= 1 << k
                            pbi[k] = bj
                    if not avail:
                        pred = lastdc[rfi]
                    else:
                        pred = sum(DC_WEIGHTS[avail][k] * coefs[pbi[k]][0] for k in range(4) if avail >> k & 1)
                        pred = trunc_div(pred, DC_DIV[avail])
                        if avail & 7 == 7:
                            for k in (2, 0, 1):
                                if abs(pred - coefs[pbi[k]][0]) > 128:
                                    pred = coefs[pbi[k]][0]
                                    break
                    dc = coefs[bi][0]
                    r = max(-580, min(580, dc - pred))
                    dc = t16(pred + r)
                    coefs[bi][0] = dc
                    coefs[bi].append(r)  # (the residual, coded in place of the DC: kept at [64])
                    lastdc[rfi] = dc

        # tokens
        variety = o.get('variety', True)
        toks, ncoeffs = {}, {}
        for bi in clist:
            z = [coefs[bi][64]] + coefs[bi][1:64]
            toks[bi], ncoeffs[bi] = tokenize(z, rng, variety)

        # reconstruction (7.9.4), loop filter (7.10), borders
        cur = [np.zeros((g.ph[p] + 2 * PAD, g.pw[p] + 2 * PAD), np.uint8) for p in range(3)]
        if ftype:
            for p in range(3):
                cur[p][:] = self.prev[p]
        full = [bi for bi in clist if ncoeffs[bi] >= 2]
        res = {}
        if full:
            dq = np.zeros((len(full), 8, 8), np.int64)
            for k, bi in enumerate(full):
                p, x, y, mbi = g.blk[bi]
                qti = 0 if mode[mbi] == INTRA else 1
                qdc = st.qmat[qti][p][qis[0]]
                qac = st.qmat[qti][p][qis[qii[bi]]]
                z = coefs[bi]
                row = [t16(z[0] * qdc[0])] + [t16(z[ZIGZAG[ci]] * qac[ci]) for ci in range(1, 64)]
                dq[k] = np.array(row).reshape(8, 8)
            out = idct2(dq)
            for k, bi in enumerate(full):
                res[bi] = out[k]
        for bi in clist:
            p, x, y, mbi = g.blk[bi]
            if bi in res:
                r = res[bi]
            else:
                qti = 0 if mode[mbi] == INTRA else 1
                r = t16((coefs[bi][0] * st.qmat[qti][p][qis[0]][0] + 15) >> 5)
            cur[p][PAD + 8 * y:PAD + 8 * y + 8, PAD + 8 * x:PAD + 8 * x + 8] = np.clip(preds[bi] + r, 0, 255)
        self.loop_filter(cur, coded, st.lflims[qis[0]])
        for p in range(3):
            inner = cur[p][PAD:PAD + g.ph[p], PAD:PAD + g.pw[p]]
            cur[p][:] = np.pad(inner, PAD, mode='edge')

        # the packet (7.1 to 7.7)
        w = Bits()
        w.put(0, 1)
        w.put(ftype, 1)
        w.put(qis[0], 6)
        for k in range(1, 3):
            if k < nqis:
                w.put(1, 1)
                w.put(qis[k], 6)
            elif k == nqis:
                w.put(0, 1)
                break
        if not ftype:
            w.put(0, 3)
        else:
            part, fullsb = [], []
            for first, last in g.sbs:
                n = sum(coded[first:last])
                part.append(1 if 0 < n < last - first else 0)
                if not part[-1]:
                    fullsb.append(1 if n else 0)
            long_runs(w, part)
            long_runs(w, fullsb)
            short_runs(w, [coded[bi] for (first, last), pp in zip(g.sbs, part) if pp for bi in range(first, last)])
            scheme = o.get('scheme', rng.randrange(8))
            w.put(scheme, 3)
            if scheme == 0:
                alphabet = list(range(8))
                rng.shuffle(alphabet)
                for md in range(8):
                    w.put(alphabet.index(md), 3)
            else:
                alphabet = SCHEMES[scheme] if scheme < 7 else None
            for mbi in range(g.nmbs):
                if not any(coded[b] for b in g.mb_luma[mbi]):
                    continue
                if scheme == 7:
                    w.put(mode[mbi], 3)
                else:
                    mi = alphabet.index(mode[mbi])
                    w.code('1' * mi + ('0' if mi < 7 else ''))
            mvmode = o.get('mvmode', rng.randrange(2))
            w.put(mvmode, 1)
            for mbi in range(g.nmbs):
                for v in mb_vectors[mbi]:
                    mv_code(w, v[0], mvmode, rng)
                    mv_code(w, v[1], mvmode, rng)
        for q in range(nqis - 1):
            long_runs(w, [1 if qii[bi] > q else 0 for bi in clist if qii[bi] >= q])
        self.write_tokens(w, clist, toks, o)
        packet = w.data()

        if not ftype:
            self.golden = cur
            self.keyframe = self.frames
        self.prev = cur
        self.frames += 1
        self.granules.append(self.granule())
        return packet

    def write_tokens(self, w, clist, toks, o):
        rng = self.rng
        g = self.geo
        tables = o.get('tables') or (rng.randrange(16), rng.randrange(16), rng.randrange(16), rng.randrange(16))
        # the visits in decoding order: (ti, bi, token)
        visits = []
        tis = {bi: 0 for bi in clist}
        ptr = {bi: 0 for bi in clist}
        active = list(clist)
        for ti in range(64):
            nxt = []
            for bi in active:
                if tis[bi] == ti:
                    tok = toks[bi][ptr[bi]]
                    ptr[bi] += 1
                    visits.append((ti, bi, tok))
                    tis[bi] = 64 if tok is None else ti + tok[2]
                if tis[bi] < 64:
                    nxt.append(bi)
            active = nxt
        for bi in clist:
            assert ptr[bi] == len(toks[bi]), bi
        i, wrote_ac = 0, False
        w.put(tables[0], 4)
        w.put(tables[1], 4)
        while i <= len(visits):
            if not wrote_ac and (i == len(visits) or visits[i][0] >= 1):
                w.put(tables[2], 4)
                w.put(tables[3], 4)
                wrote_ac = True
            if i == len(visits):
                break
            ti, bi, tok = visits[i]
            hg = 0 if ti == 0 else 1 if ti <= 5 else 2 if ti <= 14 else 3 if ti <= 27 else 4
            hti = 16 * hg + (tables[0 if ti == 0 else 2] if bi < g.nlbs else tables[1 if ti == 0 else 3])
            codes = self.setup.codes[hti]
            if tok is not None:
                w.code(codes[tok[0]])
                for v, n in tok[1]:
                    w.put(v, n)
                i += 1
                continue
            n = 1
            while i + n < len(visits) and visits[i + n][2] is None:
                n += 1
            zero = o.get('eob_zero')  # the 0-length run meaning all the rest: True always, False never, else at random
            if i + n == len(visits) and (n > 4095 and zero is not False or zero or zero is None and rng.random() < 0.5):
                w.code(codes[6])  # "all the remaining blocks"
                w.put(0, 12)
                r = n
            else:
                r = min(n, 4095)
                if o.get('variety', True) and rng.random() < 0.3:
                    r = rng.randint(1, r)
                if r <= 3 and rng.random() < 0.8:
                    w.code(codes[r - 1])
                elif r < 32 and rng.random() < 0.8:
                    for tok_, lo, nb in ((3, 4, 2), (4, 8, 3), (5, 16, 4)):
                        if lo <= r < lo + (1 << nb):
                            w.code(codes[tok_])
                            w.put(r - lo, nb)
                            break
                    else:
                        w.code(codes[r - 1])
                else:
                    w.code(codes[6])
                    w.put(r, 12)
            i += r

    def loop_filter(self, cur, coded, l):
        """7.10.3."""
        if not l:
            return
        g = self.geo
        lim = np.zeros(256, np.int64)
        for r in range(-127, 129):
            if r <= -2 * l:
                v = 0
            elif r <= -l:
                v = -r - 2 * l
            elif r < l:
                v = r
            elif r < 2 * l:
                v = -r + 2 * l
            else:
                v = 0
            lim[r + 127] = v
        def filt(a, b, c, d):
            r = (a - 3 * b + 3 * c - d + 4) >> 3
            v = lim[r + 127]
            return np.clip(b + v, 0, 255), np.clip(c - v, 0, 255)
        for p in range(3):
            pl = cur[p]
            for y in range(g.nbh[p]):
                for x in range(g.nbw[p]):
                    if not coded[g.raster[p][(x, y)]]:
                        continue
                    X, Y = PAD + 8 * x, PAD + 8 * y
                    edges = []
                    if x > 0:
                        edges.append(('h', X - 2, Y))
                    if y > 0:
                        edges.append(('v', X, Y - 2))
                    if x + 1 < g.nbw[p] and not coded[g.raster[p][(x + 1, y)]]:
                        edges.append(('h', X + 6, Y))
                    if y + 1 < g.nbh[p] and not coded[g.raster[p][(x, y + 1)]]:
                        edges.append(('v', X, Y + 6))
                    for kind, fx, fy in edges:
                        if kind == 'h':
                            s = pl[fy:fy + 8, fx:fx + 4].astype(np.int64)
                            b, c = filt(s[:, 0], s[:, 1], s[:, 2], s[:, 3])
                            pl[fy:fy + 8, fx + 1] = b
                            pl[fy:fy + 8, fx + 2] = c
                        else:
                            s = pl[fy:fy + 4, fx:fx + 8].astype(np.int64)
                            b, c = filt(s[0], s[1], s[2], s[3])
                            pl[fy + 1, fx:fx + 8] = b
                            pl[fy + 2, fx:fx + 8] = c


# ------------------------------------------------------------------ Ogg (RFC 3533; Theora's mapping, appendix A)

_CRC = []
for _i in range(256):
    _c = _i << 24
    for _ in range(8):
        _c = (_c << 1) ^ 0x04c11db7 if _c & 0x80000000 else _c << 1
    _CRC.append(_c & 0xffffffff)


def ogg_crc(data):
    c = 0
    for x in data:
        c = ((c << 8) & 0xffffffff) ^ _CRC[(c >> 24) ^ x]
    return c


def ogg_page(segments, body, granule, seq, flags, serial):
    head = struct.pack('<4sBBqIIIB', b'OggS', 0, flags, granule, serial, seq, 0, len(segments)) + bytes(segments)
    page = bytearray(head + body)
    struct.pack_into('<I', page, 22, ogg_crc(page))
    return bytes(page)


def ogg(headers, packets, granules, serial=0x7e0a, rng=None, max_body=4000, per_page=(1, 3)):
    """An Ogg Theora stream: the identification header alone on the first page, the other two on the next, then
    the data packets several to a page (a random number), long ones spanning pages."""
    rng = rng or random.Random(5)
    out = [ogg_page([len(headers[0])], headers[0], 0, 0, 2, serial)]
    seq = 1
    segs, body = [], b''
    for h in headers[1:]:
        n = len(h)
        segs += [255] * (n // 255) + [n % 255]
        body += h
    assert len(segs) <= 255
    out.append(ogg_page(segs, body, 0, seq, 0, serial))
    seq += 1
    # data pages
    segs, body, granule, page_continued = [], b'', -1, False
    want = rng.randint(*per_page)
    done_here = 0

    def flush(last=False, continuing=False):
        nonlocal segs, body, granule, page_continued, seq, done_here, want
        flags = (1 if page_continued else 0) | (4 if last else 0)
        out.append(ogg_page(segs, body, granule, seq, flags, serial))
        seq += 1
        segs, body, granule, done_here = [], b'', -1, 0
        page_continued = continuing  # (the next page starts inside a packet)
        want = rng.randint(*per_page)

    for k, (pkt, g) in enumerate(zip(packets, granules)):
        lace = [255] * (len(pkt) // 255) + [len(pkt) % 255]
        off = 0
        for j, s in enumerate(lace):
            if len(segs) == 255 or len(body) >= max_body:
                flush(continuing=j > 0)
            segs.append(s)
            body += pkt[off:off + s]
            off += s
        granule = g
        done_here += 1
        if done_here >= want and k + 1 < len(packets):
            flush()
    flush(last=True)
    return b''.join(out)
