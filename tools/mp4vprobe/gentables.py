# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writes src/mpeg4_tables.h from the measured tables in data/ (and the DC size codes, AC scans and default
matrices measured by t01_flat.py, ac_scans.py and matrix_probe.py). `gentables.py --check` says whether the
header is what the data gives.

Each code table is a list of {code bits, length, value}; the decoder builds its lookup tables from them."""
import json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(os.path.dirname(os.path.dirname(HERE)), 'src', 'mpeg4_tables.h')
D = lambda n: json.load(open(os.path.join(HERE, 'data', n)))

LUMA_DC = ['011', '11', '10', '010', '001', '0001', '00001', '000001', '0000001', '00000001', '000000001',
           '0000000001', '00000000001']
CHROMA_DC = ['11', '10', '01', '001', '0001', '00001', '000001', '0000001', '00000001', '000000001', '0000000001',
             '00000000001', '000000000001']
ZIGZAG = [0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14,
          21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53,
          60, 61, 54, 47, 55, 62, 63]


def table(name, entries, comment):
    """entries: [(code string, value int)]"""
    lines = ['// %s' % comment, 'static const Mp4vCode %s[] = {' % name]
    row = []
    for code, value in sorted(entries, key=lambda e: (len(e[0]), e[0])):
        row.append('{ 0x%x, %d, %d }' % (int(code, 2), len(code), value))
    for i in range(0, len(row), 6):
        lines.append('    ' + ', '.join(row[i:i + 6]) + ',')
    lines.append('};')
    return '\n'.join(lines)


def ints(name, values, ctype='uint8_t', comment=''):
    lines = (['// ' + comment] if comment else []) + ['static const %s %s[%d] = {' % (ctype, name, len(values))]
    for i in range(0, len(values), 16):
        lines.append('    ' + ', '.join(str(v) for v in values[i:i + 16]) + ',')
    lines.append('};')
    return '\n'.join(lines)


def tcoef(name, d, what):
    # value: last << 12 | run << 6 | level
    ent = [(c, last << 12 | run << 6 | level) for c, last, run, level in d['codes']]
    return table(name, ent, '%s coefficients: value = last << 12 | run << 6 | level; escape %s' % (what, d['escape']))


def build():
    head = ['// mpeg4_tables.h - MPEG-4 Part 2 video code tables and constants, written by',
            '// tools/mp4vprobe/gentables.py from what the walkers there measured on Windows\' decoder. Do not edit.',
            '#pragma once', '#include <stdint.h>', '',
            'typedef struct Mp4vCode {', '    uint16_t code;', '    uint8_t len;', '    int16_t value;', '} Mp4vCode;']
    parts = [chr(10).join(head)]
    mi = D('mcbpc_i.json')
    parts.append(table('mp4v_mcbpc_i', [(c, m[0] << 4 | m[1]) for c, m in mi['codes'].items()] + [(mi['stuffing'][0], -1)],
                       'I-VOP mcbpc: value = type << 4 | cbpc (type 3 intra, 4 intra + dquant); -1 stuffing'))
    mp = D('mcbpc_p.json')
    parts.append(table('mp4v_mcbpc_p', [(c, m[0] << 4 | m[1]) for c, m in mp['codes'].items()] + [(mp['stuffing'][0], -1)],
                       'P-VOP mcbpc: value = type << 4 | cbpc (0 inter, 1 + dquant, 2 four vectors, 3 intra, 4 intra + dquant); -1 stuffing'))
    cb = D('cbpy_intra.json')
    real = {c: m for c, m in cb.items() if len(c) <= 6 and c not in ('000000', '000001')}
    parts.append(table('mp4v_cbpy', list(real.items()), 'cbpy, the intra meaning (block 0 the high bit); inter macroblocks: 15 minus it'))
    parts.append(table('mp4v_mvd', [(c, v) for c, v in D('mvd.json').items()],
                       'motion vector difference codes (half or quarter samples at f_code 1); +32 wraps'))
    parts.append(table('mp4v_dc_luma', [(c, i) for i, c in enumerate(LUMA_DC)], 'intra DC size, luma'))
    parts.append(table('mp4v_dc_chroma', [(c, i) for i, c in enumerate(CHROMA_DC)], 'intra DC size, chroma'))
    ti, tp = D('tcoef_intra.json'), D('tcoef_inter.json')
    assert ti['escape'] == tp['escape'] == '0000011'
    parts.append(tcoef('mp4v_tcoef_intra', ti, 'intra'))
    parts.append(tcoef('mp4v_tcoef_inter', tp, 'inter'))
    rv = D('rvlc.json')  # rvlc_codes.py, rvlc_check.py
    assert rv['escape'] == ['00001', 'esc-s']
    for kind, at in (('intra', 1), ('inter', 4)):
        parts.append(table('mp4v_rvlc_%s' % kind, [(c[0], c[at] << 12 | c[at + 1] << 6 | c[at + 2]) for c in rv['codes']],
                           'reversible coefficient codes (data partitioning with reversible_vlc), the %s meaning: value = '
                           'last << 12 | run << 6 | level; the sign follows; escape 00001, last, run (6), marker, '
                           '|level| (11), marker, 0000, sign' % kind))
    scans = D('ac_scans.json')
    parts.append(ints('mp4v_zigzag', ZIGZAG, comment='scan orders: position -> raster index (8 v + u)'))
    parts.append(ints('mp4v_scan_left', scans['from_left'], comment='with ac_pred_flag, the DC predicted from the left'))
    parts.append(ints('mp4v_scan_above', scans['from_above'], comment='with ac_pred_flag, the DC predicted from above'))
    m = D('default_matrices.json')
    parts.append(ints('mp4v_default_intra', m['intra'], comment='default MPEG quantisation matrices, raster order'))
    parts.append(ints('mp4v_default_inter', m['inter']))
    return '\n\n'.join(parts) + '\n'


def main():
    text = build()
    if '--check' in sys.argv:
        same = os.path.exists(OUT) and open(OUT, encoding='utf-8').read() == text
        print('src/mpeg4_tables.h is %s' % ('what the data gives' if same else 'NOT what the data gives'))
        sys.exit(0 if same else 1)
    open(OUT, 'w', encoding='utf-8', newline='\n').write(text)
    print('wrote', OUT)


if __name__ == '__main__':
    main()
