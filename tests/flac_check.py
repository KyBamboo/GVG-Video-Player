# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Decode flac_torture.py streams with gvg (--compare --audio --dump) and
check them sample for sample against the encoder's PCM; Media Foundation's
verdict is shown too when it can open the file.

usage: flac_check.py PREFIX [PREFIX ...]   (PREFIX.flac and PREFIX.pcm must exist)
"""
import os, re, subprocess, sys
import numpy as np

GVG = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'build', 'gvg.exe')
bad = 0
for prefix in sys.argv[1:]:
    prefix = os.path.abspath(prefix)
    flac = prefix + '.flac'
    head = open(flac, 'rb').read(42)
    si = head[8:42]
    packed = int.from_bytes(si[10:18], 'big')
    rate, ch, bits, total = packed >> 44, ((packed >> 41) & 7) + 1, ((packed >> 36) & 31) + 1, packed & ((1 << 36) - 1)
    for f in (prefix + '.ours.f32', prefix + '.ref.f32'):
        if os.path.exists(f):
            os.remove(f)
    seconds = int(total / rate) + 2
    out = subprocess.run([GVG, '--compare', flac, '--audio', '--frames', str(seconds), '--dump', prefix],
                         capture_output=True, text=True, errors='replace').stderr
    mf = 'unavailable' if 'Media Foundation audio unavailable' in out else (
        'exact' if re.findall(r'max difference ([0-9.]+)', out) and all(float(x) == 0 for x in re.findall(r'max difference ([0-9.]+)', out)) else 'DIFFERS')
    damaged = len(re.findall(r'damaged', out))
    pcm = np.fromfile(prefix + '.pcm', dtype='<i4').reshape(-1, ch)
    if not os.path.exists(prefix + '.ours.f32'):
        print('FAIL', os.path.basename(prefix), 'no output:', [l for l in out.splitlines() if 'flac' in l or "can't" in l][:3])
        bad += 1
        continue
    ours = np.fromfile(prefix + '.ours.f32', dtype='<f4').reshape(-1, ch)
    want = (pcm.astype(np.float64) * 2.0 ** (1 - bits)).astype(np.float32)
    n = min(len(ours), len(want))
    if bits <= 24:
        diff = np.nonzero(np.any(ours[:n] != want[:n], axis=1))[0]
    else:  # float32 can't hold 32-bit samples exactly
        diff = np.nonzero(np.any(np.abs(ours[:n].astype(np.float64) - want[:n]) > 2.0 ** (1 - 24), axis=1))[0]
    ok = len(diff) == 0 and len(ours) == len(want) and damaged == 0
    bad += not ok
    info = '%d Hz %d ch %d bit, %d samples' % (rate, ch, bits, total)
    print('%s %-10s %s: ours %d samples, %d differ%s; damaged %d; Media Foundation %s' % (
        'ok  ' if ok else 'FAIL', os.path.basename(prefix), info, len(ours), len(diff),
        (' (first at %d)' % diff[0]) if len(diff) else '', damaged, mf))
print('---', bad, 'failed')
