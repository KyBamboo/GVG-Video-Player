# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Block means of the first macroblock rows: the encoder's luma-160 frame through Windows, and the hand-built one."""
import w8lib as L, w7lab as K

units, keys, times, priv = L.encode('WMV1', L.flat(176, 144, 160, 128, 128, 2), 176, 144, 2000)
fr, fails = L.decode('WMV1', 176, 144, priv, units[:1])
m, flat = L.blocks(fr[0][0])
print('encoder frame through Windows:', K.describe(fr[0]))
print(m[:4, :6])
DC32 = '000000110001100'
for name, mb in (('hand-built', '10' + DC32 + '111' + '0000'), ):
    f, _ = K.i_frame(mb + K.ZERO_MB * (K.N_MB - 1), q=2)
    m, flat = L.blocks(f[0])
    print(name, K.describe(f))
    print(m[:4, :6], flat[:4, :6].all())
# the encoder's first unit with its header swapped for ours: does the body give 160?
bits = L.bits_of(units[0])
hdr_len = 2 + 5 + 5 + 5 + 11 + 1 + 1 + 1
print('encoder header bits', bits[:hdr_len], 'ours', K.i_header(q=2, kbit=2000))
f, _ = K.i_frame(bits[hdr_len:], q=2, kbit=2000)
print('encoder body under our header:', K.describe(f))
