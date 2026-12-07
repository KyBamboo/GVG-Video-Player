# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our AV1 SIMD (src\\av1\\x86_*.c, through build\\av1simdtest.dll) against the decoder's C, on random input.

Usage: check.py [ITERATIONS] [--seed N] [--only GROUP] [--bench] [--no-avx2]

Every SIMD function of each group runs ITERATIONS random cases (default 2000) next to its C function, as dav1d's
checkasm does, and every output must match exactly: the picture (with a guard band around the block) and what is
left in the buffers the function clears. --bench times the C and the SIMD instead. --no-avx2 hides AVX2 from the
SIMD side, to check (or time) the SSE4.1 versions of the functions that have both (compound prediction, the Wiener
filter, the film grain templates and application). Groups: itx, cdef, mc, lf, lr, ipred, comp, fg.
AV1SIMDTEST_DLL=PATH checks another build's DLL (the Visual Studio one, build\\msvc\\x64\\Release\\av1simdtest.dll).
"""
import ctypes, os, sys

root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
dll = ctypes.CDLL(os.environ.get('AV1SIMDTEST_DLL', os.path.join(root, 'build', 'av1simdtest.dll')))  # (or VS's)
dll.av1simd_check.restype = ctypes.c_int
dll.av1simd_check.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_uint, ctypes.c_char_p, ctypes.c_int]
dll.av1simd_bench.restype = ctypes.c_int
dll.av1simd_bench.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int]
dll.av1simd_set_mask.restype = None
dll.av1simd_set_mask.argtypes = [ctypes.c_uint]
AVX2 = 1 << 3  # AV1_X86_CPU_FLAG_AVX2
GROUPS = ['itx', 'cdef', 'mc', 'lf', 'lr', 'ipred', 'comp', 'fg']


def main():
    args = sys.argv[1:]
    seed = int(args[args.index('--seed') + 1]) if '--seed' in args else 1
    only = args[args.index('--only') + 1] if '--only' in args else None
    iters = next((int(a) for i, a in enumerate(args) if a.isdigit() and (i == 0 or args[i - 1] not in ('--seed',))), 2000)
    if '--no-avx2' in args:
        dll.av1simd_set_mask(0xffffffff & ~AVX2)
    report = ctypes.create_string_buffer(1 << 20)
    failed = 0
    for g in GROUPS:
        if only and g != only:
            continue
        if '--bench' in args:
            dll.av1simd_bench(g.encode(), report, len(report))
        else:
            n = dll.av1simd_check(g.encode(), iters, seed, report, len(report))
            failed += n if n > 0 else 0
        print(report.value.decode(errors='replace'), end='')
    if '--bench' not in args:
        print('all passed' if not failed else '%d failed' % failed)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
