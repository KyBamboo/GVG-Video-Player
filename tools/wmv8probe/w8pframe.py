# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random WMV 8 P frames against the model, built on WMV 7's (w7pframe.PModel) with what WMV 8 changes as it is
measured: the skip map in the header (p8_survey.py), three macroblock code tables chosen by the header's selector
and the quantiser (mb8_p_codes.py), the header fields after the map (p8_header*.py).

check(n, seed, ...) puts random sequences (a WMV 8 key frame, then P frames) to Windows."""
import json, os, random
import numpy as np
import w8lib as L, w8lab as E, w7frame as WF, w7pframe as P7, w8model as W8, w7model as M7

SCAN84 = [tuple(p) for p in M7.SCANS['abt84']]
SCAN48 = [tuple(p) for p in M7.SCANS['abt48']]

TABLES = {n: {tuple(v): c for c, v in json.load(open(os.path.join(L.DATA, 'mb8_p_codes_%s.json' % n))).items()}
          for n in 'ABC'}
TABLE_OF = {0: 'ABC', 1: 'CAB', 2: 'BCA'}  # by quantiser range (1-10, 11-20, 21-31), the tables of selectors 0, 1, 2


def table_for(q, sel):
    return TABLE_OF[0 if q <= 10 else (1 if q <= 20 else 2)][sel]


def skip_map(kinds, mbw, mbh, mode=3):
    """The skip mode and map: 3 by columns (1: the column skipped, else 0 and a bit per macroblock, 1 skipped)."""
    skipped = lambda x, y: kinds[(x, y)] == 'skip'
    if mode == 0:
        assert not any(skipped(x, y) for x in range(mbw) for y in range(mbh))
        return '00'
    if mode == 1:
        return '01' + ''.join('1' if skipped(x, y) else '0' for y in range(mbh) for x in range(mbw))
    if mode == 2:
        s = '10'
        for y in range(mbh):
            row = [skipped(x, y) for x in range(mbw)]
            s += '1' if all(row) else '0' + ''.join('1' if c else '0' for c in row)
        return s
    if mode == 3:
        s = '11'
        for x in range(mbw):
            col = [skipped(x, y) for y in range(mbh)]
            s += '1' if all(col) else '0' + ''.join('1' if c else '0' for c in col)
        return s
    raise ValueError(mode)


class PModel8(P7.PModel):
    def __init__(self, *a, cbp_sel=0, skip_mode=3, sw=None, mspel=0, abt_type=0, abt_per_mb=False, **kw):
        self.abt_type, self.abt_per_mb = abt_type, abt_per_mb
        self.slice_rows = 0  # (WMV 7's rule, which w7pframe.check may have set on the class; slice_top is WMV 8's)
        self.per_block, self.mb_type, self.last_pattern = 0, 0, 0
        super().__init__(*a, **kw)
        self.cbp_sel, self.skip_mode, self.mspel = cbp_sel, skip_mode, mspel
        self.sw = sw or {}
        self.mbp = TABLES[table_for(self.q, cbp_sel)]

    tl_threshold = 8
    head_order = 'pre sel abt mv'  # (p8 checks: the predictor choice first, then the selector, then the vector)
    mspel = 0
    hdr_order = 'cbp mspel abt rl dc mv'

    def inter_head(self, sel, pre, mvb):
        abt = ''
        if self.abt_per_mb and self.last_pattern:
            abt = '1' if self.per_block else '0' + ['0', '10', '11'][self.mb_type]
        return ''.join({'sel': sel, 'pre': pre, 'mv': mvb, 'abt': abt}[k] for k in self.head_order.split())

    def sel_bits(self, pattern):
        self.last_pattern = pattern
        return super().sel_bits(pattern)

    def choose_tables(self):
        super().choose_tables()
        if self.abt_per_mb:
            self.per_block = self.rng.randrange(2)
            self.mb_type = self.rng.randrange(3)
            self.abt_type = self.mb_type

    def predict_mv(self, mbx, mby):
        """With the predictor switch (5th), in a frame not using the sub-pixel filter: where the left (A) and top (B)
        vectors differ by tl_threshold or more in x or y (not in the first column or row), a bit picks A (0) or B (1)
        instead of the median."""
        self.pred_bits = ''
        first = self.slice_top(mby)
        if self.sw.get('tlmv') and mbx > 0 and not first and not self.mspel:
            A, B = self.mvs.get((mbx - 1, mby), (0, 0)), self.mvs.get((mbx, mby - 1), (0, 0))
            if max(abs(A[0] - B[0]), abs(A[1] - B[1])) >= self.tl_threshold:
                t = self.rng.randrange(2)
                self.pred_bits = str(t)
                return B if t else A
        if first:
            return self.mvs.get((mbx - 1, mby), (0, 0))
        return super().predict_mv(mbx, mby)

    def slice_top(self, mby):
        """Whether a macroblock row starts a slice (rows per slice: rows // the settings' count, at least 1)."""
        n = self.sw.get('slices', 1) or 1
        rows = max(1, self.mbh // n)
        return mby % rows == 0

    hshift_whole = False  # whether whole-pixel vectors carry the sub-pixel bit too

    def after_mv(self, v):
        self.hshift = 0
        if not self.mspel or (not (v[0] | v[1]) & 1 and not self.hshift_whole):
            return ''
        self.hshift = self.rng.randrange(2)
        return str(self.hshift)

    def mc_luma(self, v, x0, y0):
        if not self.mspel:
            return super().mc_luma(v, x0, y0)
        return W8.mc_mspel(self.ref[0], v[0], v[1], x0, y0, 8, self.hshift)

    abt_hdr = None  # None: from abt_type (frame-wide)

    def abt_bits(self):
        if self.abt_hdr is not None:
            return self.abt_hdr
        return '0' if self.abt_per_mb else '1' + ['0', '10', '11'][self.abt_type]

    def inter_block(self, pl, x0, y0, pred):
        """WMV 8's halves (abt_probe.py, abt_scan.py, abt_fit5.py): with transform type 1 (8x4) or 2 (4x8), a coded
        block's half code (first only 11, second only 0, both 10), then each coded half's codes in its 32-place
        scan (first: top or left)."""
        prefix = ''
        if self.abt_per_mb and self.per_block:
            self.abt_type = self.rng.randrange(3)
            prefix = ['0', '10', '11'][self.abt_type]
        t = self.abt_type
        if not t:
            b = super().inter_block(pl, x0, y0, pred)
            return prefix + b if b else b
        res = np.zeros((8, 8), np.int64)
        bits = ''
        if self.rng.random() < self.coded_odds:
            which = self.rng.choice([(1, 0), (0, 1), (1, 1)])
            scan = SCAN84 if t == 1 else SCAN48
            parts = []
            for h in range(2):
                if not which[h]:
                    continue
                b, coefs = None, None
                while b is None:
                    b, coefs = self.inter_tab.block(self.max_codes, scan, self.esc3, inter=True, last_pos=31)
                c = np.zeros((4, 8) if t == 1 else (8, 4), np.int64)
                for (v, u), lv in coefs.items():
                    c[v, u] = M7.dequant_ac(lv, self.q)
                if t == 1:
                    res[4 * h:4 * h + 4, :] = W8.idct84(c)
                else:
                    res[:, 4 * h:4 * h + 4] = W8.idct48(c)
                parts.append(b)
            bits = prefix + W8.HALF_CODE[which] + ''.join(parts)
        self.planes[pl][y0:y0 + 8, x0:x0 + 8] = np.clip(pred + res, 0, 255)
        self.blk_coded[(pl, x0 // 8, y0 // 8)] = bool(bits)
        return bits

    def skip_code(self):
        return ''

    def coded_prefix(self):
        return ''

    def p_bits(self):
        """The whole P frame: type, quantiser, skip map, header fields, macroblocks."""
        mbs = self.frame_bits()
        f = {'cbp': ['0', '10', '11'][self.cbp_sel], 'mspel': str(self.mspel) if self.sw.get('mspel') else '',
             'abt': self.abt_bits() if self.sw.get('abt') else '', 'dc': str(self.dc_table), 'mv': str(self.mv_table)}
        f['rl'] = ('1' if self.per_mb else '0') if self.sw.get('per_mb') else ''
        if not self.per_mb:
            f['rl'] += ['0', '10', '11'][self.rl]
        hdr = ''.join(f[k] for k in self.hdr_order.split())
        return '1' + L.ub(self.q, 5) + skip_map(self.kinds, self.mbw, self.mbh, self.skip_mode) + hdr + mbs


def edge_rule(pm, pl, rule):
    """The edges the loop filter takes in a P picture, under a hypothesis: None (all), 'mb either' (either side's
    macroblock coded), 'mb own' (the macroblock below or right of the edge coded), 'block either' (either side's
    block has coefficients or is intra), 'mb either, not inter-uncoded'."""
    if rule == 'all':
        return None
    n = 2 if pl == 0 else 1  # blocks per macroblock across

    def coded_mb(bx, by):
        return pm.kinds.get((bx // n, by // n), 'skip') != 'skip'

    def coded_blk(bx, by):
        return pm.kinds.get((bx // n, by // n), 'skip').startswith('intra') or pm.blk_coded.get((pl, bx, by), False)

    def edges(kind, k):
        size = pm.planes[pl].shape[1] if kind == 'h' else pm.planes[pl].shape[0]
        m = np.zeros(size, bool)
        for i in range(size):
            b = i // 8
            one, two = ((b, k - 1), (b, k)) if kind == 'h' else ((k - 1, b), (k, b))
            if rule == 'mb either':
                m[i] = coded_mb(*one) or coded_mb(*two)
            elif rule == 'mb own':
                m[i] = coded_mb(*two)
            elif rule == 'block either':
                m[i] = coded_blk(*one) or coded_blk(*two)
            elif rule == 'block own':
                m[i] = coded_blk(*two)
        return m
    return edges


def key_frame(rng, s, mbw, mbh, everything=False):
    """A random WMV 8 key frame: (bits, picture as Windows shows it)."""
    q0 = rng.randrange(1, 32)
    opts = dict(acpred_odds=0.3, coded_odds=0.8, max_codes=6)
    if everything:
        opts.update(rl=rng.randrange(3), rl_chroma=rng.randrange(3), dc=rng.randrange(2),
                    per_mb=bool(s['per_mb']) and rng.random() < 0.5, esc_odds=rng.choice([0, 0.1, 0.3]),
                    acpred_odds=rng.random(), coded_odds=rng.random(), max_codes=rng.randrange(1, 9), sel_after_acpred=True)
    im = WF.Model(mbw, mbh, q0, rng, **opts)
    bits = E.i_header(s, q=q0, per_mb_rl=1 if im.per_mb else 0, rl_chroma=im.rl_chroma, rl=im.rl, dc=im.dct) + im.frame_bits()
    return bits, (im.planes if not s['loop'] else [W8.loop_filter(p, q0) for p in im.planes])


def check(n, seed, mbw=4, mbh=3, frames=2, verbose=3, sw=None, rnd_flip=True, only=None, lf_rule='all',
          everything=False, key_odds=0.0, rnd_after_key=0, fixed_slices=0, **kw):
    """n random sequences: a WMV 8 key frame, then `frames` frames (P, or with key_odds another key frame), each
    picture compared with Windows'. everything: random switches per sequence and every option per frame."""
    rng = random.Random(seed)
    bad = 0
    for t in range(n):
        swd = dict(dict(mspel=0, loop=0, abt=0, j=0, tlmv=0, per_mb=0), **(sw or {}))
        if everything:
            swd = {k: rng.randrange(2) for k in ('mspel', 'loop', 'abt', 'tlmv', 'per_mb')}
            swd.update(j=rng.randrange(2), slices=rng.randrange(1, 8), kbit=rng.choice([20, 40, 100, 128, 129, 300, 2047]))
            if fixed_slices:
                swd['slices'] = fixed_slices
            frames, key_odds = rng.randrange(1, 6), 0.15
        priv = E.settings(**swd)
        s = E.switches(priv)
        bits, prev = key_frame(rng, s, mbw, mbh, everything)
        units, want, models, rnd = [bits], [prev], [None], 0
        for j in range(frames):
            if rng.random() < key_odds:
                bits, prev = key_frame(rng, s, mbw, mbh, everything)
                units.append(bits)
                want.append(prev)
                models.append(None)
                rnd = rnd_after_key
                continue
            q = rng.randrange(1, 32)
            opts = dict(kw)
            if everything:
                a, b = sorted((rng.random(), rng.random()))
                opts.update(esc_odds=rng.choice([0, 0.1, 0.3]), odds=(a, b - a, 1 - b), coded_odds=rng.random(),
                            max_codes=rng.randrange(1, 8), inside=rng.random() < 0.5, vrange=rng.choice([4, 12, 30]))
                opts['skip_mode'] = rng.randrange(1, 4) if a > 0 else rng.randrange(4)
            if s['per_mb'] and 'per_mb' not in kw:
                opts['per_mb'] = rng.random() < 0.6
            mspel = opts.pop('mspel', None)
            if mspel is None:
                mspel = rng.randrange(2) if s['mspel'] else 0
            if s['abt'] and 'abt_type' not in kw:
                opts['abt_type'] = rng.randrange(3)
            if s['abt'] and 'abt_per_mb' not in kw:
                opts['abt_per_mb'] = rng.random() < 0.5
            pm = PModel8(prev, mbw, mbh, q, rng, rnd, rl=rng.randrange(3), mv_table=rng.randrange(2),
                         cbp_sel=rng.randrange(3), dc_table=rng.randrange(2), sw=s, mspel=mspel, **opts)
            units.append(pm.p_bits())
            if s['loop']:
                pm.planes = [W8.loop_filter(p, q, edges=edge_rule(pm, i, lf_rule)) for i, p in enumerate(pm.planes)]
            want.append(pm.planes)
            models.append(pm)
            prev = pm.planes
            rnd = rnd ^ 1 if rnd_flip else rnd
        if only is not None and t != only:
            continue
        fr, _ = E.sequence(priv, 16 * mbw, 16 * mbh, units)
        frames = len(units) - 1
        msgs = []
        if len(fr) != frames + 1:
            msgs.append('%d of %d pictures' % (len(fr), frames + 1))
        for j, f in enumerate(fr[:frames + 1]):
            d = [np.argwhere(f[i].astype(int) != want[j][i]) for i in range(3)]
            if any(len(x) for x in d):
                msgs.append('picture %d: %s' % (j, ', '.join('plane %d %d samples, first %s' % (i, len(x), x[0].tolist())
                                                            for i, x in enumerate(d) if len(x))))
                if models[j] is not None:
                    bad_mbs = sorted({(int(x) // (16, 8, 8)[i], int(y) // (16, 8, 8)[i]) for i in range(3) for y, x in d[i]})
                    msgs.append('macroblocks %s' % ', '.join('(%d,%d) %s' % (a, b, models[j].kinds.get((a, b)))
                                                              for a, b in bad_mbs[:4]))
                break
        if only is not None:
            return fr, want, models, msgs
        if msgs:
            bad += 1
            if bad <= verbose:
                print('sequence %d: %s' % (t, '; '.join(msgs)))
    print('%d of %d sequences exact' % (n - bad, n))
    return bad
