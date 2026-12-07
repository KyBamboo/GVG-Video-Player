# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""An H.263 and Sorenson H.263 encoder for tests, written from ITU-T Rec. H.263 (01/2005) and the SWF File Format
Specification (version 19), separately from src/h263.c. It makes its choices at random (macroblock types, vectors,
quantizer changes, GOB headers, slices, PB-frames, intra prediction modes, escapes...) and reconstructs each picture
as the Recommendation says a decoder must, so that a decoder can be checked picture by picture.

The inverse DCT is the exact one, with the decoder's cosines (build/h263test.dll's ht_cosines) summed in its order.
The code tables are read from src/h263_tables.h (tools/h263tables.py checks those against the Recommendation).
"""
import ctypes, os, re
import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MB_SKIP, MB_INTER, MB_INTER4V, MB_INTRA = range(4)

# ------------------------------------------------------------------------------------------------------- tables
def _tables():
    text = open(os.path.join(ROOT, 'src', 'h263_tables.h'), encoding='utf-8').read()

    def codes(name):
        body = text.split('static const H263Code %s[' % name)[1].split('};')[0]
        return [format(int(c, 16), '0%db' % int(n)) for c, n in re.findall(r'\{ 0x([0-9a-f]+), *(\d+) \}', body)]

    def ints(name):
        body = text.split(name + '[')[1].split('};')[0].split('=', 1)[1]
        return [int(x) for x in re.findall(r'-?\d+', body)]
    t = {'mcbpc_i': codes('h263_mcbpc_i_codes'), 'mcbpc_p': codes('h263_mcbpc_p_codes'), 'cbpy': codes('h263_cbpy_codes'),
         'mvd': codes('h263_mvd_codes'), 'tcoef': codes('h263_tcoef_codes')}
    for name, tab in (('inter', 'h263_tcoef_inter'), ('intra', 'h263_tcoef_intra')):
        v = ints(tab)
        t[name] = [tuple(v[3 * i:3 * i + 3]) for i in range(102)]
        t[name + '_row'] = {e: i for i, e in enumerate(t[name])}
    mi, mp = ints('h263_mcbpc_i_type'), ints('h263_mcbpc_p_type')
    ci, cp = ints('h263_mcbpc_i_cbpc'), ints('h263_mcbpc_p_cbpc')
    t['mcbpc_i_row'] = {(mi[i], ci[i]): i for i in range(9) if mi[i] >= 0}
    t['mcbpc_p_row'] = {(mp[i], cp[i]): i for i in range(25) if mp[i] >= 0}
    return t

T = _tables()

FIG14 = [1, 2, 6, 7, 15, 16, 28, 29, 3, 5, 8, 14, 17, 27, 30, 43, 4, 9, 13, 18, 26, 31, 42, 44, 10, 12, 19, 25, 32, 41,
         45, 54, 11, 20, 24, 33, 40, 46, 53, 55, 21, 23, 34, 39, 47, 52, 56, 61, 22, 35, 38, 48, 51, 57, 60, 62, 36, 37,
         49, 50, 58, 59, 63, 64]
FIGI2A = [1, 2, 3, 4, 11, 12, 13, 14, 5, 6, 9, 10, 18, 17, 16, 15, 7, 8, 20, 19, 27, 28, 29, 30, 21, 22, 25, 26, 31, 32,
          33, 34, 23, 24, 35, 36, 43, 44, 45, 46, 37, 38, 41, 42, 47, 48, 49, 50, 39, 40, 51, 52, 57, 58, 59, 60, 53, 54,
          55, 56, 61, 62, 63, 64]
FIGI2B = [1, 5, 7, 21, 23, 37, 39, 53, 2, 6, 8, 22, 24, 38, 40, 54, 3, 9, 20, 25, 35, 41, 51, 55, 4, 10, 19, 26, 36, 42,
          52, 56, 11, 18, 27, 31, 43, 47, 57, 61, 12, 17, 28, 32, 44, 48, 58, 62, 13, 16, 29, 33, 45, 49, 59, 63, 14, 15,
          30, 34, 46, 50, 60, 64]
SCANS = []
for fig in (FIG14, FIGI2A, FIGI2B):
    s = [0] * 64
    for raster, pos in enumerate(fig):
        s[pos - 1] = raster
    SCANS.append(s)
QUANT_C = [0, 1, 2, 3, 4, 5, 6, 6, 7, 8, 9, 9, 10, 10, 11, 11, 12, 12, 12, 13, 13, 13, 14, 14, 14, 14, 14, 15, 15, 15,
           15, 15]
STRENGTH = [0, 1, 1, 2, 2, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 7, 7, 8, 8, 8, 9, 9, 9, 10, 10, 10, 11, 11, 11, 12, 12, 12]
H0 = np.array([4, 5, 5, 5, 5, 5, 5, 4, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 6, 6, 6, 6, 5, 5, 5, 5, 6, 6, 6, 6, 5, 5,
               5, 5, 6, 6, 6, 6, 5, 5, 5, 5, 6, 6, 6, 6, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 4, 5, 5, 5, 5, 5, 5, 4]).reshape(8, 8)
H1 = np.array([2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 2, 2, 2, 2, 1, 1] + [1] * 32 + [1, 1, 2, 2, 2, 2, 1, 1] + [2] * 8).reshape(8, 8)
H2 = np.array([2, 1, 1, 1, 1, 1, 1, 2] + [2, 2, 1, 1, 1, 1, 2, 2] * 6 + [2, 1, 1, 1, 1, 1, 1, 2]).reshape(8, 8)

# ----------------------------------------------------------------------------------------------- inverse DCT
_COS = None

def cosines():
    global _COS
    if _COS is None:
        dll = ctypes.CDLL(os.path.join(ROOT, 'build', 'h263test.dll'))
        buf = (ctypes.c_double * 64)()
        dll.ht_cosines(buf)
        _COS = np.array(list(buf)).reshape(8, 8)
    return _COS

def idct(coef):
    """coef: 8x8 ints (raster) -> 8x8 ints, as h263.c's idct(): the same sums in the same order."""
    coef = np.asarray(coef, dtype=np.int64).reshape(8, 8)
    if not coef.ravel()[1:].any():
        return np.full((8, 8), (int(coef[0, 0]) + 4) >> 3, dtype=np.int64)
    c = cosines()
    tmp = np.zeros((8, 8))
    for v in range(8):
        r = coef[v]
        if not r.any():
            continue
        s = np.zeros(8)
        for u in range(8):
            s = s + c[:, u] * float(r[u])
        tmp[v] = s
    out = np.zeros((8, 8))
    for v in range(8):
        out = out + np.outer(c[:, v], tmp[v])
    return (np.floor(out + 0.5 + 1e-9 + 4096.0) - 4096).astype(np.int64)

KDCT = np.array([[np.sqrt(0.5) if u == 0 else 1.0 for u in range(8)]]) * \
    np.cos(np.outer(2 * np.arange(8) + 1, np.arange(8)) * np.pi / 16)

def fdct(x):
    return KDCT.T @ np.asarray(x, dtype=float) @ KDCT / 4

# ------------------------------------------------------------------------------------------------ bit writer
class Bits:
    def __init__(self):
        self.s = []
        self.n = 0

    def put(self, v, n):
        if n:
            self.s.append(format(v & ((1 << n) - 1), '0%db' % n))
            self.n += n

    def code(self, c):
        self.s.append(c)
        self.n += len(c)

    def align(self):
        self.put(0, (-self.n) % 8)

    def bytes(self):
        b = ''.join(self.s)
        b += '0' * ((-len(b)) % 8)
        return bytes(int(b[i:i + 8], 2) for i in range(0, len(b), 8))

# ------------------------------------------------------------------------------------------------ helpers
def clip8(a):
    return np.clip(a, 0, 255)

def tdiv(a, b):
    """Division by truncation (toward zero), as the Recommendation's "/"."""
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b > 0) else -q

def median3(a, b, c):
    return sorted((a, b, c))[1]

def chroma_one(m):
    return (m >> 1) | (m & 1)

def chroma_sum(s):
    r = [0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2]
    a = abs(s)
    v = 2 * (a >> 4) + r[a & 15]
    return -v if s < 0 else v

def mc(plane, x, y, vx, vy, n, rnd):
    """An n x n block at (x, y) of a padded plane (dict: 'a' array with border b, 'w', 'h' decoded size), displaced
    by (vx, vy) half samples; samples past the decoded area are the edge's (D.1)."""
    a, b, pw, ph = plane['a'], plane['b'], plane['w'], plane['h']
    ix, iy, fx, fy = x + (vx >> 1), y + (vy >> 1), vx & 1, vy & 1
    xs = np.clip(np.arange(ix, ix + n + 1), 0, pw - 1) + b
    ys = np.clip(np.arange(iy, iy + n + 1), 0, ph - 1) + b
    s = a[np.ix_(ys, xs)].astype(np.int64)
    A, B, C, D = s[:n, :n], s[:n, 1:], s[1:, :n], s[1:, 1:]
    if not fx and not fy:
        return A
    if fx and not fy:
        return (A + B + 1 - rnd) >> 1
    if fy and not fx:
        return (A + C + 1 - rnd) >> 1
    return (A + B + C + D + 2 - rnd) >> 2

def padded(arr, b):
    h, w = arr.shape
    return {'a': np.pad(arr, b, mode='edge'), 'b': b, 'w': w, 'h': h}

# ------------------------------------------------------------------------------------------------ the encoder
class Mb:
    __slots__ = ('type', 'quant', 'mode', 'seg', 'mv', 'mvd', 'modb', 'mvdb', 'cbpb', 'aic', 'done', 'cod')

    def __init__(self):
        self.type = MB_SKIP
        self.quant = 1
        self.mode = 0
        self.seg = -1
        self.mv = [(0, 0)] * 4
        self.mvd = []
        self.modb = 0
        self.mvdb = (0, 0)
        self.cbpb = 0
        self.aic = None
        self.done = False
        self.cod = 0


class Encoder:
    """o: a dict of options. flavour 'h263' or 'sorenson'; w, h; and for H.263 plus (PLUSPTYPE), umv, ap, aic, df, ss,
    ss_rect, ss_aso, aiv, mq, custom_pcf (clock divisor), par; for Sorenson version (0 or 1)."""

    def __init__(self, o, seed=1):
        self.o = dict(o)
        self.rng = np.random.default_rng(seed)
        self.w, self.h = o['w'], o['h']
        self.W, self.H = (self.w + 15) & ~15, (self.h + 15) & ~15
        self.mbw, self.mbh = self.W // 16, self.H // 16
        self.ref = None   # (y, u, v) decoded-size planes
        self.ref_tr = 0
        self.tr = 0
        self.first_plus = True

    # ---- the picture header
    def header(self, b, kind, quant, trb=0, dbq=0):
        o = self.o
        if o['flavour'] == 'sorenson':
            b.put(1, 17)
            b.put(o.get('version', 0), 5)
            b.put(self.tr & 255, 8)
            std = {(352, 288): 2, (176, 144): 3, (128, 96): 4, (320, 240): 5, (160, 120): 6}
            if (self.w, self.h) in std and not o.get('custom_size'):
                b.put(std[(self.w, self.h)], 3)
            elif self.w < 256 and self.h < 256 and not o.get('wide_size'):
                b.put(0, 3)
                b.put(self.w, 8)
                b.put(self.h, 8)
            else:
                b.put(1, 3)
                b.put(self.w, 16)
                b.put(self.h, 16)
            b.put({'I': 0, 'P': 1, 'D': 2}[kind], 2)
            b.put(int(self.rng.integers(2)), 1)  # deblocking flag: advisory
            b.put(quant, 5)
            for _ in range(int(self.rng.integers(3))):
                b.put(1, 1)
                b.put(int(self.rng.integers(256)), 8)
            b.put(0, 1)
            return
        b.put(0x20, 22)
        b.put(self.tr & 255, 8)
        b.code('10')
        b.put(0, 3)
        std = {(128, 96): 1, (176, 144): 2, (352, 288): 3, (704, 576): 4, (1408, 1152): 5}
        if not o.get('plus'):
            b.put(std[(self.w, self.h)], 3)
            b.put(0 if kind == 'I' else 1, 1)
            b.put(int(o.get('umv', 0)), 1)
            b.put(0, 1)
            b.put(int(o.get('ap', 0)), 1)
            b.put(int(kind == 'PB'), 1)
            b.put(quant, 5)
            b.put(0, 1)  # CPM
            if kind == 'PB':
                b.put(trb, 3)
                b.put(dbq, 2)
        else:
            b.put(7, 3)
            ufep = 1 if kind == 'I' or self.first_plus or self.rng.random() < 0.3 else 0
            self.first_plus = False
            b.put(ufep, 3)
            custom = (self.w, self.h) not in std
            if ufep:
                b.put(6 if custom else std[(self.w, self.h)], 3)
                b.put(int(bool(o.get('custom_pcf'))), 1)
                for k in ('umv', 'sac', 'ap', 'aic', 'df', 'ss', 'rps', 'isd', 'aiv', 'mq'):
                    b.put(int(bool(o.get(k, 0))), 1)
                b.code('1000')
            b.put(0 if kind == 'I' else 1, 3)
            b.put(0, 2)
            b.put(self.rtype if kind != 'I' else 0, 1)
            b.code('001')
            b.put(0, 1)  # CPM
            if ufep and custom:
                par = o.get('par', 1)
                b.put(par if par != 'ext' else 15, 4)
                b.put(self.w // 4 - 1, 9)
                b.put(1, 1)
                b.put(self.h // 4, 9)
                if par == 'ext':
                    b.put(8, 8)
                    b.put(9, 8)
            if ufep and o.get('custom_pcf'):
                b.put(1, 1)
                b.put(o['custom_pcf'], 7)
            if o.get('custom_pcf'):
                b.put((self.tr >> 8) & 3, 2)
            if ufep and o.get('umv'):
                b.code('01' if o.get('uui_unlimited') else '1')
            if ufep and o.get('ss'):
                b.put(int(bool(o.get('ss_rect'))), 1)
                b.put(int(bool(o.get('ss_aso'))), 1)
            b.put(quant, 5)
        for _ in range(int(self.rng.integers(2))):
            b.put(1, 1)
            b.put(int(self.rng.integers(256)), 8)
        b.put(0, 1)

    # ---- vectors
    def mv_ranges(self):
        o = self.o
        return o['flavour'] == 'h263' and o.get('umv') and not o.get('plus'), o['flavour'] == 'h263' and o.get('umv') and o.get('plus')

    def predict(self, x, y, blk, cur):
        nb = [[(-1, 0, 1), (0, -1, 2), (1, -1, 2)], [(0, 0, 0), (0, -1, 3), (1, -1, 2)],
              [(-1, 0, 3), (0, 0, 0), (0, 0, 1)], [(0, 0, 2), (0, 0, 0), (0, 0, 1)]][blk]
        c, out = [], []
        right = False
        for k, (dx, dy, bb) in enumerate(nb):
            nx, ny = x + dx, y + dy
            o = nx < 0 or ny < 0 or nx >= self.mbw
            if k == 2 and nx >= self.mbw:
                right = True
            v = (0, 0)
            if not o:
                m = self.mbs[ny][nx]
                if m is not cur and (m.seg != cur.seg or not m.done):
                    o = True
                elif m.type == MB_SKIP or (m.type == MB_INTRA and self.kind != 'PB'):
                    v = (0, 0)
                else:
                    v = m.mv[bb]
            c.append(v)
            out.append(o)
        if out[0]:
            c[0] = (0, 0)
        if out[1]:
            c[1] = c[0]
        if out[2]:
            c[2] = (0, 0) if right else c[0]
        return (median3(c[0][0], c[1][0], c[2][0]), median3(c[0][1], c[1][1], c[2][1]))

    def pick_component(self, pred):
        """A vector component the syntax can reach from this predictor."""
        long, plus = self.mv_ranges()
        r = self.rng
        if plus:
            lim = 64 if not self.o.get('uui_unlimited') else 90
            return int(np.clip(pred + r.integers(-12, 13) if r.random() < 0.7 else r.integers(-lim, lim), -lim, lim - 1))
        if not long:
            return int(pred + r.integers(-6, 7)) if r.random() < 0.6 and -26 <= pred <= 25 else int(r.integers(-32, 32))
        if -31 <= pred <= 32:
            return int(r.integers(max(pred - 32, -63), min(pred + 31, 63) + 1))
        return int(r.integers(0, 64)) if pred > 32 else int(r.integers(-63, 1))

    def write_component(self, b, pred, mv):
        long, plus = self.mv_ranges()
        d = mv - pred
        if plus:
            if d == 0:
                b.code('1')
            else:
                a = abs(d)
                s = '0'
                for bit in format(a, 'b')[1:]:
                    s += bit + '1'
                s += ('1' if d < 0 else '0') + '0'
                b.code(s)
            return d
        # Table 14: the row whose first-column value d1 gives mv from pred
        for d1 in range(-32, 32):
            got = pred + d1
            if not long:
                if got < -32:
                    got += 64
                elif got > 31:
                    got -= 64
            elif pred > 32:
                if got > 63:
                    got -= 64
            elif pred < -31:
                if got < -63:
                    got += 64
            if got == mv:
                b.code(T['mvd'][d1 + 32])
                return d1
        raise ValueError('vector %d unreachable from %d' % (mv, pred))

    def write_mv(self, b, pred, mv):
        dx = self.write_component(b, pred[0], mv[0])
        dy = self.write_component(b, pred[1], mv[1])
        if self.mv_ranges()[1] and dx == 1 and dy == 1:
            b.code('1')

    # ---- coefficients
    def write_events(self, b, events, table, q):
        """events: (last, run, level) in order; table 'inter' or 'intra'."""
        rows = T[table + '_row']
        sor1 = self.o['flavour'] == 'sorenson' and self.o.get('version', 0) == 1
        for last, run, level in events:
            key = (last, run, abs(level))
            # (an escape where a code exists: allowed but with Annex T, and not where Annex S reads the table)
            if key in rows and not (self.o.get('escapes', 1) and self.rng.random() < 0.05 and not self.o.get('mq')
                                    and not self.o.get('aiv')):
                b.code(T['tcoef'][rows[key]])
                b.put(int(level < 0), 1)
                continue
            b.code(T['tcoef'][102])
            if sor1:
                wide = (abs(level) > 63 and level != -64) or self.rng.random() < 0.3  # (-64 in 7 bits: as Sorenson writes it)
                b.put(int(wide), 1)
                b.put(last, 1)
                b.put(run, 6)
                b.put(level, 11 if wide else 7)
            else:
                b.put(last, 1)
                b.put(run, 6)
                if -127 <= level <= 127:
                    b.put(level, 8)
                else:
                    b.put(128, 8)
                    v = level & 0x7ff
                    b.put((v & 31) << 6 | v >> 5, 11)

    def max_level(self, q):
        o = self.o
        if o['flavour'] == 'sorenson':
            return 1023 if o.get('version', 0) == 1 else 127
        if o.get('mq'):  # T.5: |REC| < 4096; past 127 only below quantizer 8 (the extended escape)
            return min(1023, (4096 // q - 2) // 2) if q < 8 else min(127, (4096 // q - 2) // 2)  # 11 bits
        return 127

    def quantize(self, coefs, q, intra_dc, scan, aic=False):
        """Levels by scan position for these DCT coefficients (raster), and the variety the options ask for."""
        r = self.rng
        lev = [0] * 64
        ml = self.max_level(q)
        for i in range(1 if intra_dc else 0, 64):
            c = coefs[scan[i]]
            l = int(np.round(c / (2 * q))) if aic else int(np.trunc(c / (2 * q)))
            lev[i] = int(np.clip(l, -ml, ml))
        if self.o.get('variety') and r.random() < 0.25:  # extra coefficients: long runs, big levels, escapes
            for _ in range(int(r.integers(1, 6))):
                i = int(r.integers(1 if intra_dc else 0, 64))
                big = r.random() >= 0.7 and self.o.get('variety') != 'small'
                lev[i] = int(r.integers(-ml, ml + 1)) or 1 if big else int(r.choice([-1, 1, 2, -3]))
        if self.o.get('dense') and r.random() < 0.15:  # many big coefficients (Annex S's case)
            for i in range(1 if intra_dc else 0, 48):
                lev[i] = int(r.integers(2, 9)) * int(r.choice([-1, 1]))
        return lev

    def events(self, lev, start):
        ev, run = [], 0
        nz = [i for i in range(start, 64) if lev[i]]
        for i in range(start, 64):
            if lev[i]:
                ev.append([0, run, lev[i]])
                run = 0
            else:
                run += 1
        if ev:
            ev[-1][0] = 1
        return [tuple(e) for e in ev], nz

    def dequant(self, lev, q, scan, intra_dc=None):
        coef = np.zeros(64, dtype=np.int64)
        for i in range(64):
            l = lev[i]
            if not l:
                continue
            a = abs(l)
            v = q * (2 * a + 1) - (0 if q & 1 else 1)
            coef[scan[i]] = max(-2048, min(2047, -v if l < 0 else v))
        if intra_dc is not None:
            coef[0] = intra_dc
        return coef

    def inter_block(self, b, res8, q, table_choice=True):
        """An inter block's residual: returns (bits writer fn, reconstructed residual 8x8, coded)."""
        lev = self.quantize(fdct(res8).ravel(), q, False, SCANS[0])
        ev, nz = self.events(lev, 0)
        if not ev:
            return None, np.zeros((8, 8), dtype=np.int64)
        table = 'inter'
        if self.o.get('aiv') and table_choice:  # Annex S: the intra table when the inter reading overruns the block
            rows = T['intra_row']
            if all((e[0], e[1], abs(e[2])) in rows for e in ev):
                pos = 0
                for e in ev:
                    pos += T['inter'][rows[(e[0], e[1], abs(e[2]))]][1] + 1
                if pos > 64:
                    table = 'intra'
        rec = idct(self.dequant(lev, q, SCANS[0]).reshape(8, 8))
        return (ev, table), rec

    # ---- one picture
    def encode(self, src, kind='P', quant=None, trb=None):
        """src: (y, u, v) at w x h. kind 'I', 'P', 'PB' (src then a pair: (B source, P source)), 'D' (Sorenson
        disposable). Returns the packet; self.out holds the decoded pictures in display order."""
        o, r = self.o, self.rng
        self.kind = kind
        if kind == 'PB':
            bsrc, src = src
        quant = quant or int(r.integers(3, 20))
        planes = []
        for i, p in enumerate(src):
            pw, ph = (self.W, self.H) if i == 0 else (self.W // 2, self.H // 2)
            p = np.asarray(p, dtype=np.int64)[:ph, :pw]
            planes.append(np.pad(p, ((0, ph - p.shape[0]), (0, pw - p.shape[1])), mode='edge'))
        step = int(r.integers(1, 3)) if kind != 'PB' else int(r.integers(2, 5))
        if o.get('step'):  # a picture every clock tick (for containers that only count frames)
            step = 1
        prev_tr = self.ref_tr
        self.tr = (self.tr + step) & (1023 if o.get('custom_pcf') else 255)
        if kind == 'PB':
            trb = trb or int(r.integers(1, step))
            dbq = int(r.integers(4))
        else:
            trb, dbq = 0, 0
        self.rtype = int(r.integers(2)) if o.get('plus') and kind != 'I' else 0
        b = Bits()
        self.header(b, kind, quant, trb, dbq)
        inter = kind != 'I'
        four_mv = o['flavour'] == 'sorenson' or o.get('ap') or o.get('df')
        self.mbs = [[Mb() for _ in range(self.mbw)] for _ in range(self.mbh)]
        cur = [np.zeros_like(p) for p in planes]
        refp = None
        if inter:
            refp = [padded(self.ref[0], 48), padded(self.ref[1], 24), padded(self.ref[2], 24)]
        # segments in transmission order: (seg id, first quant, header kind, [macroblocks])
        segs = self.segments(quant)
        # pass A: types, quantizers, vectors, in transmission order
        q = quant
        for sid, sq, hdr, mbl in segs:
            q = sq if sq is not None else q  # a GOB without a header carries the quantizer on
            for (x, y) in mbl:
                m = self.mbs[y][x]
                m.seg = sid
                if not inter:
                    m.type = MB_INTRA
                else:
                    u = r.random()
                    m.type = MB_SKIP if u < 0.12 else MB_INTRA if u < 0.2 else MB_INTER4V if four_mv and u < 0.5 else MB_INTER
                if m.type != MB_SKIP and o.get('dquant', 1) and r.random() < 0.25:
                    if o.get('mq'):
                        q = int(r.integers(1, 32))
                    else:
                        q = int(np.clip(q + r.choice([-2, -1, 1, 2]), 1, 31))
                m.quant = q
                if o.get('aic') and m.type == MB_INTRA:
                    m.mode = int(r.integers(3))
                if m.type in (MB_INTER, MB_INTER4V) or (m.type == MB_INTRA and kind == 'PB'):
                    nv = 4 if m.type == MB_INTER4V else 1
                    m.mvd = []
                    m.done = True
                    m.mv = [(0, 0)] * 4
                    for k in range(nv):
                        p = self.predict(x, y, k, m)
                        v = (self.pick_component(p[0]), self.pick_component(p[1]))
                        if o.get('umv_restrict'):
                            v = self.restrict(x, y, k, v, nv)
                        m.mvd.append((p, v))
                        m.mv = m.mv[:k] + [v] * (4 - k) if nv == 1 else m.mv[:k] + [v] + m.mv[k + 1:]
                    m.done = False
                if kind == 'PB' and m.type != MB_SKIP:
                    m.modb = int(r.integers(3))
                    m.mvdb = (int(r.integers(-8, 9)), int(r.integers(-8, 9))) if m.modb else (0, 0)
                m.done = True
        # pass B: predictions, residuals, bits, reconstruction
        self.bpic = [np.zeros_like(p) for p in planes] if kind == 'PB' else None
        trd = (self.tr - prev_tr) & (1023 if o.get('custom_pcf') else 255) or 1
        q = quant
        for sid, sq, hdr, mbl in segs:
            self.segment_header(b, sid, sq, hdr, mbl)
            q = sq if sq is not None else q
            for (x, y) in mbl:
                m = self.mbs[y][x]
                q = self.write_mb(b, x, y, m, q, planes, cur, refp, kind, trb, trd, dbq, bsrc if kind == 'PB' else None)
        b.align()
        if o.get('df') and o.get('df_filter', 1):  # (df_filter 0: an experiment, Annex J's syntax without J.3)
            self.deblock(cur)
        out = [c[:self.h, :self.w] if i == 0 else c[:(self.h + 1) // 2, :(self.w + 1) // 2] for i, c in enumerate(cur)]
        self.out = []
        if kind == 'PB':
            self.out.append([c[:self.h, :self.w] if i == 0 else c[:(self.h + 1) // 2, :(self.w + 1) // 2]
                             for i, c in enumerate(self.bpic)])
        self.out.append(out)
        if kind != 'D':
            self.ref = cur
            self.ref_tr = self.tr
        return b.bytes()

    def restrict(self, x, y, k, v, nv):
        return v

    def segments(self, quant):
        """(id, quant, header, macroblocks in order). header: 'none' (picture's first), 'gob', 'gob0' (an empty GOB
        header), 'slice'."""
        o, r = self.o, self.rng
        all_mbs = [(x, y) for y in range(self.mbh) for x in range(self.mbw)]
        if o['flavour'] == 'sorenson':
            return [(0, quant, 'none', all_mbs)]
        if not o.get('ss'):
            k = 1 if self.h <= 400 else 2 if self.h <= 800 else 4
            out, sid = [], 0
            for g in range((self.mbh + k - 1) // k):
                mbl = [(x, y) for y in range(g * k, min(self.mbh, g * k + k)) for x in range(self.mbw)]
                if g == 0 or r.random() < 0.5:
                    if g:
                        sid = g
                    out.append((sid, quant if g == 0 else int(r.integers(1, 32)), 'none' if g == 0 else 'gob', mbl))
                else:
                    out.append((sid, None, 'gob0', mbl))
            # GOBs without headers keep the quantizer they're given
            return out
        segs = []
        if o.get('ss_rect'):
            # vertical stripes, each a rectangle down the picture, in rows of random heights
            cuts = sorted(set([0, self.mbw] + [int(c) for c in r.integers(1, self.mbw, 2)]))
            for a, c in zip(cuts, cuts[1:]):
                y0 = 0
                while y0 < self.mbh:
                    hgt = int(r.integers(1, self.mbh - y0 + 1))
                    segs.append([(x, y) for y in range(y0, y0 + hgt) for x in range(a, c)])
                    y0 += hgt
        else:
            i = 0
            while i < len(all_mbs):
                n = int(r.integers(1, max(2, len(all_mbs) // 2)))
                segs.append(all_mbs[i:i + n])
                i += n
        if o.get('ss_aso'):
            order = list(r.permutation(len(segs)))
        else:
            order = list(range(len(segs)))
            segs.sort(key=lambda s: s[0][1] * self.mbw + s[0][0])
        return [(i + 1, quant if j == 0 else int(r.integers(1, 32)), 'none' if j == 0 else 'slice', segs[i])
                for j, i in enumerate(order)]

    def segment_header(self, b, sid, sq, hdr, mbl):
        o = self.o
        if o['flavour'] == 'sorenson':
            return
        if o.get('ss'):
            total = self.mbw * self.mbh
            mx = [(47, 6), (98, 7), (395, 9), (1583, 11), (6335, 13), (9215, 14)]
            mbits = next(n for m, n in mx if total - 1 <= m)
            sbits = 4 if self.w <= 176 else 5 if self.w <= 352 else 6 if self.w <= 704 else 7
            x0, y0 = mbl[0]
            width = len(set(x for x, _ in mbl))
            if hdr == 'none':
                b.put(1, 1)
                b.put(y0 * self.mbw + x0, mbits)
                if o.get('ss_rect'):
                    b.put(1, 1)
                    b.put(width - 1, sbits)
                b.put(1, 1)
            else:
                b.align()
                b.put(1, 17)
                b.put(1, 1)
                b.put(y0 * self.mbw + x0, mbits)
                if mbits > 11:
                    b.put(1, 1)
                b.put(sq, 5)
                if o.get('ss_rect'):
                    b.put(width - 1, sbits)
                b.put(1, 1)
                b.put(0, 2)
            return
        if hdr == 'gob':
            if self.rng.random() < 0.5:
                b.align()
            k = 1 if self.h <= 400 else 2 if self.h <= 800 else 4
            b.put(1, 17)
            b.put(mbl[0][1] // k, 5)
            b.put(0, 2)
            b.put(sq, 5)

    def write_mb(self, b, x, y, m, q, planes, cur, refp, kind, trb, trd, dbq, bsrc):
        """Writes the macroblock and reconstructs it into cur. Returns the quantizer after it."""
        o, r = self.o, self.rng
        inter = kind != 'I'
        aic = o.get('aic') and m.type == MB_INTRA
        mq = o.get('mq')
        # the prediction (and the residual source)
        pred = self.predict_mb(x, y, m, refp) if m.type != MB_INTRA else None
        blocks_src = self.mb_blocks(planes, x, y)
        # the quantizer the macroblock uses: a change needs a type with DQUANT (INTER4V+Q only with PLUSPTYPE)
        newq = m.quant if m.type != MB_SKIP else q
        dq_code = None
        if newq != q:
            if m.type == MB_INTER4V and not o.get('plus'):
                newq = q
            elif mq:
                dq_code = self.mq_code(q, newq)
            else:
                dq_code = {-1: '00', -2: '01', 1: '10', 2: '11'}.get(newq - q)
                if dq_code is None:
                    newq = q
        m.quant = newq
        qq = newq
        # blocks: levels and reconstruction
        recs, evs, cbp = [], [], 0
        if m.type == MB_INTRA:
            for k in range(6):
                qk = QUANT_C[qq] if mq and k >= 4 else qq
                srcb = blocks_src[k]
                if aic:
                    ev, rec = self.aic_block(x, y, m, k, srcb, qk)
                    evs.append((ev, 'intra', None))
                else:
                    c = fdct(srcb).ravel()
                    dc = int(np.clip(np.round(c[0] / 8), 1, 254))
                    dc = 255 if dc == 128 else dc
                    dcrec = 1024 if dc == 255 else dc * 8
                    lev = self.quantize(c, qk, True, SCANS[0])
                    ev, _ = self.events(lev, 1)
                    rec = idct(self.dequant(lev, qk, SCANS[0], dcrec).reshape(8, 8))
                    evs.append((ev, 'inter', dc))
                if evs[-1][0]:
                    cbp |= 1 << (5 - k)
                recs.append(clip8(rec))
        elif m.type != MB_SKIP:
            for k in range(6):
                qk = QUANT_C[qq] if mq and k >= 4 else qq
                res = blocks_src[k] - pred[k]
                ev, rec = self.inter_block(b, res, qk)
                evs.append((ev[0], ev[1], None) if ev else (None, 'inter', None))
                if ev:
                    cbp |= 1 << (5 - k)
                recs.append(clip8(pred[k] + rec))
        else:
            recs = [pred[k] for k in range(6)]
        # skipped (COD 1): no coefficients, zero vector, and in PB-frames no B data either
        if inter:
            if m.type == MB_SKIP:
                b.put(1, 1)
            else:
                b.put(0, 1)
        if m.type != MB_SKIP:
            cbpc, cbpy = cbp & 3, cbp >> 2
            t = {MB_INTER: 0, MB_INTER4V: 2, MB_INTRA: 3}[m.type]
            if dq_code is not None:
                t = {0: 1, 2: 5, 3: 4}[t]
            if o.get('stuffing', 1) and r.random() < 0.03:  # macroblock stuffing
                b.code(T['mcbpc_p' if inter else 'mcbpc_i'][20 if inter else 8])
                if inter:
                    b.put(0, 1)
            b.code(T['mcbpc_p'][T['mcbpc_p_row'][(t, cbpc)]] if inter else T['mcbpc_i'][T['mcbpc_i_row'][(t, cbpc)]])
            if aic:
                b.code(['0', '10', '11'][m.mode])
            cbpb_bits = 0
            if kind == 'PB':
                b.code(['0', '10', '11'][m.modb])
                bpos = len(b.s)
                if m.modb == 2:
                    b.put(0, 6)  # CBPB, filled in below
                    cbpb_idx = len(b.s) - 1
            use_intra_cbpy = m.type == MB_INTRA or (o.get('aiv') and cbpc == 3)
            b.code(T['cbpy'][cbpy if use_intra_cbpy else 15 - cbpy])
            if dq_code is not None:
                b.code(dq_code)
            for p, v in m.mvd:
                self.write_mv(b, p, v)
            if kind == 'PB' and m.modb:
                self.write_component(b, 0, m.mvdb[0])
                self.write_component(b, 0, m.mvdb[1])
            for k in range(6):
                ev, table, dc = evs[k]
                if m.type == MB_INTRA and not aic:
                    b.put(dc, 8)
                if ev:
                    self.write_events(b, ev, table, qq)
        # reconstruct
        self.put_mb(cur, x, y, recs)
        if kind == 'PB':
            bq = min(31, [5, 6, 7, 8][dbq] * qq // 4)
            cbpb = self.b_mb(b, x, y, m, cur, refp, trb, trd, bq, bsrc)
            if m.modb == 2:
                b.s[cbpb_idx] = format(cbpb, '06b')
            elif cbpb:
                raise AssertionError('B coefficients without CBPB')
        m.done = True
        return m.quant if m.type != MB_SKIP else q

    def mq_code(self, q, newq):
        # Table T.1's small steps, else the 5-bit value
        small = {1: (2, 1)}.get(q) or ((-1, 1) if q <= 10 else (-2, 2) if q <= 20 else (-3, 3) if q <= 28 else
                                       (-3, 2) if q == 29 else (-3, 1) if q == 30 else (-3, -5))
        if newq - q == small[0] and self.rng.random() < 0.8:
            return '10'
        if newq - q == small[1] and self.rng.random() < 0.8:
            return '11'
        return '0' + format(newq, '05b')

    def mb_blocks(self, planes, x, y):
        Y, U, V = planes
        out = [Y[y * 16 + (k >> 1) * 8:y * 16 + (k >> 1) * 8 + 8, x * 16 + (k & 1) * 8:x * 16 + (k & 1) * 8 + 8] for k in range(4)]
        out.append(U[y * 8:y * 8 + 8, x * 8:x * 8 + 8])
        out.append(V[y * 8:y * 8 + 8, x * 8:x * 8 + 8])
        return [a.astype(np.int64) for a in out]

    def put_mb(self, cur, x, y, recs):
        for k in range(4):
            cur[0][y * 16 + (k >> 1) * 8:y * 16 + (k >> 1) * 8 + 8, x * 16 + (k & 1) * 8:x * 16 + (k & 1) * 8 + 8] = recs[k]
        cur[1][y * 8:y * 8 + 8, x * 8:x * 8 + 8] = recs[4]
        cur[2][y * 8:y * 8 + 8, x * 8:x * 8 + 8] = recs[5]

    def remote(self, x, y, nx, ny, blk, own):
        if nx < 0 or ny < 0 or nx >= self.mbw or ny >= self.mbh:
            return own
        m = self.mbs[ny][nx]
        cur = self.mbs[y][x]
        if self.o.get('ss') and m.seg != cur.seg:
            return own
        if m.type == MB_SKIP:
            return (0, 0)
        if m.type == MB_INTRA and self.kind != 'PB':
            return own
        return m.mv[blk]

    def predict_mb(self, x, y, m, refp):
        """The six 8x8 predictions of an inter or skipped macroblock."""
        rnd = self.rtype
        mv = m.mv if m.type != MB_SKIP else [(0, 0)] * 4
        out = []
        for k in range(4):
            px, py = x * 16 + (k & 1) * 8, y * 16 + (k >> 1) * 8
            if self.o.get('ap') and self.o.get('obmc', 1):  # (obmc 0: an experiment, Annex F's vectors without F.3)
                own = mv[k]
                bx, by = k & 1, k >> 1
                above = mv[k - 2] if by else self.remote(x, y, x, y - 1, k + 2, own)
                below = own if by else mv[k + 2]
                left = mv[k - 1] if bx else self.remote(x, y, x - 1, y, k + 1, own)
                right = self.remote(x, y, x + 1, y, k - 1, own) if bx else mv[k + 1]
                q = mc(refp[0], px, py, own[0], own[1], 8, rnd)
                pa, pb_, pl, pr = (mc(refp[0], px, py, v[0], v[1], 8, rnd) for v in (above, below, left, right))
                rr = np.vstack([pa[:4], pb_[4:]])
                ss = np.hstack([pl[:, :4], pr[:, 4:]])
                out.append((q * H0 + rr * H1 + ss * H2 + 4) >> 3)
            elif m.type == MB_INTER4V:
                out.append(mc(refp[0], px, py, mv[k][0], mv[k][1], 8, rnd))
            else:
                out.append(mc(refp[0], x * 16, y * 16, mv[0][0], mv[0][1], 16, rnd)[(k >> 1) * 8:(k >> 1) * 8 + 8,
                                                                                    (k & 1) * 8:(k & 1) * 8 + 8])
        if m.type == MB_INTER4V:
            c = (chroma_sum(sum(v[0] for v in mv)), chroma_sum(sum(v[1] for v in mv)))
        else:
            c = (chroma_one(mv[0][0]), chroma_one(mv[0][1]))
        for p in (1, 2):
            out.append(mc(refp[p], x * 8, y * 8, c[0], c[1], 8, rnd))
        return out

    def aic_block(self, x, y, m, k, srcb, q):
        """Annex I: an intra block's events and samples."""
        scan = SCANS[m.mode]
        target = fdct(srcb).ravel()
        # neighbours A (above) and B (left)
        def nbr(nx, ny, nb):
            if nx < 0 or ny < 0:
                return None
            mm = self.mbs[ny][nx]
            if mm is not m and (mm.type != MB_INTRA or mm.seg != m.seg or not mm.done):
                return None
            return mm.aic[nb]
        if k < 4:
            A = nbr(x, y, k - 2) if k >= 2 else nbr(x, y - 1, k + 2)
            B = nbr(x, y, k - 1) if k & 1 else nbr(x - 1, y, k + 1)
        else:
            A, B = nbr(x, y - 1, k), nbr(x - 1, y, k)
        predc = np.zeros(64, dtype=np.int64)
        if m.mode == 0:
            predc[0] = (A[0] + B[0]) // 2 if A is not None and B is not None else A[0] if A is not None else \
                B[0] if B is not None else 1024
        elif m.mode == 1:
            if A is not None:
                predc[:8] = A[:8]
            else:
                predc[0] = 1024
        else:
            if B is not None:
                predc[0] = B[0]
                for v in range(1, 8):
                    predc[v * 8] = B[7 + v]
            else:
                predc[0] = 1024
        lev = [0] * 64
        ml = self.max_level(q)
        for i in range(64):
            ri = scan[i]
            lev[i] = int(np.clip(np.round((target[ri] - predc[ri]) / (2 * q)), -ml, ml))
        if self.o.get('variety') and self.rng.random() < 0.2:
            for _ in range(3):
                lev[int(self.rng.integers(64))] = int(self.rng.choice([-2, -1, 1, 3]))
        coef = np.zeros(64, dtype=np.int64)
        for i in range(64):
            coef[scan[i]] = 2 * q * lev[i]
        coef = coef + predc
        dc = int(coef[0])
        coef = np.clip(coef, -2048, 2047)
        if dc % 2 == 0:
            dc += 1
        coef[0] = max(0, min(2047, dc))
        m.aic = m.aic or [None] * 6
        m.aic[k] = [int(coef[u]) for u in range(8)] + [int(coef[v * 8]) for v in range(1, 8)]
        ev, _ = self.events(lev, 0)
        return ev, idct(coef.reshape(8, 8))

    def b_mb(self, b, x, y, m, cur, refp, trb, trd, bq, bsrc):
        """G.4, G.5: the B macroblock: writes its blocks and reconstructs it into self.bpic. Returns CBPB."""
        mv = [(0, 0)] * 4 if m.type == MB_SKIP else m.mv
        f, bk = [], []
        for k in range(4):
            v = mv[k]
            if m.modb:
                fx = self.wrap(tdiv(trb * v[0], trd), m.mvdb[0])
                fy = self.wrap(tdiv(trb * v[1], trd), m.mvdb[1])
                f.append((fx, fy))
                bk.append((fx - v[0], fy - v[1]))
            else:
                f.append((tdiv(trb * v[0], trd), tdiv(trb * v[1], trd)))
                bk.append((tdiv((trb - trd) * v[0], trd), tdiv((trb - trd) * v[1], trd)))
        curp = [padded(cur[0], 48), padded(cur[1], 24), padded(cur[2], 24)]
        preds = []
        for k in range(4):
            nh, nv = k & 1, k >> 1
            mh, mvv = bk[k]
            px, py = x * 16 + nh * 8, y * 16 + nv * 8
            fw = mc(refp[0], px, py, f[k][0], f[k][1], 8, 0)
            bw = mc(curp[0], px, py, mh, mvv, 8, 0)
            i0 = nh * 8 + max(0, tdiv(-mh + 1, 2) - nh * 8)
            i1 = nh * 8 + min(7, 15 - tdiv(mh + 1, 2) - nh * 8)
            j0 = nv * 8 + max(0, tdiv(-mvv + 1, 2) - nv * 8)
            j1 = nv * 8 + min(7, 15 - tdiv(mvv + 1, 2) - nv * 8)
            p = fw.copy()
            for j in range(8):
                for i in range(8):
                    if i0 <= nh * 8 + i <= i1 and j0 <= nv * 8 + j <= j1:
                        p[j, i] = (fw[j, i] + bw[j, i]) >> 1
            preds.append(p)
        fc = (chroma_sum(sum(v[0] for v in f)), chroma_sum(sum(v[1] for v in f)))
        bc = (chroma_sum(sum(v[0] for v in bk)), chroma_sum(sum(v[1] for v in bk)))
        i0, i1 = max(0, tdiv(-bc[0] + 1, 2)), min(7, 7 - tdiv(bc[0] + 1, 2))
        j0, j1 = max(0, tdiv(-bc[1] + 1, 2)), min(7, 7 - tdiv(bc[1] + 1, 2))
        for c in (1, 2):
            fw = mc(refp[c], x * 8, y * 8, fc[0], fc[1], 8, 0)
            bw = mc(curp[c], x * 8, y * 8, bc[0], bc[1], 8, 0)
            p = fw.copy()
            for j in range(j0, j1 + 1):
                for i in range(i0, i1 + 1):
                    p[j, i] = (fw[j, i] + bw[j, i]) >> 1
            preds.append(p)
        srcs = self.mb_blocks([np.pad(a, ((0, s - a.shape[0]), (0, t - a.shape[1])), mode='edge') for a, s, t in
                               zip(bsrc, (self.H, self.H // 2, self.H // 2), (self.W, self.W // 2, self.W // 2))], x, y)
        cbpb, recs = 0, []
        evs = []
        for k in range(6):
            if m.modb == 2:
                ev, rec = self.inter_block(b, srcs[k] - preds[k], bq, table_choice=False)
            else:
                ev, rec = None, np.zeros((8, 8), dtype=np.int64)
            if ev:
                cbpb |= 1 << (5 - k)
                evs.append(ev[0])
            recs.append(clip8(preds[k] + rec))
        for ev in evs:
            self.write_events(b, ev, 'inter', bq)
        self.put_mb(self.bpic, x, y, recs)
        return cbpb

    def wrap(self, pred, d1):
        long, _ = self.mv_ranges()
        mv = pred + d1
        if not long:
            if mv < -32:
                mv += 64
            elif mv > 31:
                mv -= 64
        elif pred > 32:
            if mv > 63:
                mv -= 64
        elif pred < -31:
            if mv < -63:
                mv += 64
        return mv

    def deblock(self, cur):
        """Annex J: horizontal edges, then vertical ones, in each plane."""
        mq = self.o.get('mq')
        for c in range(3):
            a = cur[c]
            sh = 3 if c else 4
            ph, pw = a.shape
            for vertical in (False, True):
                for e in range(8, pw if vertical else ph, 8):
                    for t in range(ph if vertical else pw):
                        x2, y2 = (e, t) if vertical else (t, e)
                        x1, y1 = (e - 1, t) if vertical else (t, e - 1)
                        m1, m2 = self.mbs[y1 >> sh][x1 >> sh], self.mbs[y2 >> sh][x2 >> sh]
                        c1, c2 = m1.type != MB_SKIP, m2.type != MB_SKIP
                        if not c1 and not c2:
                            continue
                        q = m2.quant if c2 else m1.quant
                        if c and mq:
                            q = QUANT_C[q]
                        s = STRENGTH[q]
                        if vertical:
                            A, B, C, D = (int(a[t, e + i]) for i in (-2, -1, 0, 1))
                        else:
                            A, B, C, D = (int(a[e + i, t]) for i in (-2, -1, 0, 1))
                        dd = tdiv(A - 4 * B + 4 * C - D, 8)
                        ad = abs(dd)
                        mag = max(0, ad - max(0, 2 * (ad - s)))
                        d1 = -mag if dd < 0 else mag
                        lim = abs(tdiv(d1, 2))
                        d2 = max(-lim, min(lim, tdiv(A - D, 4)))
                        vals = (A - d2, max(0, min(255, B + d1)), max(0, min(255, C - d1)), D + d2)
                        for i, v in zip((-2, -1, 0, 1), vals):
                            if vertical:
                                a[t, e + i] = v
                            else:
                                a[e + i, t] = v
