# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built WMV 8 (WMV2) frames: the 4 bytes of settings (w8_survey.py: frame rate 5, bit rate 11, six switches,
a 3-bit field, 7 bits) and frame headers from named fields, as hypotheses; Windows' decoding of a sequence.

The switches' meanings are hypotheses until tested (their order here: mspel, loop, abt, j, tlmv, per_mb), as is
the 3-bit field (a slice count)."""
import w8lib as L

SW = ('mspel', 'loop', 'abt', 'j', 'tlmv', 'per_mb')


def settings(fps=30, kbit=300, slices=1, rest=0, **sw):
    """The 4 bytes; switches default to 1."""
    b = L.ub(fps, 5) + L.ub(kbit, 11) + ''.join(str(sw.get(k, 1)) for k in SW) + L.ub(slices, 3) + L.ub(rest, 7)
    return L.to_bytes(b)


def switches(priv):
    b = L.bits_of(priv)
    return dict(zip(SW, (int(c) for c in b[16:22])), slices=int(b[22:25], 2))


def sel(v):
    return ['0', '10', '11'][v]


def i_header(sw, q=4, seven=0, j=0, per_mb_rl=0, rl_chroma=0, rl=0, dc=0):
    """A key frame's header: type 0, 7 bits, quantiser, [X8 flag], [per-macroblock selector flag], [chroma and
    luma table selectors], DC table."""
    s = '0' + L.ub(seven, 7) + L.ub(q, 5)
    if sw['j']:
        s += str(j)
        if j:
            return s
    if sw['per_mb']:
        s += str(per_mb_rl)
    if not (sw['per_mb'] and per_mb_rl):
        s += sel(rl_chroma) + sel(rl)
    return s + str(dc)


def sequence(priv, w, h, frames, pad='0'):
    """Windows' decoding of frames given as bit strings (headers included): (pictures, failures)."""
    return L.decode('WMV2', w, h, priv, [L.to_bytes(b, pad) for b in frames])


def picture(priv, w, h, bits, pad='0'):
    fr, fails = sequence(priv, w, h, [bits], pad)
    return fr[0] if fr else None
