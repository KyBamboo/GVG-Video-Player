# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The first hand-built WMV 7 key frames: does Windows take the header and the flat macroblock as read from the
encoder, and does each part mean what it should?"""
import w7lab as K

Z = K.ZERO_MB
DC32 = '00000110001100'  # block 0's DC code in the encoder's frame of luma 160 (q 2)
tests = [
    ('all zero macroblocks (q 4)', Z * K.N_MB, {}),
    ('all zero macroblocks (q 2)', Z * K.N_MB, dict(q=2)),
    ('one macroblock short', Z * (K.N_MB - 1), {}),
    ('first block DC from the luma-160 frame (q 2)', '10' + DC32 + '111' + '0000' + Z * (K.N_MB - 1), dict(q=2)),
    ('the same in macroblock 50 (q 2)', Z * 50 + '10' + DC32 + '111' + '0000' + Z * (K.N_MB - 51), dict(q=2)),
    ('chroma zero as 0 instead of 00', ('1011110' + '0') * K.N_MB, {}),
    ('DC table 1, same bits', Z * K.N_MB, dict(dc=1)),
]
for name, mbs, hdr in tests:
    f, fails = K.i_frame(mbs, **hdr)
    f2, _ = K.i_frame(mbs, pad='1', **hdr)
    same = (f is None) == (f2 is None) and (f is None or all((a == b).all() for a, b in zip(f, f2)))
    print('%-46s %s%s' % (name, K.describe(f), '' if same else '  (differs with 1-padding: %s)' % K.describe(f2)))
