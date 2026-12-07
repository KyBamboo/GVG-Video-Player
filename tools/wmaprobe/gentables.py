# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Write src/wma_tables.h from the probes' measurements (tools/wmaprobe).

Reads, from the results folder: codes_a0..c1.json (codes.py), bands_*.json
(bands.py), hgain.json (noise.py hgain) and lsp.json (lsp.py book). Also
checks that every block size the short-band table leaves out has the
critical-band layout src/wma.c computes.
Usage: gentables.py [--out DIR] [--check]
  --check   compare with the src/wma_tables.h there instead of writing it
"""
import json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import wmalib as w

TABLES = [('a0', 'main code, 64 kbit/s and up per stereo pair (bps >= 1.16)'),
          ('a1', 'side channel of mid/side blocks, same rates'),
          ('b0', 'main code, 0.72 <= bps < 1.16'),
          ('b1', 'side channel, same rates'),
          ('c0', 'main code, bps < 0.72'),
          ('c1', 'side channel, same rates')]
SHORT = [(44100, (512, 256, 128)), (32000, (512, 256, 128)), (22050, (256, 128))]  # rate classes, blocks

HEADER = '''// wma_tables.h - the run/level codes of WMA (versions 1 and 2) and the
// exponent band layouts of its short blocks. None of this is published: it
// was measured from Windows' own WMA decoder as a black box. Crafted frames
// were fed to it and the coefficients it produced were read back from its
// output (a forward MDCT inverts its transform exactly): a codeword is a
// prefix that, followed by either sign bit, decodes to one coefficient of
// opposite signs; walking all prefixes from the root gives every codeword,
// and the codes came out complete (their Kraft sums are exactly 1). Band
// layouts came from per-band exponents read back the same way. Written by
// tools/wmaprobe/gentables.py from what those probes measure. Only included
// by wma.c.
#pragma once

// level 0 marks the two codewords that aren't run/level pairs: run 0 is the
// escape (level and run in plain bits follow), run 1 the end of the block.
typedef struct WmaCode {
    uint32_t code;
    uint8_t len;
    uint16_t run, level;
} WmaCode;
'''
BANDS = '''// Exponent bands of the short blocks, by the sample rates they serve (32 kHz:
// 32000 up to 44100; 22.05 kHz: 22050 up to 32000), up to the highest
// coefficient a block decodes; the rest of the block ends the last band
// given, and `count` bands are coded in all (those above hold no
// coefficients, but their exponents still count towards the largest).
typedef struct WmaBands {
    int rate, block, count;
    uint8_t sizes[20]; // 0-terminated
} WmaBands;
'''
HGAIN = '''// Noise coding: the differences between the levels (dB) of a channel's noise
// bands after the first, -18 to +18. Measured like the run/level codes: a
// prefix is a codeword when the frame then decodes cleanly with the second
// band's noise a whole number of dB from the first's; Kraft sum exactly 1.
static const struct {
    uint16_t code;
    uint8_t len;
} wma_hgain[37] = {
'''
LSP = '''// LSP-coded exponents (the codec data's flags with bit 0 clear): ten line
// spectral values, the cosines of their frequencies, each from a table of
// its own by a 3- or 4-bit index. Measured from the exponent curves the
// decoder produced (a coefficient at every bin): E^-4 is a polynomial of
// degree 10 in cos(pi i / n); it splits into a part from the even tables
// and one from the odd ones (four curves crossing an even and an odd index
// are linearly dependent, two of the same half are not); and two curves
// that differ in one index differ by a polynomial whose double roots are
// the other values of that half and whose simple root is the mean of the
// two values of the changed one. A joint fit over 136 curves then gave these
// values, and they reproduce all 299 curves measured to 3e-6. (Some tables
// are not in order: that is how they decode.)
'''

def rows(items, per):
    return ['    ' + ', '.join(items[i:i + per]) + ',' for i in range(0, len(items), per)]

def generate(res, lsp=None):
    lines = [HEADER]
    for name, what in TABLES:
        codes = json.load(open(os.path.join(res, 'codes_%s.json' % name)))['codes']
        ent = []
        for bits, v in codes.items():
            run, level = (1, 0) if v == 'eob' else (0, 0) if v == 'escape' else (v[0], v[1])
            ent.append((len(bits), int(bits, 2), run, level))
        ent.sort()
        lines.append('// %s: %d codewords' % (what, len(ent)))
        lines.append('static const WmaCode wma_code_%s[%d] = {' % (name, len(ent)))
        lines += rows(['{ 0x%x, %d, %d, %d }' % (code, ln, run, level) for ln, code, run, level in ent], 4)
        lines.append('};')
        lines.append('')
    lines.append(BANDS)
    lines.append('static const WmaBands wma_short_bands[] = {')
    for rate, blocks in SHORT:
        meas = json.load(open(os.path.join(res, 'bands_%d.json' % rate)))['blocks']
        for n in blocks:
            b = meas[str(n)]
            lines.append('    { %d, %d, %d, { %s } },' % (rate, n, b['count'], ', '.join(map(str, b['bands'][:-1]))))
    lines.append('};')
    lines.append('')
    hg = {v: k for k, v in json.load(open(os.path.join(res, 'hgain.json'))).items()}
    lines.append(HGAIN.rstrip('\n'))
    lines += rows(['{ 0x%x, %d }' % (int(hg[d], 2), len(hg[d])) for d in range(-18, 19)], 6)
    lines.append('};')
    lines.append('')
    lsp = lsp or json.load(open(os.path.join(res, 'lsp.json')))
    lines.append(LSP + 'static const uint8_t wma_lsp_bits[10] = { %s };' % ', '.join(map(str, lsp['bits'])))
    lines.append('static const float wma_lsp_book[10][16] = {')
    for vals in lsp['book']:
        v = ['%.6ff' % x for x in vals]
        if len(v) <= 8:
            lines.append('    { ' + ', '.join(v) + ' },')
        else:
            lines.append('    { ' + ', '.join(v[:8]) + ',')
            lines.append('      ' + ', '.join(v[8:]) + ' },')
    lines.append('};')
    return '\n'.join(lines) + '\n'

def check_formula(res):
    """Every measured block the short table leaves out must have the critical-band layout."""
    ok = True
    short = {(r, n) for r, bl in SHORT for n in bl}
    for f in sorted(os.listdir(res)):
        if not (f.startswith('bands_') and f.endswith('.json')):
            continue
        m = json.load(open(os.path.join(res, f)))
        r = m['rate']
        sclass = 44100 if r >= 44100 else 32000 if r >= 32000 else 22050 if r >= 22050 else 0
        for n, b in m['blocks'].items():
            n = int(n)
            if (sclass, n) in short:
                if sclass != r:  # served by another rate's table: must be the same layout
                    t = json.load(open(os.path.join(res, 'bands_%d.json' % sclass)))['blocks'][str(n)]
                    same = (t['count'], t['bands']) == (b['count'], b['bands'])
                    ok &= same
                    print('  %5d Hz %4d: the %d Hz table%s' % (r, n, sclass, '' if same else ' DIFFERS'))
                continue
            formula = w.critical_bands(r, n)
            seen = len(b['bands'])
            same = len(formula) == b['count'] and formula[:seen - 1] == b['bands'][:-1]
            ok &= same
            print('  %5d Hz %4d: %s' % (r, n, 'the critical-band formula' if same else 'NOT the formula: %s' % formula))
    return ok

if __name__ == '__main__':
    args = sys.argv[1:]
    res = w.results_dir(args)
    print('block sizes outside the short-band table:')
    ok = check_formula(res)
    text = generate(res)
    path = os.path.join(w.SRC, 'wma_tables.h')
    if '--check' in args:
        old = open(path, encoding='utf-8').read()
        # the LSP values are measured to about 1e-6: compare them as numbers, the rest as text
        lsp_new = json.load(open(os.path.join(res, 'lsp.json')))
        bits, book = w.lsp_book()
        worst = max(abs(a - b) for r1, r2 in zip(book, lsp_new['book']) for a, b in zip(r1, r2))
        same = generate(res, {'bits': bits, 'book': book}) == old
        print('src/wma_tables.h: %s; LSP values differ by up to %.1e' % ('the same' if same else 'DIFFERENT', worst))
        ok &= same and bits == lsp_new['bits'] and worst < 2e-5
        sys.exit(0 if ok else 1)
    open(path, 'w', encoding='utf-8', newline='\n').write(text)
    print('wrote', path)
