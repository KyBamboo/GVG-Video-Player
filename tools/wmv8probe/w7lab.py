# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built WMV 7 (WMV1) key frames for the probes: the header from named fields, bit strings for the macroblocks,
and what Windows' decoder makes of them.

Header (measured on the encoder's frames, header_survey.py): type (2: 0 key frame), quantiser (5), slice code (5;
the encoder writes 26), frame rate (5), bit rate in kbit/s (11), rounding flag (1), then above 50 kbit/s a flag for
table selectors per macroblock, else (or when that flag is 0) the chroma and luma coefficient table selectors (0, 10,
11), then the DC table selector (1).
"""
import json, os
import w8lib as L

W_, H_ = 176, 144
MBW, MBH = W_ // 16, H_ // 16
N_MB = MBW * MBH

# From flat_frames.py: a macroblock with no AC and every DC difference zero, under DC table 0
ZERO_MB = '1011110000'


def i_header(q=4, slice_code=26, fps=30, kbit=300, flip=1, per_mb_rl=1, rl_chroma=0, rl=0, dc=0):
    s = L.ub(0, 2) + L.ub(q, 5) + L.ub(slice_code, 5) + L.ub(fps, 5) + L.ub(kbit, 11) + L.ub(flip, 1)
    if kbit > 50:
        s += L.ub(per_mb_rl, 1)
    if kbit <= 50 or not per_mb_rl:
        s += ['0', '10', '11'][rl_chroma] + ['0', '10', '11'][rl]
    return s + L.ub(dc, 1)


def p_header(q=4, skip=1, rl=0, dc=0, mv=0, kbit=40, per_mb_rl=0):
    """A predicted frame's header (p_survey.py): type 01, quantiser, skip codes in use, above 50 kbit/s (the key
    frame's bit rate) the per-macroblock selector flag, else (or when it is 0) the table selector, DC table, vector
    table."""
    s = '01' + L.ub(q, 5) + L.ub(skip, 1)
    if kbit > 50:
        s += L.ub(per_mb_rl, 1)
    if kbit <= 50 or not per_mb_rl:
        s += ['0', '10', '11'][rl]
    return s + L.ub(dc, 1) + L.ub(mv, 1)


def sequence(i_bits, p_bits_list, w=W_, h=H_, pad='0', i_hdr=None, p_hdrs=None):
    """Windows' decoding of a key frame (macroblock bits i_bits, header from i_hdr) and predicted frames (each
    macroblock bits, header fields from p_hdrs[k]): the list of pictures (None for a frame missing from the output)
    and failures."""
    i_hdr = i_hdr or {}
    units = [L.to_bytes(i_header(**i_hdr) + i_bits, pad)]
    for k, p in enumerate(p_bits_list):
        units.append(L.to_bytes(p_header(kbit=i_hdr.get('kbit', 40), **((p_hdrs or [{}] * len(p_bits_list))[k])) + p, pad))
    fr, fails = L.decode('WMV1', w, h, b'', units)
    return fr, fails


def i_frame(mb_bits, pad='0', w=W_, h=H_, **hdr):
    """Windows' decoding of one key frame with these macroblock bits: (y, u, v) or None, failures."""
    fr, fails = L.decode('WMV1', w, h, b'', [L.to_bytes(i_header(**hdr) + mb_bits, pad)])
    return (fr[0] if fr else None), fails


_OWN = None


def pattern_code(own):
    """The key-frame pattern code of a pattern's own bits (block_pred.py, data/mb_i_codes.json)."""
    global _OWN
    if _OWN is None:
        _OWN = {p: c for c, p in json.load(open(os.path.join(L.DATA, 'mb_i_codes.json'))).items()}
    return _OWN[own]


def luma_pred(flags, bx, by):
    """A luma block's predicted coded flag from its left (a), top-left (b) and top (c) neighbours (block_pred.py)."""
    a, b, c = flags.get((bx - 1, by), 0), flags.get((bx - 1, by - 1), 0), flags.get((bx, by - 1), 0)
    return c if b != c else a


def mb_bits(mbs, mbw, slice_rows=0, slice_resets_pattern=True, sel_after_acpred=False):
    """Macroblock bits from what each holds: a list (raster order) of (acpred, [6 x (dc_bits, ac_bits)]) or
    (acpred, blocks, sel_bits), ac_bits '' for a block without AC; sel_bits (a per-macroblock table selector) go
    after the pattern code, or after the AC prediction bit. The pattern codes follow from the blocks with AC through
    the prediction rule; with slice_rows (and slice_resets_pattern), blocks above a slice's first row count as
    outside."""
    flags, out = {}, ''
    for k, mb in enumerate(mbs):
        acpred, blocks = mb[0], mb[1]
        sel = mb[2] if len(mb) > 2 else ''
        mbx, mby = k % mbw, k // mbw
        if slice_rows and slice_resets_pattern and mby % slice_rows == 0:
            flags = {key: v for key, v in flags.items() if key[1] >= 2 * mby}  # (forget the slice above)
        own = 0
        for i, (dc, ac) in enumerate(blocks):
            bit = 1 if ac else 0
            if i < 4:
                bx, by = 2 * mbx + (i & 1), 2 * mby + (i >> 1)
                own |= (bit ^ luma_pred(flags, bx, by)) << (5 - i)
                flags[(bx, by)] = bit
            else:
                own |= bit << (5 - i)
        head = pattern_code(own) + (str(acpred) + sel if sel_after_acpred else sel + str(acpred))
        out += head + ''.join(dc + ac for dc, ac in blocks)
    return out


def zero_blocks(zl='1', zc='00'):
    return [(zl, '')] * 4 + [(zc, '')] * 2


def describe(f):
    """A short account of a decoded frame: None, or each plane's distinct values (up to 6)."""
    if f is None:
        return 'broken'
    out = []
    for name, p in zip('yuv', f):
        vals = sorted(set(int(v) for v in p.flatten()))
        out.append('%s %s' % (name, vals if len(vals) <= 6 else '%d values %d-%d' % (len(vals), vals[0], vals[-1])))
    return ', '.join(out)
