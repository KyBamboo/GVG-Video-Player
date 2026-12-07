# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Check our MPEG-1/2 video decoder against the MPEG reference decoder.

Usage: mpeg2_conformance.py FOLDER --ref mpeg2decode.exe [--ts]

FOLDER holds MPEG video streams, such as the ISO/IEC 13818-4 Main Profile
and 4:2:2 Profile conformance bitstreams (https://standards.iso.org/ittf/
PubliclyAvailableStandards/ISO_IEC_13818-4_2004_Conformance_Testing/Video/
bitstreams/main-profile/ and 422-profile/, gunzipped; not kept here). --ref is the MPEG Software Simulation Group's reference decoder
(mpeg2decode, built from its sources; not kept here either): it decodes each
stream to planar YUV frames (-r: its double-precision reference IDCT, which
our decoder follows exactly). gvg decodes the same stream with --compare
--yuv --software, and every frame must be identical. With --ts each stream
is first put in an MPEG transport stream (tests/mp42ts.py), to check our
transport stream reader on the way.
"""
import os, shutil, struct, subprocess, sys, tempfile

here = os.path.dirname(os.path.abspath(__file__))
gvg = os.path.join(here, '..', 'build', 'gvg.exe')

def ref_frames(ref, path, tmp):
    subprocess.run([ref, '-b', path, '-f', '-r', '-o0', os.path.join(tmp, 'f%d'), '-q'], capture_output=True, timeout=600)
    frames, k = [], 0
    while os.path.exists(os.path.join(tmp, 'f%d.Y' % k)):
        frames.append(b''.join(open(os.path.join(tmp, 'f%d.%s' % (k, c)), 'rb').read() for c in 'YUV'))
        k += 1
    return frames

def our_frames(path, tmp):
    yuv = os.path.join(tmp, 'gvg.yuv')
    r = subprocess.run([gvg, '--compare', path, '--yuv', yuv, '--frames', '100000', '--software'], capture_output=True,
                       text=True, errors='replace', timeout=600)
    data = open(yuv, 'rb').read() if os.path.exists(yuv) else b''
    frames, i = [], 0
    while i + 12 <= len(data):  # each frame: width, height, bytes per sample (+ 2 << 16 for 4:2:2), then the planes
        w, h, word = struct.unpack_from('<3I', data, i)
        bps, cf = word & 0xffff, word >> 16
        i += 12
        n = (w * h + 2 * ((w + 1) // 2) * (h if cf == 2 else (h + 1) // 2)) * bps
        frames.append(data[i:i + n])
        i += n
    backend = next((l.split('test: ', 1)[1] for l in r.stderr.splitlines() if 'test: ' in l), 'no decoder')
    return frames, backend

def main():
    a = sys.argv[1:]
    if len(a) < 3 or '--ref' not in a:
        sys.exit(__doc__)
    folder, ref = a[0], a[a.index('--ref') + 1]
    streams = sorted(os.path.join(folder, f) for f in os.listdir(folder)
                     if os.path.isfile(os.path.join(folder, f)) and not f.lower().endswith(('.txt', '.log', '.trace', '.md5')))
    ok = 0
    for path in streams:
        tmp = tempfile.mkdtemp()
        try:
            refs = ref_frames(ref, path, tmp)
            src = path
            if '--ts' in a:
                src = os.path.join(tmp, 's.ts')
                subprocess.run([sys.executable, '-I', os.path.join(here, 'mp42ts.py'), path, src], capture_output=True,
                               timeout=600)
            ours, backend = our_frames(src, tmp)
            bad = [j for j in range(min(len(refs), len(ours))) if refs[j] != ours[j]]
            good = refs and not bad and len(refs) == len(ours)
            ok += bool(good)
            print('%-52s %-24s %s' % (os.path.basename(path)[:52], backend, 'ok, %d frames' % len(ours) if good else
                  'FAIL: reference %d frames, ours %d, %d differ%s' % (len(refs), len(ours), len(bad),
                                                                        ', first %d' % bad[0] if bad else '')), flush=True)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
    print('%d of %d identical' % (ok, len(streams)))
    sys.exit(0 if ok == len(streams) else 1)

if __name__ == '__main__':
    main()
