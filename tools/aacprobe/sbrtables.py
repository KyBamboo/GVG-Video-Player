# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writes src/sbr_tables.h from tools/aacprobe/data: the SBR QMF window, the noise table, the start frequency offsets
and the envelope and noise codes (each one checked against Windows' decoder by the probes in this folder).

  python sbrtables.py           write src/sbr_tables.h
  python sbrtables.py --check   only compare it with what would be written
"""
import json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data')
OUT = os.path.join(os.path.dirname(os.path.dirname(HERE)), 'src', 'sbr_tables.h')

# Code tables in the order src/sbr.c indexes them, with their largest absolute value
CODES = [('t_env_1_5dB', 60), ('f_env_1_5dB', 60), ('t_env_bal_1_5dB', 24), ('f_env_bal_1_5dB', 24),
         ('t_env_3_0dB', 31), ('f_env_3_0dB', 31), ('t_env_bal_3_0dB', 12), ('f_env_bal_3_0dB', 12),
         ('t_noise_3_0dB', 31), ('t_noise_bal_3_0dB', 12)]

OFFSETS = [[-8, -7, -6, -5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7],      # 16000 Hz
           [-5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13],       # 22050
           [-5, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13, 16],       # 24000
           [-6, -4, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13, 16],       # 32000
           [-4, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13, 16, 20],       # 44100-64000
           [-2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13, 16, 20, 24]]       # above 64000

def window():
    half = json.load(open(os.path.join(DATA, 'qmf_window.json')))['half']
    c = half + half[319:0:-1]
    c[384], c[512] = -c[384], -c[512]
    return c

def rows(vals, per, fmt):
    out = []
    for i in range(0, len(vals), per):
        out.append('    ' + ' '.join(fmt(v) + ',' for v in vals[i:i + per]))
    return '\n'.join(out)

def render():
    codes = json.load(open(os.path.join(DATA, 'sbr_codes.json')))
    s = ['// sbr_tables.h - tables of SBR (ISO/IEC 14496-3 subpart 4, 4.6.18): the QMF',
         '// window c (Table 4.A.89), the noise table V (4.A.90), the start frequency',
         '// offsets (4.82) and the envelope and noise codes (4.A.1). Written by',
         '// tools/aacprobe/sbrtables.py; only included by sbr.c.',
         '#pragma once', '']
    s.append('static const float sbr_window[640] = {')
    s.append(rows(window(), 6, lambda v: '%.10ff' % v))
    s.append('};\n')
    noise = json.load(open(os.path.join(DATA, 'noise_table.json')))
    s.append('static const float sbr_noise[512][2] = {')
    s.append(rows(noise, 2, lambda v: '{ %.14ff, %.14ff }' % tuple(v)))
    s.append('};\n')
    s.append('// by output rate: 16000, 22050, 24000, 32000, 44100-64000, higher')
    s.append('static const int8_t sbr_start_offset[6][16] = {')
    for r in OFFSETS:
        s.append('    { ' + ', '.join('%d' % v for v in r) + ' },')
    s.append('};\n')
    s.append('typedef struct SbrCode {\n    int size, lav;\n    const uint32_t *code;\n    const uint8_t *bits;\n} SbrCode;\n')
    names = []
    for name, lav in CODES:
        c = codes.get(name)
        if not c:
            names.append('    { 0, %d, NULL, NULL }, // %s: not measured yet' % (lav, name))
            continue
        assert c['lav'] == lav and len(c['codes']) == 2 * lav + 1, name
        s.append('static const uint32_t %s_code[%d] = {' % (name, len(c['codes'])))
        s.append(rows([int(b, 2) for b in c['codes']], 8, lambda v: '0x%05x' % v))
        s.append('};')
        s.append('static const uint8_t %s_bits[%d] = {' % (name, len(c['codes'])))
        s.append(rows([len(b) for b in c['codes']], 16, lambda v: '%d' % v))
        s.append('};\n')
        names.append('    { %d, %d, %s_code, %s_bits },' % (len(c['codes']), lav, name, name))
    s.append('static const SbrCode sbr_codes[%d] = {' % len(CODES))
    s.extend(names)
    s.append('};')
    return '\n'.join(s) + '\n'

if __name__ == '__main__':
    text = render()
    if '--check' in sys.argv:
        old = open(OUT, encoding='utf-8').read() if os.path.exists(OUT) else ''
        sys.exit(print('src/sbr_tables.h matches') if old == text else 'src/sbr_tables.h differs')
    open(OUT, 'w', encoding='utf-8', newline='\n').write(text)
    print('wrote', OUT)
