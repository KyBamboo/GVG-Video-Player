# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writes src/wmv8x8_tables.h: the tables of GVG's X8 key-frame decoder (src/wmv8x8.c), from what was walked and
measured here (README "X8"): the sixteen DC tables (as classes: a prefix, extra bits, a sign), the 32 AC tables, the
six orientation tables, the three scans, the quantisation matrix and the smooth prediction's weights. Each code table
is checked prefix-free and complete on the way, and each DC table's classes expand back to its every code.

  python x8tables_c.py
"""
import os, json
import w8lib as L

OUT = os.path.join(os.path.dirname(os.path.dirname(L.HERE)), 'src', 'wmv8x8_tables.h')
D = lambda name: json.load(open(os.path.join(L.DATA, name)))


def ub(v, n):
    return format(v, '0%db' % n) if n else ''


def check(name, codes):
    s = sorted(codes)
    for x, y in zip(s, s[1:]):
        assert not y.startswith(x), '%s: %s is a prefix of %s' % (name, x, y)
    assert abs(sum(2.0 ** -len(c) for c in codes) - 1) < 1e-12, name
    assert max(len(c) for c in codes) <= 31, name


def dc_classes(rows):
    """[(prefix, kind, n extra bits (-1: one code, no sign), base level)] covering rows exactly"""
    have = {b: (k, lv) for b, k, lv in rows}
    done, out = set(), []
    for b, k, lv in sorted(rows, key=lambda r: (len(r[0]), r[0])):
        if b in done:
            continue
        found = None
        for n in range(8, -1, -1):
            pre = b[:len(b) - n - 1]
            if len(pre) < 1:
                continue
            base = have.get(pre + ub(0, n) + '0')
            if not base or base[0] != k or base[1] is None or base[1] <= 0:
                continue
            base = base[1]
            if all(have.get(pre + ub(e, n) + s) == (k, (base + e) * (1 if s == '0' else -1))
                   for e in range(2 ** n) for s in '01'):
                found = (pre, k, n, base)
                break
        if found is None:
            found = (b, k, -1, lv)
        out.append(found)
        pre, k2, n, base = found
        if n < 0:
            done.add(pre)
        else:
            done.update(pre + ub(e, n) + s for e in range(2 ** n) for s in '01')
    # expand back
    exp = {}
    for pre, k, n, base in out:
        if n < 0:
            exp[pre] = (k, base)
        else:
            for e in range(2 ** n):
                for s in '01':
                    exp[pre + ub(e, n) + s] = (k, (base + e) * (1 if s == '0' else -1))
    assert exp == have
    return out


def entries(items):
    return '\n'.join('    ' + ', '.join(items[i:i + 4]) + ',' for i in range(0, len(items), 4))


out = ['// SPDX-License-Identifier: MIT', '// Copyright (c) 2026 Kyle Tucker. See LICENSE.',
       '// wmv8x8_tables.h - the tables of src/wmv8x8.c (WMV 8 X8 key frames), every one walked or measured through',
       "// Windows' decoder (tools/wmv8probe, README \"X8\"). Written by tools/wmv8probe/x8tables_c.py; only included by",
       '// wmv8x8.c.', '#pragma once', '',
       'typedef struct X8Code {', '    uint32_t code;', '    uint8_t len;',
       '    uint8_t a, b; // DC: a = 1 AC follows, b = extra bits + 1 (0: no sign); AC: a = kind, b = run; orientation: a = symbol',
       '    int16_t c;    // DC: the base level; AC: the level', '} X8Code;', '']

# DC: [set][table] classes
sets = (('lq', D('x8_dc_lq_full.json')), ('hq', D('x8_dc_hq_full.json')))
allc, starts = [], []
for name, tabs in sets:
    for t in range(8):
        rows = tabs[str(t)]
        check('dc %s %d' % (name, t), [r[0] for r in rows])
        for k in ('final', 'ac'):
            assert sorted(r[2] for r in rows if r[1] == k) == list(range(-256, 257)), (name, t, k)
        cl = dc_classes(rows)
        starts.append(len(allc))
        allc += cl
starts.append(len(allc))
out.append('// DC (x8_dc_*.py): classes of the eight tables below q 13 then the eight from 13; level = (base + extra) with a')
out.append('// sign bit after the extra bits (b > 0), or base alone (b = 0)')
out.append('static const X8Code x8_dc_class[%d] = {' % len(allc))
out.append(entries(['{ 0x%x, %d, %d, %d, %d }' % (int(p, 2), len(p), k == 'ac', n + 1, base) for p, k, n, base in allc]))
out.append('};')
out.append('static const uint16_t x8_dc_start[17] = { %s };' % ', '.join(str(s) for s in starts))
out.append('')

# AC: [set][table][343]
T = D('x8_tables.json')
out.append('// AC (x8_tables.py, x8_tables_fix.py): sets lq_b0, lq_m0 (q 6-12: block 0 / modes 2-3, modes 0-1), hq_b0, hq_m0')
out.append('// (from q 13); a = 0 not last, 1 last, 2 escape with a 4-bit level, 3 with a 7-bit level, 4 unusable')
out.append('static const X8Code x8_ac[4][8][343] = {')
for s in ('lq_b0', 'lq_m0', 'hq_b0', 'hq_m0'):
    out.append('  {')
    for t in range(8):
        tt = T['ac'][s][str(t)]
        rows = [(c, int(last), run, lv) for c, last, run, lv in tt['codes']]
        rows += [(tt['esc4'], 2, 0, 0), (tt['esc7'], 3, 0, 0)] + [(d, 4, 0, 0) for d in tt['dead']]
        check('ac %s %d' % (s, t), [r[0] for r in rows])
        assert len(rows) == 343
        out.append('  {')
        out.append(entries(['{ 0x%x, %d, %d, %d, %d }' % (int(c, 2), len(c), a, b, cc) for c, a, b, cc in rows]))
        out.append('  },')
    out.append('  },')
out.append('};')
out.append('')

# orientation: lq 4 tables (2 bits), hq 2 (1 bit); index = symbol
out.append('// orientation codes (x8_orient_tables.py): below q 13 four tables chosen by 2 bits, from 13 two by 1 bit; a = symbol')
for s, n in (('lq', 4), ('hq', 2)):
    out.append('static const X8Code x8_orient_%s[%d][12] = {' % (s, n))
    for t in range(n):
        key = ub(t, 2 if s == 'lq' else 1)
        codes = T['orient'][s][key]
        check('orient %s %s' % (s, key), codes)
        out.append('  {')
        out.append(entries(['{ 0x%x, %d, %d, 0, 0 }' % (int(c, 2), len(c), sym) for sym, c in enumerate(codes)]))
        out.append('  },')
    out.append('};')
out.append('')

# scans: A, B, C as raster indexes (v * 8 + u)
out.append('// scans (x8_scans.py): A (predictions 0, 5, 6, 7), B (1, 4, 8, 11), C (2, 3, 9, 10); place -> v * 8 + u')
out.append('static const uint8_t x8_scan[3][64] = {')
for s in 'ABC':
    sc = T['scans'][s]
    assert sorted(v * 8 + u for v, u in sc) == list(range(64))
    out.append('    { %s },' % ', '.join(str(v * 8 + u) for v, u in sc))
out.append('};')
out.append('')

qm = [256] + [t[0] for t in D('x8_qmatrix_T.json')[1:]]
out.append('// quantisation matrix by scan place (x8_qmatrix2.py; place 53 454 or 455, not told apart)')
out.append('static const uint16_t x8_qm[64] = { %s };' % ', '.join(str(v) for v in qm))
out.append('')
sw = D('x8_smooth_weights.json')
out.append('// prediction 0, the smooth one (x8_pred_smooth.py): per pixel (y * 8 + x) the weights of the top and left sums')
out.append('static const uint16_t x8_smooth[64][2] = {')
out.append(entries(['{ %d, %d }' % tuple(sw['%d%d' % (y, x)][:2]) for y in range(8) for x in range(8)]))
out.append('};')
out.append('')
open(OUT, 'w', newline='\n').write('\n'.join(out))
print('wrote %s: %d DC classes in 16 tables, 32 AC tables, 6 orientation tables' % (OUT, len(allc)))
