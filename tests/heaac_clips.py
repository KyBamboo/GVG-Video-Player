# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""HE-AAC test clips for tests\\run_tests.ps1: tagged_audio.py's synthesised music through tools\\aacprobe's plain
HE-AAC encoder (Windows' AAC encoder writes AAC-LC only).

  heaac_clips.py DIR    DIR\\heaac.m4a     stereo HE-AAC: SBR over a 22.05 kHz core, implicitly signalled
                        DIR\\heaacv2.m4a   HE-AAC v2: parametric stereo over a mono core, implicitly signalled
                        DIR\\heaacds.m4a   heaac.m4a's frames signalling downsampled SBR (output at the core rate)

Needs numpy.
"""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'tools', 'aacprobe'))
import numpy as np
import aaclib, sbrenc, m4a
from tagged_audio import synth, RATE

def main(out):
    os.makedirs(out, exist_ok=True)
    x = synth(12.0).astype(float)
    v1 = None
    for name, ps in (('heaac.m4a', False), ('heaacv2.m4a', True)):
        units, asc, core_rate = sbrenc.encode(x, RATE, ps=ps)
        m4a.write(os.path.join(out, name), units, asc, core_rate, 1 if ps else 2)
        print('wrote', name, '(%d frames)' % len(units))
        v1 = v1 or (units, core_rate)
    units, core_rate = v1  # (last: run_tests.ps1 looks for it)
    ds = aaclib.asc(core_rate, 2, sbr=True, signal='compat', downsampled=True)
    m4a.write(os.path.join(out, 'heaacds.m4a'), units, ds, core_rate, 2)
    print('wrote heaacds.m4a (%d frames)' % len(units))

if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
