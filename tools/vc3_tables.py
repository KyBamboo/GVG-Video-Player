# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Make src/vc3_tables.h from SMPTE ST 2019-1's Annex D (quantization weights) and Annex E (variable-length codes).

Give it the text of the standard's pages 76 to 115 as pdftotext -raw writes it:
    pdftotext -raw -f 76 -l 115 st2019-1-2026-07.pdf tables.txt
    py -3.11 -I tools/vc3_tables.py tables.txt src/vc3_tables.h
Every code's length is checked against the table's Length column, and each table's codes against each other: no code
is the start of another, and together they fill the code space (Kraft's sum is 1)."""
import re
import sys

src, dst = sys.argv[1], sys.argv[2]
lines = [l.strip() for l in open(src, encoding='latin-1')]

# Split into tables by their headings (a heading's text may run onto the next line).
tables, cur = {}, None
for l in lines:
    m = re.match(r'Table ([DE])\.(\d+) ', l)
    if m:
        cur = (m.group(1), int(m.group(2)))
        tables[cur] = []
        continue
    if cur:
        tables[cur].append(l)

def weights(n):
    luma, chroma = [], []
    for l in tables[('D', n)]:
        f = l.split()
        if not f or not all(re.fullmatch(r'-|\d+', x) for x in f):
            continue
        if len(f) == 16:
            luma += f[:8]
            chroma += f[8:]
        elif len(f) == 8:
            luma += f
    assert len(luma) == 64, (n, len(luma))
    luma = [0 if x == '-' else int(x) for x in luma]
    chroma = [0 if x == '-' else int(x) for x in chroma] if chroma else luma
    assert len(chroma) == 64
    return luma, chroma

def check(codes, what):
    s = 0
    for c, _ in codes:
        s += 2.0 ** -len(c)
    assert abs(s - 1) < 1e-12, (what, s)
    cs = sorted(c for c, _ in codes)
    for a, b in zip(cs, cs[1:]):
        assert not b.startswith(a), (what, a, b)

def amplitude(n):
    out = []
    for l in tables[('E', n)]:
        m = re.fullmatch(r'([01]+) (\d+) (\d+|EOBa?) ([01]) ([01])', l)
        if not m:
            continue
        code, length, amp, run, index = m.groups()
        assert len(code) == int(length), l
        if amp.startswith('EOB'):
            v = 0x200
            assert run == '0' and index == '0'
        else:
            assert 1 <= int(amp) <= 64, l
            v = int(amp) | int(run) << 7 | int(index) << 8
        out.append((code, v))
    assert len(out) == 257, (n, len(out))
    check(out, 'E.%d' % n)
    return out

def runs(n):
    out = []
    for l in tables[('E', n)]:
        f = l.split()
        if len(f) in (3, 6) and all(re.fullmatch(r'\d+', x) for x in f) and set(f[0]) <= {'0', '1'}:
            for i in range(0, len(f), 3):
                code, length, run = f[i:i + 3]
                assert set(code) <= {'0', '1'} and len(code) == int(length), l
                out.append((code, int(run)))
    assert len(out) == 62 and sorted(r for _, r in out) == list(range(1, 63)), (n, len(out))
    check(out, 'E.%d' % n)
    return out

def dc(n):
    out = []
    for l in tables[('E', n)]:
        m = re.fullmatch(r'([01]+) (\d+)', l)
        if m:
            out.append((m.group(1), int(m.group(2))))
    assert sorted(e for _, e in out) == list(range(len(out))) and len(out) in (12, 14), (n, out)
    check(out, 'E.%d' % n)
    return out

w = [weights(n) for n in range(1, 12)]
sets = [(amplitude(3 * k + 1), runs(3 * k + 2), dc(3 * k + 3)) for k in range(6)]

o = []
o.append('// SPDX-License-Identifier: MIT')
o.append('// Copyright (c) 2026 Kyle Tucker. See LICENSE.')
o.append('// vc3_tables.h - SMPTE ST 2019-1 (VC-3) Annex D\'s quantization weights and Annex E\'s variable-length codes,')
o.append('// made by tools/vc3_tables.py from the standard\'s text. Weights are in raster order (row v, column u; the DC\'s, 0,')
o.append('// unused); a code is { its bits, their count, its value }: an amplitude code\'s value is the amplitude (1 to 64) |')
o.append('// 0x80 if a zero run follows | 0x100 if an index value follows, or 0x200 for the end of the block; a run code\'s, the')
o.append('// run; a DC code\'s, the number of bits that follow it.')
o.append('#pragma once')
o.append('#include <stdint.h>')
o.append('')
o.append('typedef struct Vc3Code {')
o.append('    uint16_t code;')
o.append('    uint8_t len;')
o.append('    uint16_t value;')
o.append('} Vc3Code;')
o.append('')
o.append('// Tables D.1 to D.11: [table][0 luma (or every component), 1 chroma]')
o.append('static const uint8_t vc3_weights[11][2][64] = {')
for luma, chroma in w:
    o.append('    {')
    for t in (luma, chroma):
        o.append('        {')
        for r in range(8):
            o.append('            ' + ', '.join('%3d' % x for x in t[8 * r:8 * r + 8]) + ',')
        o.append('        },')
    o.append('    },')
o.append('};')
o.append('')

def emit(name, codes):
    o.append('static const Vc3Code %s[%d] = {' % (name, len(codes)))
    row = []
    for c, v in codes:
        row.append('{ 0x%x, %d, 0x%x }' % (int(c, 2), len(c), v))
        if len(row) == 4:
            o.append('    ' + ', '.join(row) + ',')
            row = []
    if row:
        o.append('    ' + ', '.join(row) + ',')
    o.append('};')

for k, (a, r, d) in enumerate(sets):
    o.append('// Tables E.%d, E.%d and E.%d' % (3 * k + 1, 3 * k + 2, 3 * k + 3))
    emit('vc3_amp%d' % k, a)
    emit('vc3_run%d' % k, r)
    emit('vc3_dc%d' % k, d)
    o.append('')
o.append('static const Vc3Code *const vc3_amp[6] = { vc3_amp0, vc3_amp1, vc3_amp2, vc3_amp3, vc3_amp4, vc3_amp5 };')
o.append('static const Vc3Code *const vc3_run[6] = { vc3_run0, vc3_run1, vc3_run2, vc3_run3, vc3_run4, vc3_run5 };')
o.append('static const Vc3Code *const vc3_dc[6] = { vc3_dc0, vc3_dc1, vc3_dc2, vc3_dc3, vc3_dc4, vc3_dc5 };')
o.append('static const uint8_t vc3_dc_count[6] = { %s };' % ', '.join(str(len(d)) for _, _, d in sets))
open(dst, 'w', newline='\n').write('\n'.join(o) + '\n')
print('weights 11, code sets', [(len(a), len(r), len(d)) for a, r, d in sets],
      'longest', [max(len(c) for c, _ in a) for a, _, _ in sets])
