# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Which code table, whether noise coding, how many block sizes (tools/wmaprobe).

Windows' decoder chooses these from the sample rate, the channels and the bit
rate in the codec data, and src/wma.c follows rules worked out from it. For
each format here a frame-long block with three coefficients (levels 1 at
bins 0, 3 and 9) is coded with the table and the number of noise band flags
the rules predict; it must parse cleanly, and with one flag more or less, or
another table, it must not. The block sizes (their count sets the width of
the size fields) and the superframe's bit offset field are in every probe
too. The bit rates include points just either side of every threshold.
With --version 1, WMA 1 frames (VLC exponents, a frame to a packet, the
coefficients from bin 3) at the same rates.
Usage: rules.py [--rates 8000,11025,...] [--quick] [--version 1]
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmalib as w

RATES = [8000, 11025, 16000, 22050, 32000, 44100, 48000]

def bitrates(rate, ch):
    """Typical bit rates, and the rules' thresholds either side by 3%."""
    out = {6000, 10000, 16000, 20000, 32000, 48000, 64000, 96000, 128000, 160000, 192000}
    per = ch * rate
    for bps1 in (0.61, 0.72, 1.16):
        bps = bps1 / 1.6 if ch == 2 else bps1
        out |= {int(bps * per * 0.97), int(bps * per * 1.03)}
    for bps in (0.5, 0.6, 0.625, 0.75, 0.8):
        out |= {int(bps * per * 0.97), int(bps * per * 1.03)}
    return sorted(b for b in out if 0.05 <= b / per <= 4)

def parses(fmt, table, nh):
    c = w.Codes(table + '0')
    first = 20 if fmt.version == 1 else 36  # WMA 1's first exponent has 5 bits
    b = {'size': 0, 'coded': (1,) + (0,) * (fmt.channels - 1), 'gain': 60, 'noise': '0' * nh,
         'exps': [first] * len(fmt.bands(0)), 'coef': c.coef(0, 1) + c.coef(2, 1) + c.coef(5, 1) + c.eob}
    pcm = w.run(fmt, [b])
    cc = w.block_coefs(fmt, pcm, [b], 0, scale=fmt.unit(0))
    if len(pcm) < 3 * fmt.frame_len:
        return False
    nz = list(np.nonzero(np.abs(cc) > 0.3)[0])
    s = fmt.coef_start
    return nz == [s, s + 3, s + 9] and all(abs(cc[i] - 1) < 0.1 for i in nz) and \
        float(np.abs(pcm[2 * fmt.frame_len:3 * fmt.frame_len]).max()) == 0  # and silence after the block

if __name__ == '__main__':
    args = sys.argv[1:]
    rates = [int(r) for r in w.opt(args, '--rates', ','.join(map(str, RATES))).split(',')]
    version = int(w.opt(args, '--version', '2'))
    bad = total = 0
    for rate in rates:
        for ch in (1, 2):
            for flags in ((0x01,) if version == 1 else (0x0f,) if '--quick' in args else (0x0f, 0x1f)):
                for br in bitrates(rate, ch):
                    fmt = w.Format(rate, ch, br, flags, version=version)
                    nh = len(fmt.high_bands(0))
                    total += 1
                    ok = parses(fmt, fmt.table, nh)
                    wrong = [(t, n) for t, n in ((fmt.table, nh - 1), (fmt.table, nh + 1)) + tuple(
                        (t, nh) for t in 'abc' if t != fmt.table) if n >= 0 and parses(fmt, t, n)]
                    if not ok or wrong:
                        bad += 1
                        print('%-36s predicted table %s, %d noise flags: %s%s' % (
                            fmt, fmt.table.upper(), nh, 'parses' if ok else 'DOES NOT PARSE',
                            '; also parses with %s' % wrong if wrong else ''))
            print('%5d Hz done (%d formats so far, %d not as predicted)' % (rate, total, bad))
    print('%d formats, %d not as the rules predict' % (total, bad))
