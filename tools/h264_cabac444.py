# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Write src/h264_cabac_init444.h: the CABAC context initialisation values (m, n) that 4:4:4 adds (ctxIdx 460..1023
in ITU-T H.264 Tables 9-24 to 9-33: coded_block_flag of luma 8x8 blocks, and every residual context of Cb and Cr),
in the layout h264_sw_syntax.c keeps them, taken from the JM reference software's lcommon/inc/ctx_tables.h (JM keeps
its contexts by block type, Cb's and Cr's beside luma's).

Before writing, every luma and 4:2:0 chroma residual context JM has is checked against src/h264_cabac_init.h (ctxIdx
85..459, from the standard's tables): the same block type mapping, which then gives Cb's and Cr's.

Usage: python -I tools/h264_cabac444.py JM_CTX_TABLES_H [--check]
"""
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, '..', 'src')

# JM's context category (type2ctx_* in ldecod/src/cabac.c) of each block: (bcbp/one/abs, map/last)
JM = {
    ('Y', 'dc16'): (0, 0), ('Y', 'ac16'): (1, 1), ('Y', '4x4'): (4, 5), ('Y', '8x8'): (2, 2),
    ('C', 'dc'): (5, 6), ('C', 'ac'): (6, 7),
    ('Cb', 'dc16'): (10, 10), ('Cb', 'ac16'): (11, 11), ('Cb', '4x4'): (14, 15), ('Cb', '8x8'): (12, 12),
    ('Cr', 'dc16'): (16, 16), ('Cr', 'ac16'): (17, 17), ('Cr', '4x4'): (20, 21), ('Cr', '8x8'): (18, 18),
}
CATS = ('dc16', 'ac16', '4x4', '8x8') # the order of each component's contexts in the new layout


def parse_tables(path):
    """INIT_<NAME>_I / _P arrays of ctx_tables.h: {name: [model][category][ctx] = (m, n)}, models I, then P 0..2."""
    text = open(path).read()
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    text = re.sub(r'//[^\n]*', '', text)
    text = text.replace('CTX_UNUSED', '{0,64}').replace('CTX_UNDEF', '{0,63}')
    out = {}
    for m in re.finditer(r'INIT_(\w+?)_(I|P)\s*\[(\d+)\]\[(\d+)\]\[(\d+)\]\[2\]\s*=\s*\{(.*?)\};', text, re.S):
        name, kind, n0, n1, n2, body = m.group(1), m.group(2), int(m.group(3)), int(m.group(4)), int(m.group(5)), m.group(6)
        nums = [int(v) for v in re.findall(r'-?\d+', body)]
        if len(nums) != n0 * n1 * n2 * 2:
            raise SystemExit('INIT_%s_%s: %d numbers, expected %d' % (name, kind, len(nums), n0 * n1 * n2 * 2))
        arr = [[[(nums[((a * n1 + b) * n2 + c) * 2], nums[((a * n1 + b) * n2 + c) * 2 + 1]) for c in range(n2)]
                for b in range(n1)] for a in range(n0)]
        out.setdefault(name, [None] * 4)
        if kind == 'I':
            out[name][0] = arr[0]
        else:
            out[name][1:4] = arr
    return out


def parse_ours(path):
    """src/h264_cabac_init.h: [ctxIdx][column][2]"""
    rows = {}
    for line in open(path):
        m = re.match(r'\s*\{\s*(\{.*\})\s*\},\s*//\s*(\d+)', line)
        if m:
            vals = [int(v) for v in re.findall(r'-?\d+', m.group(1))]
            rows[int(m.group(2))] = [(vals[2 * k], vals[2 * k + 1]) for k in range(4)]
    return rows


def main():
    t = parse_tables(sys.argv[1])
    ours = parse_ours(os.path.join(SRC, 'h264_cabac_init.h'))

    def jm(element, comp, cat, inc, col):
        a, b = JM[(comp, cat)]
        if element == 'cbf':
            return t['BCBP'][col][a][inc]
        if element in ('sig', 'sig_fld', 'last', 'last_fld'):
            name = {'sig': 'MAP', 'sig_fld': 'FLD_MAP', 'last': 'LAST', 'last_fld': 'FLD_LAST'}[element]
            # (AC blocks: JM counts the coefficients from 1, leaving its context 0 unused)
            return t[name][col][b][inc + (cat in ('ac16', 'ac'))]
        return t['ONE'][col][a][inc] if inc < 5 else t['ABS'][col][a][inc - 5]

    # Check: our ctxIdx of each luma / 4:2:0 chroma context, and JM's value for it
    sig_off = {'dc16': 0, 'ac16': 15, '4x4': 29, 'dc': 44, 'ac': 47}
    sig_n = {'dc16': 15, 'ac16': 14, '4x4': 15, 'dc': 3, 'ac': 14}
    abs_off = {'dc16': 0, 'ac16': 10, '4x4': 20, 'dc': 30, 'ac': 39}
    cbf_off = {'dc16': 0, 'ac16': 4, '4x4': 8, 'dc': 12, 'ac': 16}
    checks = []
    for cat in ('dc16', 'ac16', '4x4', 'dc', 'ac'):
        comp = 'C' if cat in ('dc', 'ac') else 'Y'
        checks += [(85 + cbf_off[cat] + i, 'cbf', comp, cat, i) for i in range(4)]
        for base, el in ((105, 'sig'), (166, 'last'), (277, 'sig_fld'), (338, 'last_fld')):
            checks += [(base + sig_off[cat] + i, el, comp, cat, i) for i in range(sig_n[cat])]
        checks += [(227 + abs_off[cat] + i, 'abs', comp, cat, i) for i in range(10 if cat != 'dc' else 9)]
    for base, el, n in ((402, 'sig', 15), (417, 'last', 9), (436, 'sig_fld', 15), (451, 'last_fld', 9), (426, 'abs', 10)):
        checks += [(base + i, el, 'Y', '8x8', i) for i in range(n)]
    bad = 0
    for idx, el, comp, cat, inc in checks:
        for col in range(4):
            want = ours[idx][col]
            if want == (0, 0):
                continue # (unused in that kind of slice)
            got = jm(el, comp, cat, inc, col)
            if got != want:
                bad += 1
                print('ctxIdx %d column %d (%s %s %s %d): ours %s, JM %s' % (idx, col, el, comp, cat, inc, want, got))
    print('%d contexts checked against src/h264_cabac_init.h, %d differ' % (len(checks), bad))
    if bad:
        return 1

    # The new layout: luma 8x8 coded_block_flag, then per Cb and Cr: cbf [4 cats][4], sig, sig_fld, last, last_fld
    # [4 cats][15], abs [4 cats][10]
    rows, notes = [], []
    rows += [[jm('cbf', 'Y', '8x8', i, col) for col in range(4)] for i in range(4)]
    notes += ['luma 8x8 coded_block_flag %d' % i for i in range(4)]
    for comp in ('Cb', 'Cr'):
        for el, n in (('cbf', 4), ('sig', 15), ('sig_fld', 15), ('last', 15), ('last_fld', 15), ('abs', 10)):
            for cat in CATS:
                for i in range(n):
                    unused = cat == 'ac16' and n == 15 and i == 14 # (AC blocks: 14 significance contexts)
                    rows.append([(0, 64) if unused else jm(el, comp, cat, i, col) for col in range(4)])
                    notes.append('%s %s %s %d%s' % (comp, el, cat, i, ' (unused)' if unused else ''))
    lines = ['// h264_cabac_init444.h - CABAC context initialisation values (m, n) that 4:4:4 adds: coded_block_flag of',
             '// luma 8x8 blocks, then for Cb and for Cr each coded_block_flag [4][4], significant_coeff_flag frame and',
             '// field [4][15], last_significant_coeff_flag frame and field [4][15] and coeff_abs_level_minus1 [4][10], by',
             '// block (Intra16x16 DC, Intra16x16 AC, 4x4, 8x8). Columns as h264_cabac_init.h\'s. Written by',
             '// tools/h264_cabac444.py from the JM reference software (lcommon/inc/ctx_tables.h), whose luma values it checks',
             '// against h264_cabac_init.h. Only included by h264_sw_syntax.c.',
             '#pragma once', '', '#define H264_CABAC_444_COUNT %d' % len(rows), '',
             'static const int8_t h264_cabac_init444[H264_CABAC_444_COUNT][4][2] = {']
    for r, note in zip(rows, notes):
        lines.append('    { %s }, // %s' % (', '.join('{ %d, %d }' % v for v in r), note))
    lines.append('};')
    text = '\n'.join(lines) + '\n'
    path = os.path.join(SRC, 'h264_cabac_init444.h')
    if '--check' in sys.argv:
        same = os.path.exists(path) and open(path).read() == text
        print('src/h264_cabac_init444.h is %s' % ('up to date' if same else 'NOT what JM gives'))
        return 0 if same else 1
    open(path, 'w', newline='\n').write(text)
    print('wrote %s, %d contexts' % (path, len(rows)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
