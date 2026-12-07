# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Makes src/av1/x86_itx_1d.h from src/av1/itx_1d.c: the same 1-D inverse transforms on eight rows or columns at
once, each int sample or temporary an 8-lane vector of int32 (__m256i), every expression the C's. Run again if
itx_1d.c changes. Usage: gen_itx_1d.py [PROJECT_DIR]

Each statement that computes on samples is parsed (C's precedence, with each operand typed as a vector or an int)
and written with x86_itx.c's helpers on intrinsics: vadd, vsub, vneg, vmul (by a constant: a shift for a power
of two), vsra (by a constant), CLIP; the int and pointer parts (strides, indices, constants) stay as they are. So
both GCC and Microsoft's compiler take it, and each lane gets exactly the C's value (32-bit wrapping arithmetic,
arithmetic shifts). Each statement keeps the C above it as a comment."""
import os, re, sys

root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
src = open(os.path.join(root, 'src', 'av1', 'itx_1d.c'), encoding='utf-8').read()
lic_start = src.index('/*\n * Copyright')
lic_end = src.index('*/', lic_start) + 2
licence = src[lic_start:lic_end]
start = src.index('static NOINLINE void\ninv_dct4_1d_internal_c')
end = src.index('const itx_1d_fn av1_tx1d_fns')
body = src[start:end]

# names: inv_xxx_c -> vinv_xxx
body = re.sub(r'\binv_(\w+?)_c\b', r'vinv_\1', body)
body = body.replace('inv_adst##sz##_1d_c', 'vinv_adst##sz##_1d')
body = body.replace('inv_flipadst##sz##_1d_c', 'vinv_flipadst##sz##_1d')
body = body.replace('inv_adst##sz##_1d_internal_c', 'vinv_adst##sz##_1d_internal')
# types
body = body.replace('const int32_t *const in', 'const v8 *const in')
body = body.replace('int32_t *const out', 'v8 *const out')
body = body.replace('int32_t *const c', 'v8 *const c')
assert 'int32_t' not in body, 'int32_t left'
body = re.sub(r'\bconst int (?=(in\d*|t\d+a?)\b)', 'const v8 ', body)
body = re.sub(r'\bint (?=t\d+a?\b)', 'v8 ', body)
body = re.sub(r'(\n\s*)int (t\d+a?, )', r'\1v8 \2', body)
body = body.replace('static NOINLINE void', 'static void')
body = body.replace('#define inv_adst_1d', '#define vinv_adst_1d').replace('\ninv_adst_1d(', '\nvinv_adst_1d(')
body = body.replace('#undef inv_adst_1d', '#undef vinv_adst_1d')
# each function that clips: its bounds as vectors (functions open with "{" alone on a line)
parts = body.split('\n{\n')
for i in range(1, len(parts)):
    fn_body = parts[i].split('\n}\n', 1)[0]
    if 'CLIP(' in fn_body:
        parts[i] = '    CLIP_SETUP;\n' + parts[i]
body = '\n{\n'.join(parts)
left = re.findall(r'\bint (?!i\b)\w+', body)
left = [x for x in left if not x.startswith(('int min', 'int max', 'int tx64'))]
assert not left, left

# ---------------------------------------------------------------------------------------------------------------
# The vector statements as intrinsics

VEC_VARS = set(re.findall(r'\bv8 (\w+)', body)) | set(re.findall(r'\bv8 \w+[^;]*?,\s*(\w+)', body))
for m in re.finditer(r'\bv8 ([^;*]+);', body):  # every name a v8 declaration declares
    for d in m.group(1).split(','):
        VEC_VARS.add(d.split('=')[0].strip())
VEC_ARRAYS = {'c', 'in', 'out'}  # v8 pointers: their elements are vectors
TOKEN = re.compile(r'\s+|(?P<num>\d+)|(?P<id>[A-Za-z_]\w*(?:##\w+)*)|(?P<op>>>=|<<=|>>|<<|\*=|\+=|-=|==|!=|<=|>=|&&|\|\||[-+*/%&|^~!<>=?:,()\[\]])')
BINARY = {'*': 10, '/': 10, '%': 10, '+': 9, '-': 9, '<<': 8, '>>': 8, '<': 7, '>': 7, '<=': 7, '>=': 7, '==': 6,
          '!=': 6, '&': 5, '^': 4, '|': 3, '&&': 2, '||': 1}


def tokens(s):
    out, i = [], 0
    while i < len(s):
        if s[i] == '\\' and s[i + 1:i + 2] == '\n':
            i += 2
            continue
        m = TOKEN.match(s, i)
        if not m:
            raise SyntaxError('at %r' % s[i:i + 20])
        if m.lastgroup:
            out.append(m.group(m.lastgroup))
        i = m.end()
    return out


class Expr:
    """A parsed expression: its text as C (for int parts), its type ('v' vector or 'i' int) and its translation."""
    def __init__(self, c, t, v=None):
        self.c, self.t, self.v = c, t, v if v is not None else c


def const_value(c):
    """The value of an int expression of literals only, else None."""
    if re.fullmatch(r'[\d\s()+\-*]+', c):
        return eval(c)
    return None


class Parser:
    def __init__(self, toks):
        self.t, self.i = toks, 0

    def peek(self):
        return self.t[self.i] if self.i < len(self.t) else None

    def take(self, want=None):
        tok = self.peek()
        if want is not None and tok != want:
            raise SyntaxError('expected %r, got %r' % (want, tok))
        self.i += 1
        return tok

    def expr(self, min_prec=1):  # (precedence climbing; C's binary operators are all left-associative)
        left = self.unary()
        while True:
            op = self.peek()
            if op not in BINARY or BINARY[op] < min_prec:
                break
            self.take()
            right = self.expr(BINARY[op] + 1)
            left = binary(op, left, right)
        return left

    def unary(self):
        tok = self.peek()
        if tok in ('-', '+', '&', '~', '!'):
            self.take()
            a = self.unary()
            if tok == '-' and a.t == 'v':
                return Expr('-' + a.c, 'v', 'vneg(%s)' % a.v)
            if tok == '+':
                return a
            if a.t == 'v' and tok != '&':
                raise SyntaxError('%s on a vector' % tok)
            return Expr(tok + a.c, 'i')  # (& of a vector element: a pointer)
        return self.postfix()

    def postfix(self):
        tok = self.take()
        if tok == '(':
            e = self.expr()
            self.take(')')
            return Expr('(' + e.c + ')', e.t, e.v)  # (a vector's brackets: its call already groups it)
        if re.fullmatch(r'\d+', tok):
            return Expr(tok, 'i')
        if not re.fullmatch(r'[A-Za-z_]\w*(?:##\w+)*', tok):
            raise SyntaxError('unexpected %r' % tok)
        if self.peek() == '[':
            self.take()
            idx = self.expr()
            self.take(']')
            assert idx.t == 'i'
            c = '%s[%s]' % (tok, idx.c)
            return Expr(c, 'v' if tok in VEC_ARRAYS else 'i')
        if self.peek() == '(':
            self.take()
            args = []
            while self.peek() != ')':
                args.append(self.expr())
                if self.peek() == ',':
                    self.take()
            self.take(')')
            c = '%s(%s)' % (tok, ', '.join(a.c for a in args))
            if tok == 'CLIP':
                assert len(args) == 1 and args[0].t == 'v'
                return Expr(c, 'v', 'CLIP(%s)' % args[0].v)
            assert all(a.t == 'i' for a in args), c
            return Expr(c, 'i')
        return Expr(tok, 'v' if tok in VEC_VARS else 'i')

    def expr_list(self):
        """Comma-separated (a declaration's declarators)."""
        out = [self.expr()]
        while self.peek() == ',':
            self.take()
            out.append(self.expr())
        return out


def vec(e):
    return e.v if e.t == 'v' else 'vdup(%s)' % e.c


def binary(op, a, b):
    c = '%s %s %s' % (a.c, op, b.c)
    if a.t == 'i' and b.t == 'i':
        return Expr(c, 'i')
    if op in ('+', '-'):
        return Expr(c, 'v', '%s(%s, %s)' % ('vadd' if op == '+' else 'vsub', vec(a), vec(b)))
    if op == '*':
        if a.t == 'v' and b.t == 'v':
            raise SyntaxError('vector * vector: ' + c)
        v, k = (a, b) if a.t == 'v' else (b, a)
        return Expr(c, 'v', 'vmul(%s, %s)' % (v.v, k.c))
    if op in ('>>', '<<') and a.t == 'v' and b.t == 'i':
        assert const_value(b.c) is not None, c
        return Expr(c, 'v', '%s(%s, %s)' % ('vsra' if op == '>>' else 'vsll', a.v, b.c))
    raise SyntaxError('%s on vectors: %s' % (op, c))


def translate(stmt):
    """A statement (without its ';') with vector arithmetic as intrinsics, or None to leave it as it is."""
    s = stmt.strip()
    toks = tokens(s)
    if not toks:
        return None
    decl = None
    if toks[:2] == ['const', 'v8'] or toks[:1] == ['v8']:
        decl = toks[:2] if toks[0] == 'const' else toks[:1]
        toks = toks[len(decl):]
        if '*' in toks[:1]:
            return None
    p = Parser(toks)
    if decl:
        outs, inits = [], 0
        while p.peek() is not None:
            name = p.take()
            if p.peek() == '=':
                p.take()
                e = p.expr()
                outs.append('%s = %s' % (name, vec(e)))
                inits += 1
            else:
                outs.append(name)
            if p.peek() == ',':
                p.take()
        return '%s %s' % (' '.join(decl), ', '.join(outs)) if inits else None
    # assignments: lhs (= lhs)* = rhs, or lhs op= rhs
    lhs = [p.postfix()]
    op = p.take()
    if op == '*=':
        k = p.expr()
        assert lhs[0].t == 'v' and k.t == 'i' and p.peek() is None
        return '%s = vmul(%s, %s)' % (lhs[0].c, lhs[0].c, k.c)
    if op != '=':
        return None
    while True:
        save = p.i
        try:
            e = p.postfix()
            if p.peek() == '=':
                p.take()
                lhs.append(e)
                continue
        except SyntaxError:
            pass
        p.i = save
        break
    rhs = p.expr()
    assert p.peek() is None, s
    if all(x.t == 'i' for x in lhs) and rhs.t == 'i':
        return None
    assert all(x.t == 'v' for x in lhs), s
    return '%s = %s' % (' = '.join(x.c for x in lhs), vec(rhs))


def convert(text):
    """Every statement of the transforms' code (split at ; { } outside brackets) with its vector arithmetic as
    intrinsics; control headers (for, if) and everything without vectors as they were."""
    out, i, n, depth, startpos = [], 0, len(text), 0, 0
    while i < n:
        ch = text[i]
        if ch == '(' or ch == '[':
            depth += 1
        elif ch == ')' or ch == ']':
            depth -= 1
        elif depth == 0 and ch in ';{}':
            chunk = text[startpos:i]
            if ch == ';':
                # a control header before the statement stays as it is
                m = re.match(r'(\s*(?:for|if|while)\s*\((?:[^()]|\([^()]*\))*\)|\s*else\b)?', chunk)
                head = m.group(0) if m else ''
                stmt = chunk[len(head):]
                t = translate(stmt)
                if t is None or ' '.join(t.split()) == ' '.join(stmt.split()):  # (no arithmetic: a load, say)
                    out.append(chunk + ch)
                else:
                    lead = re.match(r'\s*', stmt).group(0)
                    indent = lead.split('\n')[-1]
                    original = ' '.join(stmt.split())
                    out.append(head + lead + '// ' + original + ';\n' + indent + t + ch)
            else:
                out.append(chunk + ch)
            startpos = i + 1
        i += 1
    out.append(text[startpos:])
    return ''.join(out)


body = convert(body)
# nothing of GCC's vector arithmetic left: every remaining expression is on ints and pointers
code = '\n'.join(l for l in body.split('\n') if not l.lstrip().startswith('//'))
for name in sorted(VEC_VARS | VEC_ARRAYS):
    after = r'\b%s\b(\[[^\]]*\])?\s*([-+*/]|>>|<<)(?!=)' % re.escape(name)
    before = r'([-+*/]|>>|<<)\s*\b%s\b(?!\s*\[)' % re.escape(name) if name not in VEC_ARRAYS else \
             r'([-+*/]|>>|<<)\s*\b%s\[' % re.escape(name)
    for pat in (after, before):
        for m in re.finditer(pat, code):
            raise SystemExit('untranslated arithmetic on %s: %s' % (name, code[max(0, m.start() - 40):m.end() + 40]))

head = '''// SPDX-License-Identifier: BSD-2-Clause
// x86_itx_1d.h - GVG Player: the AV1 decoder's 1-D inverse transforms (from
// dav1d 1.5.4 src/itx_1d.c, BSD 2-Clause, notice below) on eight rows or
// columns at once, for x86_itx.c. Made from itx_1d.c with each int sample and
// temporary an 8-lane vector of int32 and its arithmetic written with
// x86_itx.c's helpers on intrinsics (vadd, vsub, vneg, vmul, vsra; the C of
// each statement above it); every expression, rounding and clip is the C's, so
// each lane gets exactly what itx_1d.c computes. CLIP_SETUP (x86_itx.c) makes
// the clip bounds into vectors. Written by tools/av1simd/gen_itx_1d.py: edit
// that, not this.
'''
out = head + licence + '\n\n#define CLIP(a) vclip(a, vmn, vmx)\n\n' + body.rstrip() + '\n\n#undef CLIP\n'
out += '''
static const vitx_1d_fn vtx1d_fns[N_TX_SIZES][N_TX_1D_TYPES] = {
    [TX_4X4] = {
        [DCT] = vinv_dct4_1d,
        [ADST] = vinv_adst4_1d,
        [FLIPADST] = vinv_flipadst4_1d,
        [IDENTITY] = vinv_identity4_1d,
    }, [TX_8X8] = {
        [DCT] = vinv_dct8_1d,
        [ADST] = vinv_adst8_1d,
        [FLIPADST] = vinv_flipadst8_1d,
        [IDENTITY] = vinv_identity8_1d,
    }, [TX_16X16] = {
        [DCT] = vinv_dct16_1d,
        [ADST] = vinv_adst16_1d,
        [FLIPADST] = vinv_flipadst16_1d,
        [IDENTITY] = vinv_identity16_1d,
    }, [TX_32X32] = {
        [DCT] = vinv_dct32_1d,
        [IDENTITY] = vinv_identity32_1d,
    }, [TX_64X64] = {
        [DCT] = vinv_dct64_1d,
    },
};
'''
open(os.path.join(root, 'src', 'av1', 'x86_itx_1d.h'), 'w', encoding='utf-8', newline='\n').write(out)
print('written', len(out.splitlines()), 'lines')
