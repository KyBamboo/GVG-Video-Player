# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What Windows' encoder makes across its settings and kinds of picture, and whether GVG's decoder agrees: sequence headers,
frame kinds, and frames identical to Windows' decoder.

  python survey.py [TAG]
"""
import sys
import numpy as np
import wmvlib as W, compare_frames as C, check_streams as S

GOP = S.GOP
BFRAMES = S.BFRAMES
QUALITY = 'fcbf57a3-7ea5-4b0c-9644-69b40c39c391'     # AVEncCommonQuality
SPEED = '98332df8-03cd-476b-89fa-3f9e442dec9f'       # AVEncCommonQualityVsSpeed
MODE = '1c0608e9-370c-4710-8a58-cb6181c42423'        # AVEncCommonRateControlMode
QP = '2cb5696b-23fb-4ce1-a0f9-ef5b90fd55ca'          # AVEncVideoEncodeQP

def fade(w, h, n, seed=2):
    """A texture fading to black and back, with a moving block."""
    base = np.frombuffer(S.pan(w, h, 1, seed=seed), dtype=np.uint8)
    cw, ch = (w + 1) // 2, (h + 1) // 2
    y = base[:w * h].reshape(h, w).astype(float)
    u = base[w * h:w * h + cw * ch].reshape(ch, cw).astype(float)
    v = base[w * h + cw * ch:].reshape(ch, cw).astype(float)
    out = bytearray()
    for t in range(n):
        g = abs(1 - 2 * t / max(n - 1, 1))
        yy = y * g
        out += np.clip(yy, 0, 255).astype(np.uint8).tobytes()
        out += np.clip(128 + (u - 128) * g, 0, 255).astype(np.uint8).tobytes()
        out += np.clip(128 + (v - 128) * g, 0, 255).astype(np.uint8).tobytes()
    return bytes(out)

def noise(w, h, n, seed=3):
    """Busy pictures: hard for the encoder."""
    rng = np.random.default_rng(seed)
    cw, ch = (w + 1) // 2, (h + 1) // 2
    return rng.integers(0, 256, (w * h + 2 * cw * ch) * n, dtype=np.uint8).tobytes()

def flash(w, h, n):
    """A pan with sudden scene changes."""
    a = np.frombuffer(S.pan(w, h, n, seed=5), dtype=np.uint8)
    b = np.frombuffer(S.pan(w, h, n, seed=6, speed=(3.25, 2.5)), dtype=np.uint8)
    fs = len(a) // n
    out = bytearray()
    for t in range(n):
        src = a if (t // 7) % 2 == 0 else b
        out += src[t * fs:(t + 1) * fs].tobytes()
    return bytes(out)

CONTENT = {'pan': S.pan, 'fade': fade, 'noise': noise, 'flash': flash}

CASES = [
    # content, w, h, n, kbps, props
    ('fade', 176, 144, 20, 300, []),
    ('fade', 320, 240, 20, 1000, []),
    ('fade', 320, 240, 20, 1000, [(BFRAMES, 1)]),
    ('flash', 176, 144, 24, 300, []),
    ('flash', 320, 240, 24, 1000, [(BFRAMES, 2)]),
    ('noise', 96, 96, 8, 2000, []),
    ('noise', 96, 96, 8, 200, []),
    ('pan', 320, 240, 20, 1000, [(GOP, 5)]),
    ('pan', 320, 240, 12, 1000, [(GOP, 1)]),
    ('pan', 1280, 720, 6, 8000, []),
    ('pan', 176, 144, 16, 1000, [(SPEED, 0)]),
    ('pan', 176, 144, 16, 1000, [(SPEED, 100)]),
    ('pan', 176, 144, 16, 600, [(MODE, 2), (QUALITY, 30)]),
    ('pan', 176, 144, 16, 600, [(MODE, 3), (QUALITY, 90)]),
    ('pan', 176, 144, 16, 600, [(MODE, 2), (QUALITY, 5)]),
    ('pan', 176, 144, 16, 600, [(QP, 5)]),
    ('pan', 176, 144, 16, 600, [(QP, 25)]),
    ('pan', 178, 146, 16, 600, []),
    ('pan', 33, 33, 16, 200, []),
    ('pan', 720, 480, 8, 3000, [(BFRAMES, 1)]),
]

def kinds(units, nb):
    out = {}
    for u in units:
        if len(u) == 0:
            k = 'empty'
        else:
            bits = '{:08b}'.format(u[0])
            k = 'P' if bits[2] == '1' else ('I' if not nb or bits[3] == '1' else 'B')
        out[k] = out.get(k, 0) + 1
    return out

QUICK = [c for c in CASES if c[0] in ('fade', 'flash')]

if __name__ == '__main__':
    if '--quick' in sys.argv:
        CASES = QUICK
    tag = next((a for a in sys.argv[1:] if not a.startswith('-')), 'WMV3')
    privs = set()
    for (kind, w, h, n, kbps, pr) in CASES:
        frames = CONTENT[kind](w, h, n)
        props = [W.prop(k, -1, v) for k, v in pr]
        try:
            units, keys, times, priv = W.encode(tag, frames, w, h, kbps=kbps, props=props)
        except RuntimeError as e:
            print(kind, w, h, kbps, pr, 'encoder: ', e, flush=True)
            continue
        privs.add(priv.hex())
        nb = priv[3] & 0x70 if tag == 'WMV3' else 1
        a, _, fails, _ = W.decode(tag, w, h, priv, units)
        b, damaged = C.ours(tag, w, h, priv, units)
        same = sum(all(np.array_equal(a[i][c], b[i][c]) for c in range(3)) for i in range(min(len(a), len(b))))
        print('%-5s %dx%d %d kbps %-40s priv %s %s: Windows %d frames, GVG %d (%d damaged), identical %d' % (
            kind, w, h, kbps, [(k[:4], v) for k, v in pr], priv.hex()[:12], kinds(units, nb), len(a), len(b), damaged, same), flush=True)
    print('private data seen:', sorted(privs))
