# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""A model of WMV 7 key frames from what has been measured (README): the code tables with runs (from the scans),
the DC scale, dequantisation and the inverse transform, to write random frames and say what Windows should make of
them."""
import json, math, os, random
import numpy as np
import w8lib as L, w7lab as K

D = lambda name: json.load(open(os.path.join(L.DATA, name)))
DCJ, ACJ, SCANS = D('dc_codes.json'), D('ac_codes.json'), D('scans.json')
SCAN = {k: [tuple(p) for p in v] for k, v in SCANS.items()}
S0 = SCAN['intra']


def ac_table(name):
    """[(code, last, run, level)] of a table (runs from the codes' places after the DC under the plain scan), the
    escape code."""
    out = []
    for code, e in ACJ[name]['codes'].items():
        out.append((code, e[0], S0.index(tuple(e[1])) - 1, e[2]))
    return out, ACJ[name]['escape']


def dc_scale(q):
    return 8 if q < 4 else (q >> 1) + 6


def dc_pred0(q):
    s = dc_scale(q)
    return (1024 + s // 2) // s


_COS = np.array([[(math.sqrt(0.5) if u == 0 else 1.0) / 2 * math.cos((2 * x + 1) * u * math.pi / 16) for u in range(8)]
                 for x in range(8)])


def idct_exact(c):
    """Pixels from coefficients: the exact transform in doubles, rounded half up."""
    s = _COS @ c @ _COS.T
    return np.floor(s + 0.5 + 1e-9).astype(int)


def dequant_ac(level, q):
    if level == 0:
        return 0
    v = 2 * q * abs(level) + ((q - 1) | 1)
    return v if level > 0 else -v


class Esc3:
    """The escape's third form's lengths (chosen for the frame here): stated by the first such escape of a frame,
    then kept. `stated` says whether they have been written yet."""

    def __init__(self, q, rng):
        self.q = q
        self.ll = rng.randrange(2, 10 if q < 8 else 9)
        self.rl = rng.randrange(3, 7)
        self.stated = False

    def bits(self, last, run, level):
        """The bits after escape + 00 for (last, run, signed level)."""
        s = str(last)
        if not self.stated:
            if self.q < 8:
                s += ub(self.ll, 3) if self.ll < 8 else '000' + ub(self.ll - 8, 1)
            else:
                s += '0' * (self.ll - 2) + ('1' if self.ll < 8 else '')
            s += ub(self.rl - 3, 2)
            self.stated = True
        return s + ub(run, self.rl) + ('1' if level < 0 else '0') + ub(abs(level), self.ll)


def ub(v, n):
    return format(v, '0%db' % n) if n else ''


class RandomBlocks:
    """Random intra blocks from a table: bits and coefficients (in scan order positions). With esc_odds, some
    coefficients go through the escape: form 1 (level + the table's largest for its last and run), form 2 (run +
    the table's largest for its last and level, + 1), form 3 (fixed fields, Esc3)."""

    def __init__(self, name, rng, esc_odds=0.0):
        self.codes, self.esc = ac_table(name)
        self.rng, self.esc_odds = rng, esc_odds
        self.more = [c for c in self.codes if c[1] == 0]
        self.last = [c for c in self.codes if c[1] == 1]
        self.max_level, self.max_run = {}, {}
        for code, last, run, level in self.codes:
            self.max_level[(last, run)] = max(self.max_level.get((last, run), 0), level)
            self.max_run[(last, level)] = max(self.max_run.get((last, level), -1), run)

    def block(self, max_codes=6, scan=S0, esc3=None, inter=False, last_pos=63):
        """(bits, {(v, u): level}) of a block with AC (inter: any coefficient, the first place the DC's): up to
        max_codes codes, positions inside the block (last_pos: the scan's last place, 31 for WMV 8's halves)."""
        stated = esc3.stated if esc3 else False
        bits, coefs = self._block(max_codes, scan, esc3, -1 if inter else 0, last_pos)
        if bits is None and esc3:
            esc3.stated = stated  # (the block is dropped, and its escape's lengths with it)
        return bits, coefs

    def _block(self, max_codes, scan, esc3, pos, last_pos=63):
        bits, coefs = '', {}
        n = self.rng.randrange(max_codes)
        for i in range(n + 1):
            last_wanted = 1 if i == n else 0
            pool = self.last if last_wanted else self.more
            choices = [c for c in pool if pos + c[2] + 1 <= last_pos]
            if not choices:
                break
            code, last, run, level = self.rng.choice(choices)
            sign = self.rng.randrange(2)
            form = self.rng.randrange(1, 4) if self.rng.random() < self.esc_odds else 0
            if form == 1:
                level += self.max_level[(last, run)]
                bits += self.esc + '1' + code + str(sign)
            elif form == 2 and pos + run + self.max_run[(last, level)] + 2 <= last_pos:
                run += self.max_run[(last, level)] + 1
                bits += self.esc + '01' + code + str(sign)
            elif form == 3 and esc3 is not None:
                run = self.rng.randrange(0, min(last_pos - pos, 1 << esc3.rl))
                level = self.rng.randrange(1, min(60, 1 << esc3.ll))
                bits += self.esc + '00' + esc3.bits(last, run, -level if sign else level)
            else:
                bits += code + str(sign)
            pos += run + 1
            if pos > last_pos:
                return None, None
            coefs[scan[pos]] = -level if sign else level
            if last:
                return bits, coefs
        return None, None
