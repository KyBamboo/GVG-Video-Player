# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writes src/vc1_tables.h from tools/wmvprobe/data: every code and scan order of src/vc1.c, as walked through Windows'
decoder (dc_codes.py, ac_codes.py, cbp_codes.py, ...).

  python vc1tables.py           write src/vc1_tables.h
  python vc1tables.py --check   only compare it with what would be written
"""
import json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data')
OUT = os.path.join(os.path.dirname(os.path.dirname(HERE)), 'src', 'vc1_tables.h')
AC_NAMES = ['hm_intra', 'hm_inter', 'lm_intra', 'lm_inter', 'mr_intra', 'mr_inter', 'hr_intra', 'hr_inter']

def load(name):
    return json.load(open(os.path.join(DATA, name)))

def scan_from(steps, first):
    """A scan order from the measuring: step k's new positions are the k-th coefficient and the known code's after it."""
    scan = [(0, 0), first]
    for new in steps:
        for p in new:
            p = tuple(p)
            if p not in scan:
                scan.append(p)
    return scan

def coded_pattern(true):
    """The pattern as coded, from the pattern walked (cbp_codes.py): the first macroblock's luma bits are each coded
    against a prediction from the blocks to the left (a), above left (b) and above (c): c unless b = c, then a."""
    y = [true >> 5 & 1, true >> 4 & 1, true >> 3 & 1, true >> 2 & 1]
    p3 = y[2] if y[0] == y[1] else y[1]  # a = y2, b = y0, c = y1
    return y[0] << 5 | (y[1] ^ y[0]) << 4 | (y[2] ^ y[0]) << 3 | (y[3] ^ p3) << 2 | (true & 3)

def rows(vals, per=16):
    return '\n'.join('    ' + ' '.join(v + ',' for v in vals[i:i + per]) for i in range(0, len(vals), per))

def code_rows(entries, per=4):
    return rows(['{ 0x%x, %d, %d, %d, %d }' % e for e in entries], per)

def render():
    s = ['// SPDX-License-Identifier: MIT', '// Copyright (c) 2026 Kyle Tucker. See LICENSE.',
         '// vc1_tables.h - the code tables and scan orders of src/vc1.c, every one walked or measured through Windows\'',
         '// decoder. Written by tools/wmvprobe/vc1tables.py; only included by vc1.c.', '#pragma once', '',
         'typedef struct Vc1Code {', '    uint32_t code;', '    uint8_t len, last, run, level;', '} Vc1Code;', '']
    s.append('enum { ' + ', '.join('VC1_AC_' + n.upper() for n in AC_NAMES) + ' };\n')

    # the scan orders
    sc = load('scans.json')
    ac = load('ac_codes.json')
    normal = scan_from(sc['normal'], tuple(sc['normal_first']))
    if len(normal) != 64:
        raise ValueError('intra scan has %d positions' % len(normal))
    index = {p: i for i, p in enumerate(normal)}

    # DC: symbols 0-118 the magnitudes, 119 the escape
    dc = load('dc_codes.json')
    s.append('static const Vc1Code vc1_dc_codes[4][120] = {')
    for name in ('luma0', 'chroma0', 'luma1', 'chroma1'):
        by = {v: c for c, v in dc[name]['codes'].items()}
        e = [(int(by[m], 2), len(by[m]), 0, 0, 0) for m in range(119)]
        e.append((int(dc[name]['escape'], 2), len(dc[name]['escape']), 0, 0, 0))
        s.append('    {\n' + code_rows(e) + '\n    },')
    s.append('};\n')

    # AC, with the escape last; the position in scan order gives the run
    counts, ptrs, dl, dr = [], [], [], []
    for name in AC_NAMES:
        t = ac[name]
        e = []
        for c, x in t['codes'].items():
            last, pos, level = x[0], tuple(x[1]), x[2]
            run = index[pos] - 1
            e.append((int(c, 2), len(c), last, run, level))
        e.sort(key=lambda r: (r[2], r[3], r[4]))
        dlv, drn = [[0] * 64, [0] * 64], [[0] * 64, [0] * 64]
        for (_, _, last, run, level) in e:
            dlv[last][run] = max(dlv[last][run], level)
            drn[last][level] = max(drn[last][level], run)
        e.append((int(t['escape'], 2), len(t['escape']), 0, 0, 0))
        s.append('static const Vc1Code vc1_ac_%s[%d] = {\n%s\n};' % (name, len(e), code_rows(e)))
        counts.append(len(e))
        ptrs.append('vc1_ac_' + name)
        dl.append(dlv)
        dr.append(drn)
    s.append('\nstatic const Vc1Code *const vc1_ac_codes[8] = { %s };' % ', '.join(ptrs))
    s.append('static const int vc1_ac_counts[8] = { %s };' % ', '.join(map(str, counts)))
    def arr3(name, a):
        out = ['static const uint8_t %s[8][2][64] = {' % name]
        for t in a:
            out.append('    {')
            for r in t:
                out.append('        { ' + ', '.join(map(str, r)) + ' },')
            out.append('    },')
        out.append('};')
        return out
    s += [''] + arr3('vc1_ac_delta_level', dl) + arr3('vc1_ac_delta_run', dr) + ['']

    # the intra coded block pattern, by pattern
    cbp = load('cbp_intra.json')
    by = {coded_pattern(v): c for c, v in cbp.items()}
    s.append('static const Vc1Code vc1_cbp_intra[64] = {\n%s\n};\n' % code_rows([(int(by[p], 2), len(by[p]), 0, 0, 0) for p in range(64)]))

    # the intra scans: 0 no AC prediction, 1 AC predicted from the left, 2 from above
    pred_left = scan_from(sc['left'], tuple(sc['left_first']))
    pred_top = scan_from(sc['top'], tuple(sc['top_first']))
    s.append('static const uint8_t vc1_scan_intra[3][64] = {')
    for sc_ in (normal, pred_left, pred_top):
        s.append('    {\n' + rows([str(v * 8 + u) for v, u in sc_]) + '\n    },')
    s.append('};\n')
    # interlaced frame I pictures, no AC prediction (iscan.py: the same for macroblocks by frame and by fields; with AC
    # prediction the orders above)
    si_ = load('scans_interlaced_i.json')
    il = [tuple(p) for p in si_['normal_frame']]
    if len(set(il)) != 64 or il != [tuple(p) for p in si_['normal_field']]:
        raise ValueError('interlaced intra scan')
    s.append('static const uint8_t vc1_scan_intra_interlaced[64] = {\n%s\n};\n' % rows([str(v * 8 + u) for v, u in il]))

    # the inter coded block pattern, by pattern
    cbpi = load('cbp_inter.json')
    s.append('static const Vc1Code vc1_cbp_inter[4][64] = {')
    for t in range(4):
        by = {v: c for c, v in cbpi[str(t)].items()}
        s.append('    {\n' + code_rows([(int(by[p], 2), len(by[p]), 0, 0, 0) for p in range(64)]) + '\n    },')
    s.append('};\n')

    # motion vector differences: last = with coefficients, run and level the classes (x, y); run 6 the long form, 7 intra
    mv = load('mv_codes.json')
    names, counts = [], []
    for t in range(4):
        e = []
        for c, (cx, cy, coef) in mv[str(t)].items():
            run = {'long': 6, 'intra': 7}.get(cx, cx)
            e.append((int(c, 2), len(c), coef, run, cy))
        e.sort(key=lambda r: (r[2], r[3], r[4]))
        s.append('static const Vc1Code vc1_mv_%d[%d] = {\n%s\n};' % (t, len(e), code_rows(e)))
        names.append('vc1_mv_%d' % t)
        counts.append(len(e))
    s.append('static const Vc1Code *const vc1_mv_codes[4] = { %s };' % ', '.join(names))
    s.append('static const int vc1_mv_counts[4] = { %s };\n' % ', '.join(map(str, counts)))

    # transform types: three classes of quantiser. run = shape; in the macroblock's code last = the type is the macroblock's
    tt = load('tt_codes.json')
    SH = {'8x8': 0, '8x4_top': 1, '8x4_bottom': 2, '8x4': 3, '4x8_left': 4, '4x8_right': 5, '4x8': 6, '4x4': 7}
    s.append('enum { VC1_TT_8X8, VC1_TT_8X4_TOP, VC1_TT_8X4_BOTTOM, VC1_TT_8X4, VC1_TT_4X8_LEFT, VC1_TT_4X8_RIGHT, VC1_TT_4X8, VC1_TT_4X4 };\n')
    classes = ('1', '5', '16')  # PQUANT below 5, below 13, the rest
    s.append('static const Vc1Code vc1_ttmb[3][16] = {')
    for k in classes:
        e = [(int(c, 2), len(c), 1 if x[1] else 0, SH[x[0]], 0) for c, x in tt[k]['mb'].items()]
        e.sort(key=lambda r: (r[2], r[3]))
        s.append('    {\n' + code_rows(e) + '\n    },')
    s.append('};\n')
    s.append('static const Vc1Code vc1_ttblk[3][8] = {')
    for k in classes:
        e = sorted((SH[x], c) for c, x in tt[k]['blk'].items())
        s.append('    {\n' + code_rows([(int(c, 2), len(c), 0, x, 0) for x, c in e]) + '\n    },')
    s.append('};\n')
    s.append('static const Vc1Code vc1_subblk[3][15] = {')
    for k in classes:
        e = sorted((x, c) for c, x in tt[k]['subblk'].items())
        s.append('    {\n' + code_rows([(int(c, 2), len(c), 0, x, 0) for x, c in e]) + '\n    },')
    s.append('};\n')

    # six-flag tiles of bit planes, by value (bit y * 3 + x, or y * 2 + x in tiles 2 wide)
    n6 = load('norm6_codes.json')
    by = {v: c for c, v in n6.items()}
    s.append('static const Vc1Code vc1_norm6[64] = {\n%s\n};\n' % code_rows([(int(by[v], 2), len(by[v]), 0, 0, 0) for v in range(64)]))

    # the inter scans, coefficient at row * 8 + column
    si = load('scans_inter.json')
    s.append('static const uint8_t vc1_scan_8x8[64] = {\n%s\n};' % rows([str(v * 8 + u) for u, v in si['8x8']]))
    s.append('static const uint8_t vc1_scan_8x4[32] = {\n%s\n};' % rows([str(v * 8 + u) for u, v in si['8x4_top']]))
    s.append('static const uint8_t vc1_scan_4x8[32] = {\n%s\n};' % rows([str(v * 8 + u) for u, v in si['4x8_left']]))
    sa = load('scans_inter_adv.json')  # Advanced profile has its own 8x4 and 4x8 orders
    s.append('static const uint8_t vc1_scan_8x4_adv[32] = {\n%s\n};' % rows([str(v * 8 + u) for u, v in sa['8x4_top']]))
    s.append('static const uint8_t vc1_scan_4x8_adv[32] = {\n%s\n};' % rows([str(v * 8 + u) for u, v in sa['4x8_left']]))
    s.append('static const uint8_t vc1_scan_4x4[16] = {\n%s\n};' % rows([str(v * 8 + u) for u, v in si['4x4_0']]))
    s += interlaced_tables()
    return '\n'.join(s) + '\n'

IMB_KINDS = ['1mv', '1mv+cbp frame', '1mv+cbp field', '1mv0+cbp frame', '1mv0+cbp field', '2mv', '2mv+cbp frame', '2mv+cbp field',
             'intra', '4mv', '4mv+cbp frame', '4mv+cbp field', '4mvf', '4mvf+cbp frame', '4mvf+cbp field']

def interlaced_tables():
    """The tables of interlaced frame P pictures (ifp_*.py)."""
    s = ['', '// Interlaced pictures: the inter scans of the smaller transforms (iscan_tt.py; 8x8 is vc1_scan_intra_interlaced)']
    st = load('scans_inter_interlaced.json')
    for name, key, n in (('8x4', '8x4_top', 32), ('4x8', '4x8_left', 32), ('4x4', '4x4_0', 16)):
        if len(st[key]) != n or len(set(map(tuple, st[key]))) != n:
            raise ValueError('interlaced scan ' + name)
        s.append('static const uint8_t vc1_scan_%s_il[%d] = {\n%s\n};' % (name, n, rows([str(v * 8 + u) for u, v in st[key]])))
    s.append('\n// Interlaced frame P pictures. Vectors (ifp_mv.py): run, level = the x and y classes, run 9 the escape.')
    mv = load('imv_codes.json')
    s.append('static const Vc1Code vc1_imv[4][72] = {')
    for t in range(4):
        e = []
        for c, v in mv[str(t)].items():
            e.append((int(c, 2), len(c), 0, 9 if v[0] == 'esc' else v[0], 0 if v[0] == 'esc' else v[1]))
        e.sort(key=lambda r: (r[3], r[4]))
        if len(e) != 72:
            raise ValueError('imv table %d' % t)
        s.append('    {\n' + code_rows(e) + '\n    },')
    s.append('};\n')
    s.append('// coded block patterns 1-63 (ifp_cbp.py), symbol = pattern - 1')
    cb = load('icbp_codes.json')
    s.append('static const Vc1Code vc1_icbp[8][63] = {')
    for t in range(8):
        by = {v: c for c, v in cb[str(t)].items()}
        s.append('    {\n' + code_rows([(int(by[p], 2), len(by[p]), 0, p, 0) for p in range(1, 64)]) + '\n    },')
    s.append('};\n')
    bp = load('ibp_codes.json')
    s.append('// block patterns of two field vectors (bit 1 the top field\'s) and of four (bit 3 the first block\'s): ifp_bp.py')
    for name, n, key in (('vc1_2mvbp', 4, '2mv'), ('vc1_4mvbp', 16, '4mv')):
        s.append('static const Vc1Code %s[4][%d] = {' % (name, n))
        for t in range(4):
            by = {v: c for c, v in bp[key + str(t)].items()}
            s.append('    {\n' + code_rows([(int(by[p], 2), len(by[p]), 0, p, 0) for p in range(n)]) + '\n    },')
        s.append('};\n')
    md = load('imbmode_codes.json')
    s.append('// macroblock modes (ifp_mode2.py): [4MVSWITCH * 4 + MBMODETAB], symbol = the kind')
    s.append('enum { ' + ', '.join('VC1_IMB_' + k.upper().replace('+CBP', '_CBP').replace(' ', '_') for k in IMB_KINDS) + ' };')
    s.append('static const Vc1Code vc1_imbmode[8][15] = {')
    for four in (0, 1):
        for t in range(4):
            by = {v: c for c, v in md['%d%d' % (four, t)].items()}
            kinds = IMB_KINDS[:15 if four else 9]
            if sorted(by) != sorted(kinds):
                raise ValueError('mbmode table %d%d' % (four, t))
            s.append('    {\n' + code_rows([(int(by[k], 2), len(by[k]), 0, i, 0) for i, k in enumerate(kinds)]) + '\n    },')
    s.append('};')
    s += field_tables()
    return s

FMB_KINDS = ['1mv0', '1mv0+cbp', '1mv', '1mv+cbp', 'intra', 'intra+cbp', '4mv', '4mv+cbp']

def field_tables():
    """The tables of interlaced field P pictures (fp_*.py)."""
    s = ['', '// Interlaced field P pictures: macroblock modes (fp_mode.py), [mixed vectors * 8 + MBMODETAB], symbol = the kind']
    md = load('fmbmode_codes.json')
    s.append('enum { ' + ', '.join('VC1_FMB_' + k.upper().replace('+CBP', '_CBP') for k in FMB_KINDS) + ' };')
    s.append('static const Vc1Code vc1_fmbmode[16][8] = {')
    for mixed in (0, 1):
        for t in range(8):
            by = {v.split(' (')[0]: c for c, v in md['%s%d' % ('mixed' if mixed else '1mv', t)].items()}
            kinds = FMB_KINDS[:8 if mixed else 6]
            if sorted(by) != sorted(kinds):
                raise ValueError('field mbmode table %d%d: %s' % (mixed, t, sorted(by)))
            s.append('    {\n' + code_rows([(int(by[k], 2), len(by[k]), 0, i, 0) for i, k in enumerate(kinds)]) + '\n    },')
    s.append('};')
    path = os.path.join(HERE, 'data', 'fmv2_codes.json')
    if os.path.exists(path):
        mv = load('fmv2_codes.json')
        n = len(mv.get('0', {}))
        if len(mv) == 8 and all(len(t) == n for t in mv.values()):
            s.append('\n// Vectors of two references (fp_mv2.py): run = the x class, level = the y class (its low bit the reference: 1 the\n'
                     '// one not predicted), run 9 the escape.')
            s.append('#define VC1_FMV2_N %d' % n)
            s.append('static const Vc1Code vc1_fmv2[8][%d] = {' % n)
            for t in range(8):
                e = []
                for c, v in mv[str(t)].items():
                    e.append((int(c, 2), len(c), 0, 9 if v[0] == 'esc' else v[0], 0 if v[0] == 'esc' else v[1]))
                e.sort(key=lambda r: (r[3], r[4]))
                s.append('    {\n' + code_rows(e) + '\n    },')
            s.append('};')
    return s

if __name__ == '__main__':
    text = render()
    if '--check' in sys.argv:
        old = open(OUT, encoding='utf-8').read() if os.path.exists(OUT) else ''
        sys.exit(print('src/vc1_tables.h matches') if old == text else 'src/vc1_tables.h differs')
    open(OUT, 'w', encoding='utf-8', newline='\n').write(text)
    print('wrote', OUT)
