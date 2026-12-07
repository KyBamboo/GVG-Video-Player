# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writes src/ps_tables.h from tools/aacprobe/data/ps_codes.json: the parametric stereo codes (each walked through
Windows' decoder by ps_codes.py).

  python pstables.py           write src/ps_tables.h
  python pstables.py --check   only compare it with what would be written
"""
import json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data', 'ps_codes.json')
OUT = os.path.join(os.path.dirname(os.path.dirname(HERE)), 'src', 'ps_tables.h')

# Code tables in the order src/ps.c indexes them: (name, smallest value, symbols)
# (the phase parameters' codes are not here: baseline decoding, as Windows', skips them by their length)
CODES = [('iid_df', -14, 29), ('iid_dt', -14, 29), ('iid_df_fine', -30, 61), ('iid_dt_fine', -30, 61),
         ('icc_df', -7, 15), ('icc_dt', -7, 15)]

def rows(vals, per, fmt):
    return '\n'.join('    ' + ' '.join(fmt(v) + ',' for v in vals[i:i + per]) for i in range(0, len(vals), per))

def render():
    codes = json.load(open(DATA)) if os.path.exists(DATA) else {}
    s = ['// SPDX-License-Identifier: MIT', '// Copyright (c) 2026 Kyle Tucker. See LICENSE.',
         '// ps_tables.h - the parametric stereo Huffman codes, walked through',
         '// Windows\' decoder. Written by tools/aacprobe/pstables.py; only included',
         '// by ps.c.', '#pragma once', '',
         'typedef struct PsCode {\n    int size, lav; // symbols; minus the smallest value\n'
         '    const uint32_t *code;\n    const uint8_t *bits;\n} PsCode;\n']
    names = []
    for name, lo, n in CODES:
        c = codes.get(name)
        if not c:
            names.append('    { 0, %d, NULL, NULL }, // %s: not walked (ps_codes.py)' % (-lo, name))
            continue
        assert len(c['codes']) == n, name
        s.append('static const uint32_t %s_code[%d] = {' % (name, n))
        s.append(rows([int(b, 2) for b in c['codes']], 8, lambda v: '0x%05x' % v))
        s.append('};')
        s.append('static const uint8_t %s_bits[%d] = {' % (name, n))
        s.append(rows([len(b) for b in c['codes']], 16, lambda v: '%d' % v))
        s.append('};\n')
        names.append('    { %d, %d, %s_code, %s_bits },' % (n, -lo, name, name))
    s.append('static const PsCode ps_codes[%d] = {' % len(CODES))
    s.extend(names)
    s.append('};')
    return '\n'.join(s) + '\n'

if __name__ == '__main__':
    text = render()
    if '--check' in sys.argv:
        old = open(OUT, encoding='utf-8').read() if os.path.exists(OUT) else ''
        sys.exit(print('src/ps_tables.h matches') if old == text else 'src/ps_tables.h differs')
    open(OUT, 'w', encoding='utf-8', newline='\n').write(text)
    print('wrote', OUT)
