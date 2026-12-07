# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
import sys, os, time
P = os.path.dirname(os.path.abspath(__file__))  # (this folder: x8w and data\ are here)
sys.path.insert(0, P)
os.chdir(P)
import x8w as W

E = '1010101011000000001101101010000100101110000111001011100101001101101'
AC = E[21:66]
q = 9
for pre in (E[:16] + '0000' + '0', E[:16] + '0011' + '1', E[:16] + '1111' + '0'):
    b = pre + AC
    f = W.frame(b, q)
    print('%-24s' % pre, 'broken' if f is None else (W.ends_at(b, len(b), q, 0), W.sparse(f, q)))
W.STRICT[0] = False
t = time.time()
codes, left = W.walk_dc('1' + '010', q, tail=AC, log=True)
print(len(codes), W.kraft(codes), left, '%.0f s' % (time.time() - t))
