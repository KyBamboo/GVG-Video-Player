# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Static sprites (sprite_enable 1) put to Windows' MPEG-4 decoder, beside GMC (sprite_enable 2) written by the same
layer header: a version 2 layer whose sprite_enable field is all that differs, an I VOP, then an S VOP (GMC: every
macroblock not coded; static: only the warping points, as the standard's static S VOPs carry).

    py -3.11 sprite_probe.py

Found: Windows decodes the plain and GMC streams (one and two pictures) but not the static sprite one: with the
headers in the stream it gives no picture at all, and with them as the media type's user data it refuses the type.
So Windows has no static sprite decoding to check one of ours against (nor has FFmpeg), and ours refuses such
streams as before."""
import random
import enc as E, gmc as G
from mp4vlib import Vol, decode, Bits, time_bits


def layer(w, h, sprite, sw, sh, left=0, top=0, points=1, accuracy=3):
    """The headers up to the layer's end: Advanced Simple, verid 2, sprite_enable (2 bits) and its fields."""
    b = Bits()
    b.startcode(0xB0)
    b.put(0xF5, 8)  # Advanced Simple profile, level 5
    b.startcode(0xB5)
    b.put(0, 1); b.put(1, 4); b.put(0, 1); b.stuff()
    b.startcode(0x00)
    b.startcode(0x20)
    b.put(0, 1); b.put(0x11, 8)  # random_accessible_vol, Advanced Simple
    b.put(1, 1); b.put(2, 4); b.put(1, 3)  # is_object_layer_identifier, verid 2, priority
    b.put(1, 4); b.put(0, 1)  # aspect, vol_control_parameters
    b.put(0, 2); b.put(1, 1); b.put(30, 16); b.put(1, 1); b.put(0, 1); b.put(1, 1)  # rectangular, 30 Hz
    b.put(w, 13); b.put(1, 1); b.put(h, 13); b.put(1, 1)
    b.put(0, 1); b.put(1, 1)  # interlaced, obmc_disable
    b.put(sprite, 2)
    if sprite == 1:  # sprite_width, sprite_height, sprite_left_coordinate, sprite_top_coordinate
        for x in (sw, sh, left, top):
            b.put(x & 0x1fff, 13); b.put(1, 1)
    if sprite in (1, 2):
        b.put(points, 6); b.put(accuracy, 2); b.put(0, 1)  # warping points, accuracy, brightness change
        if sprite == 1:
            b.put(0, 1)  # low_latency_sprite_enable
    b.put(0, 1); b.put(0, 1)  # not_8_bit, quant_type
    b.put(0, 1)  # quarter_sample
    b.put(1, 1); b.put(1, 1); b.put(0, 1)  # complexity estimation off, resync markers off, no partitioning
    b.put(0, 1); b.put(0, 1); b.put(0, 1)  # newpred, reduced resolution, scalability
    b.stuff()
    return b


def s_vop_head(t):
    b = Bits()
    b.startcode(0xB6)
    b.put(3, 2); b.put(0, 1); b.put(1, 1); b.put(t, time_bits(30)); b.put(1, 1); b.put(1, 1)
    return b


def picture(w, h, qp, rng):
    """An I VOP's macroblocks: DC plus a few low coefficients at random."""
    mbs = []
    for my in range(h // 16):
        row = []
        for mx in range(w // 16):
            blocks = []
            for k in range(6):
                L = [0] * 64
                L[0] = rng.randrange(40, 200) * 8 // E.dc_scaler(qp, k >= 4)
                for pos in rng.sample(range(1, 10), 3):
                    L[E.ZIGZAG[pos]] = rng.randrange(-4, 5)
                blocks.append(L)
            row.append(dict(qp=qp, ac_pred=0, blocks=blocks))
        mbs.append(row)
    return mbs


def main():
    rng = random.Random(2)
    w, h, qp = 64, 48, 6
    for sprite, label in ((0, 'no sprite'), (2, 'GMC'), (1, 'static sprite')):
        first = E.IFrame(Vol(w, h), picture(w, h, qp, rng), qp).encode(layer(w, h, sprite, w, h))
        units = [first]
        s = s_vop_head(1)
        if sprite == 2:  # rounding, dc_thr, the point, quant, fcode, every macroblock not coded
            s.put(0, 1); s.put(0, 3); s.code(G.trajectory([(4, 2)])); s.put(qp, 5); s.put(1, 3)
            for _ in range((w // 16) * (h // 16)):
                s.put(1, 1)
        if sprite == 1:  # dc_thr, the point, then next_start_code
            s.put(0, 3); s.code(G.trajectory([(4, 2)]))
        if sprite:
            s.stuff()
            units.append(s.bytes())
        for in_type in (False, True):
            u, priv = units, b''
            if in_type:
                i = first.find(b'\x00\x00\x01\xb6')
                priv, u = first[:i], [first[i:]] + units[1:]
            try:
                fr, _, _, _ = decode(u, w, h, priv)
                result = '%d pictures of %d frames' % (len(fr), len(u))
            except RuntimeError as e:
                result = 'refused (%s)' % e
            print('%-14s headers %-28s %s' % (label, 'as the type\'s user data:' if in_type else 'in the stream:', result))


if __name__ == '__main__':
    main()
