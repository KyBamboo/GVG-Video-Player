# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's VC-1 decoder against Windows' on streams from Windows' encoder: panning texture with moving blocks at a range of
sizes and rates, with and without B frames.

  python check_streams.py [TAG] [--quick]
"""
import sys
import numpy as np
import wmvlib as W, compare_frames as C

GOP = '95f31b26-95a4-41aa-9303-246a7fc6eef1'
BFRAMES = '8d390aac-dc5c-4200-b57f-814d04babab2'

def pan(w, h, n, seed=1, speed=(1.25, 0.75)):
    """n I420 frames: a smooth random texture scrolling at a steady speed, and blocks moving across it."""
    rng = np.random.default_rng(seed)
    bw, bh = w + 64 + int(abs(speed[0]) * n) + 2, h + 64 + int(abs(speed[1]) * n) + 2
    def texture(a, b, amp):
        t = rng.normal(0, 1, (b, a))
        for _ in range(2):
            t = (t + np.roll(t, 1, 0) + np.roll(t, 1, 1) + np.roll(t, -1, 0) + np.roll(t, -1, 1)) / 5
        return 128 + amp * t / t.std()
    ty, tu, tv = texture(bw, bh, 40), texture(bw, bh, 20), texture(bw, bh, 20)
    def sample(t, ox, oy, sw, sh, scale):
        ox, oy = ox / scale, oy / scale
        x0, y0 = int(np.floor(ox)), int(np.floor(oy))
        fx, fy = ox - x0, oy - y0
        a = t[y0:y0 + sh + 1, x0:x0 + sw + 1]
        return ((1 - fy) * ((1 - fx) * a[:-1, :-1] + fx * a[:-1, 1:]) + fy * ((1 - fx) * a[1:, :-1] + fx * a[1:, 1:]))
    blocks = [(rng.integers(0, max(w - 16, 1)), rng.integers(0, max(h - 16, 1)), rng.uniform(-6, 6), rng.uniform(-4, 4),
               rng.integers(30, 220), rng.integers(8, 32), rng.integers(8, 32)) for _ in range(5)]
    cw, ch = (w + 1) // 2, (h + 1) // 2
    out = bytearray()
    for t in range(n):
        ox, oy = 8 + (abs(speed[0]) * t), 8 + (abs(speed[1]) * t)
        y = sample(ty, ox, oy, w, h, 1)
        u = sample(tu, ox, oy, cw, ch, 2)
        v = sample(tv, ox, oy, cw, ch, 2)
        for (bx, by, vx, vy, lum, sw, sh) in blocks:
            x = int(bx + vx * t) % max(w - int(sw), 1)
            yy = int(by + vy * t) % max(h - int(sh), 1)
            y[yy:yy + sh, x:x + sw] = lum + (np.arange(sw) % 5) * 6
        out += np.clip(y, 0, 255).astype(np.uint8).tobytes()
        out += np.clip(u, 0, 255).astype(np.uint8).tobytes()
        out += np.clip(v, 0, 255).astype(np.uint8).tobytes()
    return bytes(out)

CASES = [
    # w, h, frames, kbps, B frames
    (176, 144, 24, 200, 0), (176, 144, 24, 1000, 0), (320, 240, 24, 500, 0), (320, 240, 24, 3000, 0),
    (352, 288, 20, 100, 0), (640, 360, 16, 2000, 0), (100, 76, 24, 300, 0), (64, 64, 24, 8000, 0),
    (176, 144, 24, 1000, 1), (320, 240, 24, 1500, 2), (352, 288, 24, 500, 1), (320, 240, 24, 300, 2),
]

if __name__ == '__main__':
    tag = next((a for a in sys.argv[1:] if not a.startswith('-')), 'WMV3')
    bad = 0
    cases = CASES[:4] if '--quick' in sys.argv else CASES
    for (w, h, n, kbps, nb) in cases:
        frames = pan(w, h, n)
        props = [W.prop(BFRAMES, -1, nb)] if nb else []
        units, keys, times, priv = W.encode(tag, frames, w, h, kbps=kbps, props=props)
        print('%dx%d %d kbps, B %d: private %s, %d units of %d bytes' % (w, h, kbps, nb, priv.hex()[:16], len(units), sum(map(len, units))), flush=True)
        n_cmp, same = C.compare(tag, w, h, priv, units)
        if same != n_cmp or n_cmp < len(units):
            bad += 1
    print('cases with differences:', bad)
