# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writes src/dts_tables.h: Annex D's tables from the spec's PDF, and the two code books it leaves out
(with D65's four missing codes) from what measure_vq.py measured.
Usage: gentables.py SPEC.pdf MEASURED.json OUT.h
"""
import json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import spectables

OUTPUT_GAIN = 'M_SQRT2_128'


def lines(values, per=12, fmt='%d'):
    out = []
    for i in range(0, len(values), per):
        out.append('    ' + ', '.join(fmt % v for v in values[i:i + per]) + ',')
    return '\n'.join(out)


def main():
    spec, measured, dst = sys.argv[1], sys.argv[2], sys.argv[3]
    t = spectables.load(spec)
    m = json.load(open(measured))
    books = dict(t['huff'])
    assert m['d65'] and len(m['d65']) == 4
    books['D65'] = sorted(books['D65'] + [tuple(r) for r in m['d65']], key=lambda r: (abs(r[0]), r[0] < 0))
    assert {r[0] for r in books['D65']} == set(range(-32, 33)), 'D65 complete'
    order = ['A12', 'B12', 'C12', 'D12', 'E12', 'A4', 'B4', 'C4', 'D4', 'SA129', 'SB129', 'SC129', 'SD129', 'SE129']
    first = {}
    for abits, (levels, count) in {1: (3, 1), 2: (5, 3), 3: (7, 3), 4: (9, 3), 5: (13, 3), 6: (17, 7), 7: (25, 7), 8: (33, 7),
                                    9: (65, 7), 10: (129, 7)}.items():
        first[abits] = len(order)
        order += ['ABCDEFG'[k] + str(levels) for k in range(count)]
    assert max(n for b in books.values() for _, n, _ in b) <= 16
    nodes = 1 + sum(len(books[k]) for k in order)  # a binary tree has one node less than it has leaves, and each book a root

    o = ['// SPDX-License-Identifier: MIT', '// Copyright (c) 2026 Kyle Tucker. See LICENSE.',
         '// dts_tables.h - written by tools/dtsprobe/gentables.py. Do not edit.',
         '//',
         '// From ETSI TS 102 114 V1.6.1 Annex D, except:',
         '// - dts_adpcm_vq and dts_hf_vq, which it leaves out ("Due to its extensive size, this table is not',
         '//   included here"): measured through a decoder as a black box (tools/dtsprobe/measure_vq.py);',
         '// - table D65\'s levels -32..-31 and 31..32, missing from the print, measured the same way;',
         '// - table D129\'s second +37, which is -37.',
         '#pragma once',
         '#include <stdint.h>', '',
         'typedef struct DtsCode {', '    int16_t level;', '    uint8_t length;', '    uint16_t code;', '} DtsCode;', '',
         'typedef struct DtsBookDef {', '    const DtsCode *codes;', '    int count;', '} DtsBookDef;', '',
         '#define DTS_LEVEL_BIAS 256',
         '#define DTS_NUM_BOOKS %d' % len(order),
         '#define DTS_TREE_NODES %d' % nodes,
         '#define DTS_BOOK_A12 0', '#define DTS_BOOK_A4 5', '#define DTS_BOOK_SA129 9', '',
         '// The output\'s level against the spec\'s arithmetic, and the LFE\'s: full scale is 1.0',
         '#define DTS_OUTPUT_GAIN (1.4142135623730951 * 128.0 / 8388608.0)',
         '#define DTS_LFE_GAIN (1.0 / 8388608.0)', '',
         '// The first book for each ABITS (1 to 10); SEL counts on from it',
         'static const uint8_t dts_audio_book[11] = { 0, %s };' % ', '.join(str(first[a]) for a in range(1, 11)), '']
    for k in order:
        o.append('static const DtsCode dts_code_%s[%d] = {' % (k, len(books[k])))
        row = ['{ %d, %d, %d }' % r for r in books[k]]
        for i in range(0, len(row), 6):
            o.append('    ' + ', '.join(row[i:i + 6]) + ',')
        o.append('};')
    o.append('static const DtsBookDef dts_book_defs[DTS_NUM_BOOKS] = {')
    for k in order:
        o.append('    { dts_code_%s, %d },' % (k, len(books[k])))
    o += ['};', '']
    valid6 = next(i for i in range(64) if t['rms6'][i:] == [t['rms6'][-1]] * (64 - i)) + 1
    valid7 = next(i for i in range(128) if t['rms7'][i:] == [t['rms7'][-1]] * (128 - i)) + 1
    o += ['#define DTS_RMS6_VALID %d' % valid6, '#define DTS_RMS7_VALID %d' % valid7]
    o += ['static const int32_t dts_rms6[64] = {', lines(t['rms6']), '};',
          'static const int32_t dts_rms7[128] = {', lines(t['rms7']), '};',
          '// Step sizes times 2^22, by ABITS',
          'static const int32_t dts_step_lossy[27] = {', lines(t['step_lossy']), '};',
          'static const int32_t dts_step_lossless[27] = {', lines(t['step_lossless']), '};',
          '// Joint intensity scale factors',
          'static const double dts_joint[129] = {', lines(t['joint'], 8, '%.8g'), '};', '']
    for name, key in (('dts_fir_perfect', 'fir_perfect'), ('dts_fir_lossy', 'fir_lossy'), ('dts_fir_lfe64', 'fir_lfe64'), ('dts_fir_lfe128', 'fir_lfe128')):
        o += ['static const double %s[512] = {' % name, lines(t[key], 4, '%.10e'), '};']
    o += ['', '// ADPCM predictor coefficients times 2^13', 'static const int16_t dts_adpcm_vq[4096][4] = {']
    for i in range(0, 4096, 4):
        o.append('    ' + ' '.join('{ %d, %d, %d, %d },' % tuple(v) for v in m['adpcm'][i:i + 4]))
    o += ['};', '', '// High-frequency subband vectors times 2^4', 'static const int8_t dts_hf_vq[1024][32] = {']
    for v in m['hf']:
        o.append('    { ' + ', '.join(str(x) for x in v) + ' },')
    o += ['};', '']
    open(dst, 'w', newline='\n').write('\n'.join(o))
    print('%s: %d books, %d tree nodes, RMS valid %d and %d' % (dst, len(order), nodes, valid6, valid7))


if __name__ == '__main__':
    main()
