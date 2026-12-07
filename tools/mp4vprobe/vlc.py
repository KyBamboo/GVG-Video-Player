# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writing coefficients with the measured tables (data/*.json): codes, and the escape's three modes as
hypothesised (and checked by esc_check.py):
  escape '0' + a code: its level plus LMAX(last, run), the largest level the table has for that last and run;
  escape '10' + a code: its run plus RMAX(last, level) + 1, RMAX the largest run the table has for that level;
  escape '11' + last (1) + run (6) + marker + level (12, two's complement) + marker."""
import json, os

HERE = os.path.dirname(os.path.abspath(__file__))


class Table:
    def __init__(self, name):
        d = json.load(open(os.path.join(HERE, 'data', name)))
        self.escape = d['escape']
        self.code = {(c[1], c[2], c[3]): c[0] for c in d['codes']}
        self.lmax, self.rmax = {}, {}
        for (last, run, level) in self.code:
            self.lmax[last, run] = max(self.lmax.get((last, run), 0), level)
            self.rmax[last, level] = max(self.rmax.get((last, level), -1), run)

    def event(self, last, run, level, mode=None):
        """Bits for one coefficient (level != 0), sign included. mode forces an escape mode (1, 2, 3)."""
        a, s = abs(level), '1' if level < 0 else '0'
        if mode is None and (last, run, a) in self.code:
            return self.code[last, run, a] + s
        if mode in (None, 1):
            lm = self.lmax.get((last, run), 0)
            if lm and (last, run, a - lm) in self.code:
                return self.escape + '0' + self.code[last, run, a - lm] + s
            if mode == 1:
                raise ValueError('no escape mode 1 for %s' % ((last, run, level),))
        if mode in (None, 2):
            rm = self.rmax.get((last, a), -1)
            if rm >= 0 and (last, run - rm - 1, a) in self.code:
                return self.escape + '10' + self.code[last, run - rm - 1, a] + s
            if mode == 2:
                raise ValueError('no escape mode 2 for %s' % ((last, run, level),))
        return self.escape + '11' + str(last) + format(run, '06b') + '1' + format(level & 0xfff, '012b') + '1'

    def block(self, coefs, start=1, modes=None):
        """coefs: [(zigzag position, level)] in order from `start`; bits for all of them."""
        out, at = [], start
        for i, (pos, lev) in enumerate(coefs):
            out.append(self.event(1 if i == len(coefs) - 1 else 0, pos - at, lev, modes[i] if modes else None))
            at = pos + 1
        return ''.join(out)


class Reversible:
    """The reversible tables (data/rvlc.json: one set of codewords, an intra and an inter meaning each): a codeword,
    then the sign; the escape 00001, last, run (6), marker, |level| (11), marker, 0000, sign."""

    def __init__(self, inter):
        d = json.load(open(os.path.join(HERE, 'data', 'rvlc.json')))
        self.code = {tuple(c[4:7] if inter else c[1:4]): c[0] for c in d['codes']}

    def event(self, last, run, level, mode=None):
        a, s = abs(level), '1' if level < 0 else '0'
        if mode is None and (last, run, a) in self.code:
            return self.code[last, run, a] + s
        return '00001' + str(last) + format(run, '06b') + '1' + format(a, '011b') + '1' + '0000' + s

    def block(self, coefs, start=1, modes=None):
        out, at = [], start
        for i, (pos, lev) in enumerate(coefs):
            out.append(self.event(1 if i == len(coefs) - 1 else 0, pos - at, lev, modes[i] if modes else None))
            at = pos + 1
        return ''.join(out)


_tables = {}


def table(intra_, reversible=False):
    """The coefficient table for a kind of block."""
    key = (intra_, reversible)
    if key not in _tables:
        _tables[key] = (Reversible(not intra_) if reversible else
                        Table('tcoef_intra.json' if intra_ else 'tcoef_inter.json'))
    return _tables[key]


INTRA = None


def intra():
    global INTRA
    if INTRA is None:
        INTRA = Table('tcoef_intra.json')
    return INTRA
