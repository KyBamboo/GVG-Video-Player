# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""First hand-built WMV 7 predicted frames: a flat key frame (64x48, kbit 40), then a predicted frame of 12
macroblocks with skip codes in use, every macroblock 1 (or 0), and other variants; each should repeat the key frame."""
import w7lab as K

W, H = 64, 48
IB = K.ZERO_MB * 12
I_HDR = dict(kbit=40, slice_code=23)
for name, pbits, ph in (
        ('skip flag 1, twelve 1s', '1' * 12, dict(skip=1)),
        ('skip flag 1, twelve 0s', '0' * 12, dict(skip=1)),
        ('skip flag 1, eleven 1s', '1' * 11, dict(skip=1)),
        ('skip flag 1, twelve 1s, vector table 1', '1' * 12, dict(skip=1, mv=1)),
        ('skip flag 1, twelve 1s, table 2', '1' * 12, dict(skip=1, rl=2)),
        ('skip flag 0, nothing', '', dict(skip=0))):
    for pad in '01':
        fr, fails = K.sequence(IB, [pbits], W, H, pad, I_HDR, [ph])
        p = fr[1] if len(fr) > 1 else None
        print('%-42s pad %s: %d pictures; predicted frame %s' % (name, pad, len(fr), K.describe(p)))
