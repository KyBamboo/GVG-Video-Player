# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 at quantisers 1-5: does a final DC code carry a bit after it? Block 0's value for final levels whose two
readings (2 q |L| and 2 q |L| - q) round apart, followed by 0 or 1; and block 1's value (its own DC code read from
there) to see where block 0 ends.

  python x8_lowq_dc2.py Q
"""
import sys, os, json
import x8w as W

q = int(sys.argv[1]) if len(sys.argv) > 1 else 5
W.setsize(32, 16)
LQ = json.load(open(os.path.join(W.L.DATA, 'x8_dc_lq_full.json')))
fin = {r[2]: r[0] for r in LQ['0'] if r[1] == 'final' and r[2] is not None}
for L in (40, 33, 17, 9, 3, 2, 1, 0, -1, -2, -3, -9, -40):
    out = []
    for X in ('0', '1', '00', '01', '10', '11'):
        f = W.frame('0' + '000' + fin[L] + X, q)
        out.append('%s:%s/%s' % (X, '-' if f is None else W.value(f, 0), '-' if f is None else W.value(f, 1)))
    print('L %3d (2q|L| %d, -q %d): %s' % (L, 2 * q * abs(L), 2 * q * abs(L) - q, '  '.join(out)), flush=True)
