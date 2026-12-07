# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writes src/wmapro_lbr_tables.h from lbr_measured.json: what lbr4.py and lbr6.py read out of Windows' decoder.

  gen_lbr_tables.py                 the header from the JSON
  gen_lbr_tables.py --json A B T    the JSON from tree walks A (first level) and B (level change) and table T (.npy)
  gen_lbr_tables.py --noise T       only the noise, from lbr5.py noise
"""
import json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
JSON = os.path.join(HERE, 'lbr_measured.json')
OUT = os.path.join(HERE, '..', '..', 'src', 'wmapro_lbr_tables.h')

# The longest codes, walked by hand: first levels 11 and up
FIRST_MORE = {'000010111000001110001': 11, '000010111000001110010': 15, '000010111000001110011': 16,
              '000010111000001110100': 17, '000010111000001110101': 18, '000010111000001110110': 19,
              '000010111000001110111': 20, '000010111000001111000': 21, '000010111000001111001': 22,
              '000010111000001111010': 23, '000010111000001111011': 24, '000010111000001111100': 25,
              '000010111000001111101': 26, '000010111000001111110': 27, '000010111000001111111': 28,
              '0000101110000011100000': 29}
FIRST_ESCAPE = '0000101110000011100001'  # then 6 bits v: level 30 + v
DELTA_UP = '0001010110100101100001'      # then 6 bits v: change 107 + 2v
DELTA_DOWN = '000101011010010111001'     # then 6 bits v: change 2v - 233


def tree(path):
    return json.loads(open(path).read().splitlines()[-1])


def make_json(a, b, t):
    import numpy as np
    first = {c: round(v) for c, v in tree(a).items() if v is not None}
    first.update(FIRST_MORE)
    first.pop(FIRST_ESCAPE, None)
    delta = {}
    for c, v in tree(b).items():
        if v is not None and v < 52:
            delta[c] = round(v) + 3
    for i in range(25):
        delta['0001010110100101' + format(8 + i, '06b')] = 57 + 2 * i
    T = np.load(t)
    T = T / np.sqrt((T * T).mean())
    first['010010101100000000'] = -140
    json.dump({'first': first, 'first_escape': FIRST_ESCAPE, 'delta': delta, 'delta_up': DELTA_UP, 'delta_down': DELTA_DOWN, 'noise': [float('%.8g' % x) for x in T]}, open(JSON, 'w'), indent=0)


def main():
    if '--json' in sys.argv:
        i = sys.argv.index('--json')
        make_json(*sys.argv[i + 1:i + 4])
    m = json.load(open(JSON))
    if '--noise' in sys.argv:
        import numpy as np
        T = np.load(sys.argv[sys.argv.index('--noise') + 1])
        m['noise'] = [float('%.8g' % x) for x in T]
        json.dump(m, open(JSON, 'w'), indent=0)
    with open(OUT, 'w', newline='\n') as f:
        f.write('// wmapro_lbr_tables.h - the codes and noise of WMA 10 Pro\'s low bit rate extension, measured from Windows\'\n')
        f.write('// WMA decoder (tools/wmaprobe: lbr4.py walks the codes, lbr6.py reads the noise; written by gen_lbr_tables.py).\n')
        f.write('#pragma once\n#include "rt.h"\n\ntypedef struct WmaLbrCode {\n    uint32_t code;\n    uint8_t len;\n    int16_t value;\n} WmaLbrCode;\n\n')
        for name, t in (('wmalbr_first', m['first']), ('wmalbr_delta', m['delta'])):
            items = sorted(t.items(), key=lambda kv: (len(kv[0]), kv[0]))
            f.write('// (code, length, %s)\nstatic const WmaLbrCode %s[%d] = {\n' % ('level in half steps of 45/64 dB' if 'first' in name else 'change of level', name, len(items)))
            for c, v in items:
                f.write('    {0x%x, %d, %d},\n' % (int(c, 2), len(c), v))
            f.write('};\n\n')
        e = m['first_escape']
        f.write('#define WMALBR_FIRST_ESCAPE 0x%xu // then 6 bits: level 30 + them\n#define WMALBR_FIRST_ESCAPE_LEN %d\n' % (int(e, 2), len(e)))
        for nm, c, what in (('UP', m['delta_up'], 'change 107 + 2 * them'), ('DOWN', m['delta_down'], 'change 2 * them - 233')):
            f.write('#define WMALBR_DELTA_%s 0x%xu // then 6 bits: %s\n#define WMALBR_DELTA_%s_LEN %d\n' % (nm, int(c, 2), what, nm, len(c)))
        f.write('\n')
        # 0x20c6 (32 kHz): the high band's level changes (lbr12.py walks, lbr32.py) and the mixed bands' ratios
        for name, key, what in (('wmalbr32_level', 'hb32_level', 'change of level, dB'),
                                ('wmalbr32_ratio', 'hb32_ratio', 'noise over band level, dB')):
            items = sorted(m[key].items(), key=lambda kv: (len(kv[0]), kv[0]))
            f.write('// 32 kHz: (code, length, %s)\nstatic const WmaLbrCode %s[%d] = {\n' % (what, name, len(items)))
            for c, v in items:
                f.write('    {0x%x, %d, %d},\n' % (int(c, 2), len(c), v))
            f.write('};\n\n')
        e = m['hb32_escape']
        f.write('#define WMALBR32_LEVEL_ESCAPE 0x%xu // then 5-bit parts summed while a part is 31, and a sign (1: -(33 + sum), 0: 65 + sum)\n'
                '#define WMALBR32_LEVEL_ESCAPE_LEN %d\n\n' % (int(e, 2), len(e)))
        n = m['noise']
        f.write('// The noise bands read from: rms 1\nstatic const float wmalbr_noise[%d] = {\n' % len(n))
        for i in range(0, len(n), 8):
            f.write('    ' + ', '.join('%.8gf' % x if ('.' in '%.8g' % x or 'e' in '%.8g' % x) else '%.8g.0f' % x for x in n[i:i + 8]) + ',\n')
        f.write('};\n')
        # 0x20c6 envelope sets (the scratchpad walks of 2026-11-11, by bit flips on Windows' decoder): the start values
        # and full slots' cells as runs of ones then a last value, the partial slots as runs of bands without a point
        # then the point's size
        # (a last value of -1 in the measurements: the run has none and goes on in the next code; the cells' 16 ones,
        # found 2026-11-12 from Windows' levels at sets whose cells ran over with it)
        f.write('\n// 32 kHz envelope sets: (code, length, run, last): start values and cells, a run of ones then the last\n'
                '// value (WMALBR32_RUN_ON: none, the run goes on in the next code); partial slots, a run of bands\n'
                '// without a point then the point\'s size\n'
                'typedef struct WmaLbrRun {\n    uint32_t code;\n    uint8_t len, run, last;\n} WmaLbrRun;\n'
                '#define WMALBR32_RUN_ON 255\n')
        for name, key in (('wmalbr32_env_start', 'env32_start'), ('wmalbr32_env_cell', 'env32_cell'),
                          ('wmalbr32_env_partial', 'env32_partial')):
            items = sorted(m[key].items(), key=lambda kv: (len(kv[0]), kv[0]))
            f.write('\nstatic const WmaLbrRun %s[%d] = {\n' % (name, len(items)))
            for c, (r, v) in items:
                f.write('    {0x%x, %d, %d, %s},\n' % (int(c, 2), len(c), r, 'WMALBR32_RUN_ON' if v < 0 else str(v)))
            f.write('};\n')
        e = m['env32_start_escape']
        f.write('// the start values\' escape (long runs, big values): then the run past the table\'s longest for its last\n'
                '// value in 4-bit parts summed while a part is 15, and an index u in 3-bit parts summed while a part is 7\n'
                '// (last value 0 if u is 0, else u + 1)\n'
                '#define WMALBR32_ENV_START_ESCAPE 0x%xu\n#define WMALBR32_ENV_START_ESCAPE_LEN %d\n' % (int(e, 2), len(e)))
    print('wrote', OUT, len(m['first']), len(m['delta']), len(m['noise']))


if __name__ == '__main__':
    main()
