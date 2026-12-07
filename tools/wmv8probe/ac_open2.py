# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Splits of intra luma table 2's open branch: each prefix of 000000000100 as a code with a sign bit, followed by a
known code ending the block (0111) with its sign bit; and what the frame's own tail bits do after the long strings."""
import ac_codes as A

t = A.Table(2)
TERM = '0111'
for n in range(6, 13):
    P = '000000000100'[:n]
    for s in '01':
        print('%-13s sign %s + 0111 0 -> %s' % (P, s, t.coefs(P + s + TERM + '0')))
# the long strings with a different tail: the frame tail is 111 0000 then zero macroblocks
for P in ('0000000001000', '0000000001001', '0000000001100'):
    for tail in ('', '1', '11', '111', '0111', '0111' + '0', '1010', '1111'):
        f = t.frame(P + tail)
        print('%-14s + %-6s -> %s' % (P, tail, 'broken' if f is None else t.coefs(P + tail)))
