# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""AW pulse frames (type 2): bit layout hypothesis for parsing, checked against Windows' encoder streams."""
import vparse as P
BASE = P.Parser

# hypothesis: frame-level start offsets of the pulse train, by the 6(+2)-bit coordinate code
START = [-11, -9, -7, -5, -3, -1, 1, 3, 5, 7, 9, 11, 13, 15, 18, 17, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30,
         31, 32, 33] + list(range(35, 160, 2))

def coords(b, pitch):
    bits = b.get(6)
    ext = bits >= 54
    if ext:
        bits += (bits - 54) * 3 + b.get(2)
    off = START[bits]
    rng = 24 if min(pitch[0], pitch[1]) > 32 else 16
    o = off
    while o < 0:
        o += pitch[0]
    n0 = (pitch[0] - 1 + 80 - o) // pitch[0]
    return dict(ext=ext, n0=n0, code=bits, rng=rng)

class AwParser(BASE):
    def aw_coords(self, b, pitch):
        self.aw = coords(b, pitch)
    def block(self, b, n, nb, acb, fcb, dbl, pitch):
        if fcb != 'aw':
            return BASE.block(self, b, n, nb, acb, fcb, dbl, pitch)
        # pulse set 2 (an index + sign), then set 1 (12 bits, 10 in block 0 of an extended code)
        b.get(5 - 2 * n if self.aw['n0'] > 0 else 4)
        b.get(1)
        b.get(12 - 2 * (self.aw['ext'] and n == 0))
        b.get(7)

def parse(t, data):
    old = P.Parser
    P.Parser = AwParser
    try:
        return P.parse_stream(t, data, log=None)
    finally:
        P.Parser = old
