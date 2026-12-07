# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Writes the self-guided restoration drivers into src/av1/x86_lr.c from src/av1/looprestoration_tmpl.c:
sgr_3x3_c, sgr_5x5_c and sgr_mix_c line for line, with byte pointers (char, a left row lstep bytes), int32_t for
coef, their row functions calling x86_lr.c's SIMD ones with its Sgr context (which holds the strengths and weights
the C passes each time), and the 3x3 filter's rows of A and B twice as long. Run again if the C's drivers change.
Usage: gen_sgr_drivers.py [PROJECT_DIR]"""
import re, sys, os

root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
tmpl = open(os.path.join(root, 'src', 'av1', 'looprestoration_tmpl.c'), encoding='utf-8').read()
start = tmpl.index('static void sgr_3x3_c(')
end = tmpl.index('#if HAVE_ASM', start)
body = tmpl[start:end].rstrip() + '\n'

sig = re.compile(r'static void (sgr_\w+?)_c\(pixel \*dst, const ptrdiff_t stride,\s*'
                 r'const pixel \(\*left\)\[4\], const pixel \*lpf,\s*const int w, int h,\s*'
                 r'const LooprestorationParams \*const params,\s*'
                 r'const enum LrEdgeFlags edges HIGHBD_DECL_SUFFIX\)\n\{\n')


def header(m):
    name = m.group(1)
    pad = ' ' * (len('AVX2 static void %s(' % name))
    return ('AVX2 static void %s(char *dst, const ptrdiff_t stride, const char *left, const char *lpf, const int w,\n'
            '%sint h, const LooprestorationParams *const params, const enum LrEdgeFlags edges,\n'
            '%sconst int hbd, const int bitdepth_max)\n{\n'
            '    Sgr g;\n    sgr_setup(&g, params, hbd, bitdepth_max);\n'
            '    const ptrdiff_t lstep = hbd ? 8 : 4; // a row of left[][4]\n') % (name, pad, pad)


body, n = sig.subn(header, body)
assert n == 3, 'driver signatures changed'
body = re.sub(r'\bcoef\b', 'int32_t', body)
body = body.replace('PXSTRIDE(stride)', 'stride')
body = body.replace('const pixel *', 'const char *')
body = body.replace('left++;', 'left += lstep;')
body = re.sub(r'\s*HIGHBD_TAIL_SUFFIX', '', body)
# what the Sgr context holds
body = re.sub(r',\s*params->sgr\.s[01], BITDEPTH_MAX\)', ')', body)
body = re.sub(r',\s*params->sgr\.s[01], edges, BITDEPTH_MAX\)', ', edges)', body)
body = re.sub(r',\s*params->sgr\.w0, params->sgr\.w1\)', ')', body)
body = re.sub(r',\s*params->sgr\.w[01]\)', ')', body)
body = re.sub(r'\bsgr_(box3_row_h|box5_row_h|box35_row_h|box3_vert|box5_vert|box3_hv|finish1|finish2|finish_mix)\(',
              r'\1(&g, ', body)
for left_over in ('pixel', 'PXSTRIDE', 'BITDEPTH', 'HIGHBD', 'params->sgr', 'sgr_box', 'sgr_finish'):
    assert left_over not in body, left_over + ' left in the drivers'


# a row of A or B for the 3x3 filter holds two terms (x86_lr.c's AB_STRIDE)
def widen(text, names):
    for n in names:
        text, k1 = re.subn(r'ALIGN_STK_16\(int32_t, %s, BUF_STRIDE \* (\d) \+ 16,\);' % n,
                           r'ALIGN_STK_16(int32_t, %s, AB_STRIDE * \1 + 16,);' % n, text)
        text, k2 = re.subn(r'&%s\[i \* BUF_STRIDE\]' % n, '&%s[i * AB_STRIDE]' % n, text)
        assert k1 == 1 and k2 == 1, n + ' not found'
    return text


a, b = body.index('AVX2 static void sgr_5x5('), body.index('AVX2 static void sgr_mix(')
body = widen(body[:a], ('A_buf', 'B_buf')) + body[a:b] + widen(body[b:], ('A3_buf', 'B3_buf'))

BEGIN = '// --- begin: the C\'s drivers, written by tools\\av1simd\\gen_sgr_drivers.py ---\n'
END = '// --- end of the C\'s drivers ---\n'
path = os.path.join(root, 'src', 'av1', 'x86_lr.c')
with open(path, encoding='utf-8', newline='') as f:
    lr = f.read()
if '// @@SGR_DRIVERS@@\n' in lr:
    lr = lr.replace('// @@SGR_DRIVERS@@\n', BEGIN + body + END)
else:
    a, b = lr.index(BEGIN), lr.index(END) + len(END)
    lr = lr[:a] + BEGIN + body + END + lr[b:]
with open(path, 'w', encoding='utf-8', newline='') as f:
    f.write(lr)
print('wrote the drivers into', path)
