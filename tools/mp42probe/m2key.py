# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random Microsoft MPEG-4 v2 key frames and the picture a decoder following the hypotheses should make of them, put
to Windows' decoder (check).

Found so far (one macroblock frames, bit by bit): the picture header type (2), quantiser (5), slice code (5); a
macroblock's chroma pattern (CBPC_I), MPEG-4 Part 2's ac_pred_flag and cbpy; DC differences coded with MPEG-4's dct_dc_size codes
with every bit inverted (luma 100 for size 0, chroma 00), then MPEG-4's differential bits; DC scale 8 at every
quantiser; DC prediction ties from the top; coefficients with MPEG-4's intra codes; H.263 dequantisation; the MPEG-2
reference inverse transform (as Windows' WMV and MPEG-4 v3 decoders have it)."""
import random, sys
import numpy as np
import m2lib as M2

sys.path.insert(0, M2.os.path.join(M2.os.path.dirname(M2.HERE), 'mp4vprobe'))
import enc as E, ifr as IFR, vlc as VLC  # noqa: E402
sys.path.insert(0, M2.os.path.join(M2.os.path.dirname(M2.HERE), 'wmv8probe'))
import idct_fit as IF  # noqa: E402

ZIGZAG = IFR.ZIGZAG  # scan place -> raster index (8 v + u)
SCANS = E.SCANS      # MPEG-4's alternate scans: 'from_above' (horizontal), 'from_left' (vertical)
TABLES = {'intra': VLC.Table('tcoef_intra.json'), 'inter': VLC.Table('tcoef_inter.json')}


# key frames' chroma pattern (bit 1 Cb, bit 0 Cr): its own code, not H.263's mcbpc
CBPC_I = {0: '1', 3: '01', 2: '001', 1: '000'}


def inv(s):
    return ''.join('1' if c == '0' else '0' for c in s)


def dc_bits(diff, chroma):
    size = abs(diff).bit_length()
    s = inv((E.CHROMA if chroma else E.LUMA)[size])
    if size:
        s += M2.ub(diff if diff > 0 else diff + (1 << size) - 1, size)
        if size > 8:
            s += '1'
    return s


# MPEG-4 v1 frames start with 32 bits (a start code, 00 00 01 00) and 5 more (a picture number?), all unread by Windows
V1_START = '0' * 23 + '1' + '0' * 8 + '00000'


def i_header(q, slice_code=23, version=2):
    return (V1_START if version == 1 else '') + '00' + M2.ub(q, 5) + M2.ub(slice_code, 5)


class Key2:
    """Options (the hypotheses under test): table ('intra', 'inter'), tie ('top', 'left'), scan_acpred
    ('alt', 'zigzag', 'swap'), esc (None: no escapes)."""
    dc_scale = 8

    def __init__(self, mbw, mbh, q, rng, acpred_odds=0.5, coded_odds=0.6, max_codes=6, table='intra', tie='top',
                 scan_acpred='alt', esc_odds=0.0, esc_mode=None, slice_rows=0, dc_range=20, coef_clip=False, chroma_table='inter', run_extra=0, version=2):
        self.mbw, self.mbh, self.q, self.rng = mbw, mbh, q, rng
        self.acpred_odds, self.coded_odds, self.max_codes = acpred_odds, coded_odds, max_codes
        self.table, self.tie, self.scan_acpred = TABLES[table], tie, scan_acpred
        self.esc_odds, self.esc_mode, self.slice_rows, self.dc_range = esc_odds, esc_mode, slice_rows, dc_range
        self.coef_clip, self.run_extra, self.version = coef_clip, run_extra, version
        self.v1_type4 = True  # version 1: write type 4 now and then (read as type 3)
        if version == 1:
            self.acpred_odds = 0
        self.prev_dc = [p0 for p0 in (1024 // self.dc_scale,) * 3]  # version 1: the previous block's DC, by plane
        self.tables = {0: self.table, 1: TABLES[chroma_table]}
        self.planes = [np.zeros((16 * mbh, 16 * mbw), int), np.zeros((8 * mbh, 8 * mbw), int),
                       np.zeros((8 * mbh, 8 * mbw), int)]
        self.dc = [{}, {}, {}]
        self.levels = [{}, {}, {}]
        self.record = {}  # (plane, bx, by): (DC difference, [(place, level)]) as written

    def events(self, start, t):
        """Random (place, level) coefficients from scan place `start`, written with table t's codes (and escapes)."""
        rng = self.rng
        n = rng.randrange(1, self.max_codes + 1)
        out, at = [], start
        for i in range(n):
            if at > 63:
                break
            if self.esc_odds and rng.random() < self.esc_odds:
                run = rng.randrange(0, 64 - at)
                level = rng.choice([-1, 1]) * rng.randrange(1, 128)
            else:
                last_guess = 1 if i == n - 1 else 0
                keys = [k for k in t.code if k[0] == last_guess and at + k[1] <= 63]
                if not keys:
                    break
                _, run, a = rng.choice(keys)
                level = a * rng.choice([-1, 1])
            out.append((at + run, level))
            at += run + 1
        return out

    def ac_bits(self, coefs, start, t, run_extra=None):
        bits, at = [], start
        for i, (pos, lev) in enumerate(coefs):
            last, run = (1 if i == len(coefs) - 1 else 0), pos - at
            a = abs(lev)
            if (last, run, a) in t.code and self.esc_mode is None:
                bits.append(t.code[last, run, a] + ('1' if lev < 0 else '0'))
            else:
                bits.append(self.escape(t, last, run, lev, self.run_extra if run_extra is None else run_extra))
            at = pos + 1
        return ''.join(bits)

    def escape(self, t, last, run, level, run_extra=0):
        """The escape (as MPEG-4 v3's): 1 + a code whose level the table's longest for its last and run is added to;
        01 + a code whose run the table's longest for its last and level is added to (inter_runs adds 1 more); 00 +
        last (1), run (6), level (8, two's complement). A form at random among those that can write it."""
        a, sg = abs(level), '1' if level < 0 else '0'
        if self.version == 1:  # H.263's: last (1), run (6), level (8, two's complement)
            return t.escape + str(last) + M2.ub(run, 6) + M2.ub(level & 255, 8)
        forms = []
        lm = t.lmax.get((last, run), 0)
        if lm and (last, run, a - lm) in t.code:
            forms.append(t.escape + '1' + t.code[last, run, a - lm] + sg)
        rm = t.rmax.get((last, a), -1) + run_extra
        if rm >= 0 and (last, run - rm, a) in t.code:
            forms.append(t.escape + '01' + t.code[last, run - rm, a] + sg)
        if a < 128:
            forms.append(t.escape + '00' + str(last) + M2.ub(run, 6) + M2.ub(level & 255, 8))
        if not forms:
            raise ValueError('no escape for %s' % ((last, run, level),))
        return self.rng.choice(forms)

    def block(self, pl, bx, by, acpred):
        p0 = 1024 // self.dc_scale
        dcs = self.dc[pl]
        top_ok = not (self.slice_rows and by % ((2 if pl == 0 else 1) * self.slice_rows) == 0)
        a = dcs.get((bx - 1, by), p0)
        b = dcs.get((bx - 1, by - 1), p0) if top_ok else p0
        c = dcs.get((bx, by - 1), p0) if top_ok else p0
        from_top = abs(a - b) <= abs(b - c) if self.tie == 'top' else abs(a - b) < abs(b - c)
        if self.version == 1:  # the previous block of the plane in coding order (from p0 on each macroblock row)
            a, from_top = self.prev_dc[pl], False
        spec = getattr(self, 'spec', None)
        if spec is not None:
            d, coefs = spec[(pl, bx, by)]
        else:
            d = self.rng.randrange(-self.dc_range, self.dc_range + 1)
        dcs[(bx, by)] = (c if from_top else a) + d
        self.prev_dc[pl] = dcs[(bx, by)]
        if not acpred:
            scan = ZIGZAG
        elif self.scan_acpred == 'alt':
            scan = SCANS['from_above'] if from_top else SCANS['from_left']
        elif self.scan_acpred == 'swap':
            scan = SCANS['from_left'] if from_top else SCANS['from_above']
        else:
            scan = ZIGZAG
        t = self.tables[1 if pl else 0]
        if spec is None:
            coefs = self.events(1, t) if self.rng.random() < self.coded_odds else []
        self.record[(pl, bx, by)] = (d, coefs)
        lv = np.zeros(64, int)
        for pos, x in coefs:
            lv[scan[pos]] = x
        if acpred:
            nb = self.levels[pl].get((bx, by - 1) if from_top else (bx - 1, by))
            if from_top and not top_ok:
                nb = None
            if nb is not None:
                for i in range(1, 8):
                    idx = i if from_top else 8 * i
                    lv[idx] += nb[idx]
        self.levels[pl][(bx, by)] = lv
        F = np.array([E.dequant_h263(int(x), self.q) for x in lv], dtype=np.int64)
        F[0] = dcs[(bx, by)] * self.dc_scale
        if self.coef_clip:
            F = np.clip(F, -2048, 2047)
        if self.version == 1 and not coefs:  # an uncoded block: the DC level itself, kept to 8 bits (not clipped)
            self.planes[pl][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8] = dcs[(bx, by)] & 255
        else:
            self.planes[pl][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8] = np.clip(IF.mpeg2_ref(F.reshape(8, 8)), 0, 255)
        return dc_bits(d, pl > 0), self.ac_bits(coefs, 1, t) if coefs else ''

    def frame_bits(self):
        out = []
        for my in range(self.mbh):
            self.prev_dc = [1024 // self.dc_scale] * 3
            for mx in range(self.mbw):
                acpred = self.acpreds[(mx, my)] if hasattr(self, 'acpreds') else (1 if self.rng.random() < self.acpred_odds else 0)
                self.record[('acpred', mx, my)] = acpred
                blocks = []
                for k in range(6):
                    pl, bx, by = (0, 2 * mx + k % 2, 2 * my + k // 2) if k < 4 else (k - 3, mx, my)
                    blocks.append(self.block(pl, bx, by, acpred))
                coded = [bool(b[1]) for b in blocks]
                cbpc = coded[4] * 2 + coded[5]
                cbpy = coded[0] * 8 + coded[1] * 4 + coded[2] * 2 + coded[3]
                if self.version == 1:  # H.263's mcbpc (type 4 read as 3: no quantiser change), no AC prediction
                    code = E.MCBPC_I[(self.rng.choice((3, 4)) if self.v1_type4 else 3, cbpc)]
                    out.append(code + E.CBPY[cbpy] + ''.join(d + a for d, a in blocks))
                else:
                    out.append(CBPC_I[cbpc] + str(acpred) + E.CBPY[cbpy] + ''.join(d + a for d, a in blocks))
        return ''.join(out)


def check(n, seed, mbw=2, mbh=2, slice_code=23, verbose=3, version=2, **kw):
    rng = random.Random(seed)
    bad, out = 0, []
    for t in range(n):
        q = kw.get('q') or rng.randrange(1, 32)
        args = {k: v for k, v in kw.items() if k != 'q'}
        rows = mbh // (slice_code - 22)
        m = Key2(mbw, mbh, q, rng, slice_rows=rows if rows < mbh else 0, version=version, **args)
        bits = i_header(q, slice_code, version) + m.frame_bits()
        fr, fails, rd = M2.decode([bits, bits], 16 * mbw, 16 * mbh, 'MPG4' if version == 1 else 'MP42')
        if len(fr) < 2 or not all(np.array_equal(a, b) for a, b in zip(fr[0], fr[1])):
            bad += 1
            out.append('frame %d (q %d): no picture' % (t, q))
            continue
        d = [fr[0][i].astype(int) - m.planes[i] for i in range(3)]
        if any(x.any() for x in d):
            bad += 1
            out.append('frame %d (q %d): %s' % (t, q, ', '.join('plane %d: %d samples (%s)' % (
                i, int((x != 0).sum()), np.unique(x)[:6].tolist()) for i, x in enumerate(d) if x.any())))
    print('%d of %d frames exact' % (n - bad, n))
    for o in out[:verbose]:
        print('  ', o)
    return bad


if __name__ == '__main__':
    check(int(sys.argv[1]) if len(sys.argv) > 1 else 20, int(sys.argv[2]) if len(sys.argv) > 2 else 1)
