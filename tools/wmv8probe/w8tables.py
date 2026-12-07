# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writes src/wmv8_tables.h: the code tables and scans of GVG's WMV 7 and 8 decoder (src/wmv8.c), from what was
walked and measured here (data/*.json). Each table is checked complete (Kraft sum 1) and prefix-free on the way.

  python w8tables.py
"""
import json, os
import w8lib as L, w7model as M

OUT = os.path.join(os.path.dirname(os.path.dirname(L.HERE)), 'src', 'wmv8_tables.h')
D = lambda name: json.load(open(os.path.join(L.DATA, name)))


def check(name, codes):
    kraft = sum(2.0 ** -len(c) for c in codes)
    s = sorted(codes)
    for x, y in zip(s, s[1:]):
        assert not y.startswith(x), '%s: %s is a prefix of %s' % (name, x, y)
    assert abs(kraft - 1) < 1e-9 or name.startswith('ac_luma2') or name.startswith('ac_chroma2'), '%s: kraft %r' % (name, kraft)
    assert max(len(c) for c in codes) <= 31, name
    return kraft


def entries(rows):
    """rows: [(code string, a, b, c)] -> C initialisers, four to a line."""
    items = ['{ 0x%x, %d, %d, %d, %d }' % (int(c, 2), len(c), a, b, cc) for c, a, b, cc in rows]
    return '\n'.join('    ' + ', '.join(items[i:i + 4]) + ',' for i in range(0, len(items), 4))


out = ['// SPDX-License-Identifier: MIT', '// Copyright (c) 2026 Kyle Tucker. See LICENSE.',
       '// wmv8_tables.h - the code tables and scans of src/wmv8.c (WMV 7 and 8), every one walked or measured through',
       "// Windows' decoder (tools/wmv8probe). Written by tools/wmv8probe/w8tables.py; only included by wmv8.c.",
       '#pragma once', '',
       'typedef struct W8Code {', '    uint32_t code;', '    uint8_t len;', '    int8_t a, b, c;', '} W8Code;', '']

# DC: [luma0, chroma0, luma1, chroma1], symbol = magnitude 0..118, 119 the escape
dc = D('dc_codes.json')
out.append('// DC differences (dc_codes.py): luma and chroma of DC tables 0 and 1; symbol = magnitude, 119 the escape')
out.append('static const W8Code w8_dc[4][120] = {')
for name in ('luma0', 'chroma0', 'luma1', 'chroma1'):
    t = dc[name]
    rows = sorted(((c, v, 0, 0) for c, v in t['codes'].items()), key=lambda r: r[1]) + [(t['escape'], 119, 0, 0)]
    assert [r[1] for r in rows] == list(range(120)), name
    check('dc_' + name, [r[0] for r in rows])
    out.append('    {\n' + entries(rows) + '\n    },')
out.append('};\n')

# AC: intra luma 0-2, intra chroma 0-2; a = last, b = run, c = level; the escape last with a = -1
names = ['intra_luma0', 'intra_luma1', 'intra_luma2', 'intra_chroma0', 'intra_chroma1', 'intra_chroma2']
counts = []
out.append('// Coefficient codes (ac_codes.py): intra luma tables 0-2, intra chroma tables 0-2 (inter blocks use the chroma')
out.append('// ones); a = last, b = run, c = level, and the escape last (a = -1). Table 2 leaves 000000000 unused.')
bodies = []
for name in names:
    codes, esc = M.ac_table(name)
    rows = [(c, last, run, level) for c, last, run, level in codes] + [(esc, -1, 0, 0)]
    k = check('ac_' + name.replace('intra_', ''), [r[0] for r in rows])
    counts.append(len(rows))
    bodies.append('static const W8Code w8_ac_%s[%d] = {\n%s\n};' % (name.replace('intra_', ''), len(rows), entries(rows)))
out += bodies
out.append('static const W8Code *const w8_ac[6] = { w8_ac_luma0, w8_ac_luma1, w8_ac_luma2, w8_ac_chroma0, w8_ac_chroma1, w8_ac_chroma2 };')
out.append('static const int w8_ac_count[6] = { %s };\n' % ', '.join(map(str, counts)))

# key-frame pattern codes: a = the code's own bits (luma ones XOR the prediction)
mbi = D('mb_i_codes.json')
rows = [(c, v, 0, 0) for c, v in mbi.items()]
check('mb_i', [r[0] for r in rows])
out.append('// Key-frame pattern codes (mb_i_codes.py, block_pred.py): a = the six own bits, block 0 the highest')
out.append('static const W8Code w8_mb_i[64] = {\n%s\n};\n' % entries(rows))

# P macroblock codes: WMV 7's table, WMV 8's A, B, C; a = intra, b = pattern
out.append('// P-frame macroblock codes: a = intra, b = the six coded flags, block 0 the highest. WMV 7 (mb_p_codes.py), then')
out.append("// WMV 8's tables A, B, C (mb8_p_codes.py)")
for name, f in (('w8_mb_p7', 'mb_p_codes.json'),):
    rows = [(c, v[0], v[1], 0) for c, v in D(f).items()]
    check(name, [r[0] for r in rows])
    out.append('static const W8Code %s[128] = {\n%s\n};' % (name, entries(rows)))
out.append('static const W8Code w8_mb_p8[3][128] = {')
for n in 'ABC':
    rows = [(c, v[0], v[1], 0) for c, v in D('mb8_p_codes_%s.json' % n).items()]
    check('mb_p8_' + n, [r[0] for r in rows])
    out.append('    {\n' + entries(rows) + '\n    },')
out.append('};\n')

# vectors: a = x, b = y difference; the escape last (c = 1)
mv = D('mv_codes.json')
out.append('// Vector differences (mv_codes.py), tables 0 and 1: a = x, b = y in half pixels; the escape last (c = 1)')
out.append('static const W8Code w8_mv[2][1100] = {')
for t in ('0', '1'):
    rows = [(c, v[0], v[1], 0) for c, v in mv[t]['codes'].items()] + [(mv[t]['escape'], 0, 0, 1)]
    assert len(rows) == 1100
    check('mv' + t, [r[0] for r in rows])
    out.append('    {\n' + entries(rows) + '\n    },')
out.append('};\n')

# scans, as raster places
sc = D('scans.json')
out.append('// Scans (scan_orders.py, inter_scan.py, abt_scan.py) as raster places: 8x8 intra (no AC prediction), AC')
out.append('// prediction from the left and from the top, inter; the 8x4 half (row * 8 + column) and the 4x8 one (row * 4 + column)')
for name, key, w in (('w8_scan_intra', 'intra', 8), ('w8_scan_left', 'intra_acpred_left', 8), ('w8_scan_top', 'intra_acpred_top', 8),
                     ('w8_scan_inter', 'inter', 8), ('w8_scan_84', 'abt84', 8), ('w8_scan_48', 'abt48', 4)):
    s = [v * w + u for v, u in sc[key]]
    assert sorted(s) == list(range(len(s))), name
    out.append('static const uint8_t %s[%d] = { %s };' % (name, len(s), ', '.join(map(str, s))))
out.append('')
open(OUT, 'w', newline='\n').write('\n'.join(out))
print('wrote %s (%d bytes); AC table sizes %s' % (OUT, os.path.getsize(OUT), counts))
