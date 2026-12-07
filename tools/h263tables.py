# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writes src/h263_tables.h from the text of ITU-T Rec. H.263 (01/2005).

The tables are read from build/specs/h263/H263_raw8.txt, which is `pdftotext -raw` of the Recommendation's PDF
(converted to UTF-8): Table 7 and 8 (MCBPC), 12 (CBPY), 14 (MVD), 16 (TCOEF) and I.2 (Annex I's intra TCOEF). Each
table is checked: its rows numbered in order, each code's length as the table gives it, and the codes a prefix code
(the Kraft sums, below 1 by the runs of zeros left to start codes, go in the header's comment).

    py -3.11 tools/h263tables.py [--check]   (--check: only say whether src/h263_tables.h matches)
"""
import os, re, sys
from fractions import Fraction

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SPEC = os.path.join(ROOT, 'build', 'specs', 'h263', 'H263_raw8.txt')
OUT = os.path.join(ROOT, 'src', 'h263_tables.h')


def lines_after(text, title, count):
    """The rows of a table: every line after its title (and its repeats on later pages) that starts with a number."""
    at = text.index(title)
    rows = []
    for line in text[at:].splitlines()[1:]:
        if re.match(r'^\d+ ', line) and 'ITU-T Rec.' not in line: # not a page footer
            rows.append(line.split())
            if len(rows) == count:
                break
    return rows


def bits(s):
    return s.replace(' ', '')


def check_prefix(name, codes, unused=0):
    """codes: bit strings. Prefix-free, and the Kraft sum 1 less 2^-len of the unused codes."""
    for a in codes:
        for b in codes:
            if a is not b and b.startswith(a):
                sys.exit('%s: %s is a prefix of %s' % (name, a, b))
    k = sum(Fraction(1, 2 ** len(c)) for c in codes)
    if k > 1:
        sys.exit('%s: Kraft sum %s' % (name, k))
    return k


def mcbpc(text, title, count):
    rows = lines_after(text, title, count)
    out = []
    for i, r in enumerate(rows):
        if int(r[0]) != i:
            sys.exit('%s: row %d is numbered %s' % (title, i, r[0]))
        if r[1] == 'Stuffing':
            mbtype, cbpc, n, code = -1, 0, int(r[3]), bits(''.join(r[4:]))
        else:
            mbtype, cbpc, n, code = int(r[1]), int(r[2], 2), int(r[3]), bits(''.join(r[4:]))
        if len(code) != n:
            sys.exit('%s: row %d: %d bits, but %s' % (title, i, n, code))
        out.append((code, mbtype, cbpc))
    return out


def cbpy(text):
    # The rows come apart over several lines: index and first pair, then the other three pairs, then bits and code
    at = text.index('Table 12/H.263 - VLC table for CBPY')
    toks = text[at:].split('Code', 1)[1].split()
    out = []
    i = 0
    for idx in range(16):
        if int(toks[i]) != idx:
            sys.exit('CBPY: row %d is numbered %s' % (idx, toks[i]))
        intra = toks[i + 1] + toks[i + 2]
        inter = toks[i + 3] + toks[i + 4]
        n = int(toks[i + 5])
        code = ''
        i += 6
        while len(code) < n:
            code += toks[i]
            i += 1
        if len(code) != n:
            sys.exit('CBPY: row %d: %d bits, but %s' % (idx, n, code))
        if int(intra, 2) != idx or int(inter, 2) != 15 - idx:
            sys.exit('CBPY: row %d: patterns %s %s' % (idx, intra, inter))
        out.append(code)
    return out


def mvd(text):
    rows = lines_after(text, 'Table 14/H.263 - VLC table for MVD', 64)
    out = []
    for i, r in enumerate(rows):
        if int(r[0]) != i:
            sys.exit('MVD: row %d is numbered %s' % (i, r[0]))
        vec = Fraction(r[1])
        if i == 32:
            n, code = int(r[2]), bits(''.join(r[3:]))
        else:
            n, code = int(r[3]), bits(''.join(r[4:]))
            if abs(Fraction(r[2]) - vec) != 32:
                sys.exit('MVD: row %d: %s and %s' % (i, r[1], r[2]))
        if len(code) != n or vec * 2 != i - 32:
            sys.exit('MVD: row %d: %s' % (i, ' '.join(r)))
        out.append(code)
    return out


def tcoef(text, title):
    rows = lines_after(text, title, 103)
    out = []
    for i, r in enumerate(rows[:102]):
        if int(r[0]) != i:
            sys.exit('%s: row %d is numbered %s' % (title, i, r[0]))
        last, run, level, n = int(r[1]), int(r[2]), int(r[3]), int(r[4])
        code = bits(''.join(r[5:]))
        if not code.endswith('s') or len(code) != n:
            sys.exit('%s: row %d: %s' % (title, i, ' '.join(r)))
        out.append((code[:-1], last, run, level))
    esc = rows[102]
    if esc[1] != 'ESCAPE' or bits(''.join(esc[3:])) != '0000011':
        sys.exit('%s: the escape row is %s' % (title, ' '.join(esc)))
    return out


def c_codes(name, codes):
    return 'static const H263Code %s[%d] = {\n%s\n};\n' % (name, len(codes), '\n'.join(
        '    { 0x%04x, %2d },%s' % (int(c, 2), len(c), '' if j % 4 != 3 else '') for j, c in enumerate(codes)))


def main():
    text = open(SPEC, encoding='utf-8').read()
    mi = mcbpc(text, 'Table 7/H.263 - VLC table for MCBPC (for I-pictures)', 9)
    mp = mcbpc(text, 'Table 8/H.263 - VLC table for MCBPC (for P-pictures)', 25)
    cy = cbpy(text)
    mv = mvd(text)
    t16 = tcoef(text, 'Table 16/H.263 - VLC table for TCOEF')
    ti2 = tcoef(text, 'Table I.2/H.263 - VLC for INTRA TCOEF')
    if [c for c, *_ in t16] != [c for c, *_ in ti2] or [t[1] for t in t16] != [t[1] for t in ti2]:
        sys.exit('Table I.2 should reuse Table 16\'s codes and LAST values')
    # Prefix codes, none complete: the strings of zeros a start code begins with are left out of each
    ks = {
        'MCBPC I': check_prefix('MCBPC I', [c for c, *_ in mi]),
        'MCBPC P': check_prefix('MCBPC P', [c for c, *_ in mp]),
        'CBPY': check_prefix('CBPY', cy),
        'MVD': check_prefix('MVD', mv),
        'TCOEF': check_prefix('TCOEF', [c for c, *_ in t16] + ['0000011']),
    }
    lines = ['// SPDX-License-Identifier: MIT',
             '// Copyright (c) 2026 Kyle Tucker. See LICENSE.',
             '// h263_tables.h - the variable length codes of ITU-T Rec. H.263 (01/2005), written by tools/h263tables.py from',
             '// the Recommendation\'s text: Tables 7 and 8 (MCBPC), 12 (CBPY), 14 (MVD), 16 (TCOEF) and I.2 (intra TCOEF).',
             '// Kraft sums: ' + ', '.join('%s %s' % (k, v) for k, v in ks.items()) + '.',
             '#pragma once',
             '#include <stdint.h>',
             '',
             'typedef struct H263Code {',
             '    uint16_t code; // the bits, the first one highest',
             '    uint8_t len;',
             '} H263Code;',
             '',
             '// MCBPC: index i is Table 7/8\'s row i; its macroblock type (-1: stuffing) and chroma pattern (bit 1 Cb, bit 0 Cr)']
    lines.append(c_codes('h263_mcbpc_i_codes', [c for c, *_ in mi]))
    lines.append('static const int8_t h263_mcbpc_i_type[9] = { %s };' % ', '.join(str(t) for _, t, _ in mi))
    lines.append('static const uint8_t h263_mcbpc_i_cbpc[9] = { %s };\n' % ', '.join(str(c) for _, _, c in mi))
    lines.append(c_codes('h263_mcbpc_p_codes', [c for c, *_ in mp]))
    lines.append('static const int8_t h263_mcbpc_p_type[25] = { %s };' % ', '.join(str(t) for _, t, _ in mp))
    lines.append('static const uint8_t h263_mcbpc_p_cbpc[25] = { %s };\n' % ', '.join(str(c) for _, _, c in mp))
    lines.append('// CBPY: row i is the intra pattern i (bit 3 block 1 ... bit 0 block 4); inter macroblocks take 15 - i')
    lines.append(c_codes('h263_cbpy_codes', cy))
    lines.append('// MVD: row i is the difference i - 32 half samples (or that +-64, Table 14\'s second column)')
    lines.append(c_codes('h263_mvd_codes', mv))
    lines.append('// TCOEF: Table 16\'s 102 codes, without the sign bit; row 102 is the escape')
    lines.append(c_codes('h263_tcoef_codes', [c for c, *_ in t16] + ['0000011']))
    for name, t in (('inter', t16), ('intra', ti2)):
        lines.append('// Table %s: LAST, RUN, |LEVEL| of each row' % ('16' if name == 'inter' else 'I.2'))
        lines.append('static const uint8_t h263_tcoef_%s[102][3] = {\n%s\n};\n' % (name, '\n'.join(
            '    ' + ' '.join('{ %d, %2d, %2d },' % tuple(x[1:]) for x in t[j:j + 6]) for j in range(0, 102, 6))))
    src = '\n'.join(lines).rstrip() + '\n'
    if '--check' in sys.argv:
        same = os.path.exists(OUT) and open(OUT, encoding='utf-8').read() == src
        print('src/h263_tables.h %s the Recommendation\'s tables' % ('matches' if same else 'does NOT match'))
        sys.exit(0 if same else 1)
    with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
        f.write(src)
    print('wrote', OUT, ks)


if __name__ == '__main__':
    main()
