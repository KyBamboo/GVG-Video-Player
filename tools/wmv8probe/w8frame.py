# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 key frames against the model: random frames from w7frame.Model (WMV 7's macroblock layer, with options)
behind a WMV 8 header (w8lab), compared with Windows' pictures.

check(n, seed, ...) prints the frames that differ; idct= swaps the inverse transform."""
import random
import numpy as np
import w8lab as E, w7frame as WF, w8model as W8


def check(n, seed, mbw=4, mbh=3, verbose=3, everything=False, idct=None, only=None, sw=None, lf_order='h',
          lf_chroma=True, **kw):
    rng = random.Random(seed)
    bad = 0
    for t in range(n):
        q = rng.randrange(1, 32)
        opts = dict(kw)
        swd = dict(sw or {})
        if everything:
            swd = dict(swd, j=rng.randrange(2), per_mb=rng.randrange(2), mspel=rng.randrange(2), abt=rng.randrange(2),
                       tlmv=rng.randrange(2))
            opts.update(rl=rng.randrange(3), rl_chroma=rng.randrange(3), dc=rng.randrange(2),
                        per_mb=bool(swd['per_mb']) and rng.random() < 0.5, esc_odds=rng.choice([0, 0.1, 0.3]),
                        acpred_odds=rng.random(), coded_odds=rng.random(), max_codes=rng.randrange(1, 9),
                        sel_after_acpred=True)
        m = WF.Model(mbw, mbh, q, rng, idct=idct, **opts)
        bits = m.frame_bits()
        if only is not None and t != only:
            continue
        priv = E.settings(**swd)
        s = E.switches(priv)
        hdr = E.i_header(s, q=q, per_mb_rl=1 if m.per_mb else 0, rl_chroma=m.rl_chroma, rl=m.rl, dc=m.dct)
        f = E.picture(priv, 16 * mbw, 16 * mbh, hdr + bits)
        want = m.planes
        if s['loop']:
            want = [W8.loop_filter(p, q, lf_order) if i == 0 or lf_chroma else p for i, p in enumerate(want)]
        if f is None:
            msg = 'no picture'
        else:
            d = [np.argwhere(f[i].astype(int) != want[i]) for i in range(3)]
            msg = ', '.join('plane %d %d samples, first %s' % (i, len(x), x[0].tolist()) for i, x in enumerate(d) if len(x))
        if only is not None:
            return f, m, msg
        if msg:
            bad += 1
            if bad <= verbose:
                print('frame %d (q %d): %s' % (t, q, msg))
    print('%d of %d frames exact' % (n - bad, n))
    return bad
