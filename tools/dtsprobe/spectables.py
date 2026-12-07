# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The tables of ETSI TS 102 114's Annex D, read from the spec's PDF (V1.6.1) with PyMuPDF.

Words are taken by their place on the page: plain text loses which column a number was in.
Each table is checked as it is read: every Huffman book must be complete (Kraft sum 1), and
numbered tables must have all their rows. The two VQ code books aren't printed in any edition
this project opened: see measure_vq.py.

load(path) gives a dict of the tables; run it alone for a summary.
"""
import re, sys
from fractions import Fraction
import fitz

FIRST, LAST = 215, 268  # Annex D's pages, up to D.9


def num(s):
    return float(s.replace(',', '.'))


def page_rows(page):
    """(y, [(x centre, word)...]) for each line of words, furniture left out."""
    rows = []
    for x0, y0, x1, y1, t, *_ in sorted(page.get_text('words'), key=lambda w: (w[1], w[0])):
        if y0 < 60 or t == 'ETSI':  # the header and footer
            continue
        if rows and abs(rows[-1][0] - y0) < 2.5:
            rows[-1][1].append(((x0 + x1) / 2, t))
        else:
            rows.append((y0, [((x0 + x1) / 2, t)]))
    for _, r in rows:
        r.sort()
    return rows


def sections(doc):
    """Annex D's rows by clause: {'D.1.1': [row, ...]}."""
    out, cur = {}, None
    for p in range(FIRST - 1, LAST):
        for y, r in page_rows(doc[p]):
            m = re.fullmatch(r'D\.\d+(\.\d+)?', r[0][1])
            if m and not re.fullmatch(r'-?\d', r[0][1]):
                cur = r[0][1]
                out.setdefault(cur, [])
                continue
            if cur:
                out[cur].append(r)
    return out


def rms(rows, count):
    out = {}
    for r in rows:
        t = [w for _, w in r]
        i = 0
        while i + 1 < len(t):
            if re.fullmatch(r'\d+', t[i]) and re.fullmatch(r'\d+', t[i + 1]) and int(t[i]) < count and int(t[i]) not in out:
                out[int(t[i])] = int(t[i + 1])
                i += 2
            else:
                i += 1
    valid = 0  # the last indexes are marked invalid
    while valid in out:
        valid += 1
    assert valid >= count - 4, valid
    table = [out[i] for i in range(valid)]
    assert all(a <= b for a, b in zip(table, table[1:])), 'scale factors must rise'
    return table + [table[-1]] * (count - valid)


def steps(rows):
    out = {}
    for r in rows:
        t = [w for _, w in r]
        if len(t) >= 2 and re.fullmatch(r'\d+', t[0]) and re.fullmatch(r'\d+', t[1]):
            out[int(t[0])] = int(t[1])
    table = [out[i] for i in range(27)]
    assert table[1:] == sorted(table[1:], reverse=True), table
    return table


def joint(rows):
    out = {}
    for r in rows:
        t = [w for _, w in r]
        for i in range(len(t) - 1):
            if re.fullmatch(r'\d+', t[i]) and re.fullmatch(r'\d+(,\d+)?', t[i + 1]) and int(t[i]) not in out and int(t[i]) <= 128:
                if i % 2 == 0:
                    out[int(t[i])] = num(t[i + 1])
    return [out[i] for i in range(129)]


def huffman(sec):
    """Every 'Table X' in the D.5 clauses as lists of (level, length, code). Tables stand side by
    side and run over pages: each row's threes of numbers belong to the heading nearest above them."""
    books, active = {}, []
    for clause in sorted((k for k in sec if k.startswith('D.5.')), key=lambda k: int(k.split('.')[2])):
        active = []
        for r in sec[clause]:
            words = [w for _, w in r]
            heads = [(r[i + 1][0], r[i + 1][1]) for i in range(len(r) - 1)
                     if r[i][1] == 'Table' and re.fullmatch(r'[A-Z]+\d+', r[i + 1][1])]
            if heads:
                for x, name in heads:
                    books[name] = []
                    active = [a for a in active if abs(a[0] - x) > 40] + [(x, name)]
                continue
            nums = []
            for x, w in r:  # thousands stand apart: "2 580"
                if nums and x - nums[-1][0] < 22 and re.fullmatch(r'\d{3}', w) and re.fullmatch(r'\d+', nums[-1][1]):
                    nums[-1] = (nums[-1][0], nums[-1][1] + w)
                elif re.fullmatch(r'-?\d+', w):
                    nums.append((x, w))
                else:
                    nums = None
                    break
            if not nums or len(nums) % 3 or not active:
                continue
            for k in range(0, len(nums), 3):
                x = nums[k + 1][0]
                name = min(active, key=lambda a: abs(a[0] - x))[1]
                books[name].append((int(nums[k][1]), int(nums[k + 1][1]), int(nums[k + 2][1])))
    # V1.6.1's D129 prints a +37 twice: the second is -37
    d129 = books['D129']
    twice = [i for i, row in enumerate(d129) if row[0] == 37]
    assert len(twice) == 2
    d129[twice[1]] = (-37,) + d129[twice[1]][1:]
    for k, v in books.items():
        kraft = sum(Fraction(1, 1 << n) for _, n, _ in v)
        if kraft != 1:  # V1.6.1's D65 stops at +-30, four 15-bit codes short: see measure_vq.py
            assert k == 'D65' and kraft == 1 - Fraction(4, 1 << 15), (k, str(kraft), len(v))
        assert len({(n, c) for _, n, c in v}) == len(v), k
        assert len({x for x, _, _ in v}) == len(v), k
    return books


def fir(rows):
    """The D.8 filters: four columns of 512: perfect, non-perfect, 64x LFE, 128x LFE."""
    out = {}
    for r in rows:
        t = [w for _, w in r]
        if len(t) >= 5 and re.fullmatch(r'\d+', t[0]) and all('e' in x for x in t[1:5]):
            out[int(t[0])] = [num(x) for x in t[1:5]]
    table = [out[i] for i in range(512)]
    return tuple([row[c] for row in table] for c in range(4))


def load(path):
    doc = fitz.open(path)
    sec = sections(doc)
    t = {}
    t['rms6'] = rms(sec['D.1.1'], 64)
    t['rms7'] = rms(sec['D.1.2'], 128)
    t['step_lossy'] = steps(sec['D.2.1'])
    t['step_lossless'] = steps(sec['D.2.2'])
    t['joint'] = joint(sec['D.3'])
    t['huff'] = huffman(sec)
    t['fir_perfect'], t['fir_lossy'], t['fir_lfe64'], t['fir_lfe128'] = fir(sec['D.8'])
    return t


if __name__ == '__main__':
    t = load(sys.argv[1])
    print('rms6', t['rms6'][:4], t['rms6'][-3:])
    print('rms7', t['rms7'][:4], t['rms7'][-3:])
    print('step lossy', t['step_lossy'][:6], t['step_lossy'][-2:])
    print('step lossless', t['step_lossless'][:6], t['step_lossless'][-2:])
    print('joint', t['joint'][:2], t['joint'][64], t['joint'][-1])
    print(len(t['huff']), 'books:', ' '.join('%s:%d' % (k, len(v)) for k, v in sorted(t['huff'].items())))
    for k in ('fir_perfect', 'fir_lossy', 'fir_lfe64', 'fir_lfe128'):
        v = t[k]
        print(k, v[0], v[255], v[256], v[511], 'sum', sum(v), 'symmetric to', max(abs(v[i] - v[511 - i]) for i in range(512)))
