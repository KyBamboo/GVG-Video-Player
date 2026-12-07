# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""HM, the HEVC reference decoder, beside ours: where gvg's frames first differ from HM's (test tool).

HM is the JCT-VC's own HEVC software (not part of GVG; HM-16.20 from Fraunhofer HHI,
https://vcgit.hhi.fraunhofer.de/jvet/HM/-/archive/HM-16.20/HM-16.20.zip). Unzip it into build\\hm\\src, then:

  hm_reference.py --build                 builds build\\hm\\TAppDecoder.exe (its decoder only) with g++ (on PATH),
                                          with RExt__HIGH_BIT_DEPTH_SUPPORT for the 16-bit range extension streams
  hm_reference.py STREAM [N]              decodes STREAM with HM and with `gvg --compare --yuv --software`, and lists
                                          per frame and plane how many samples differ and where, with the first N
                                          (default 5) values, or says the output is identical

The conformance streams' MD5s and picture hashes (tests\\hevc_conformance.py) say whether a picture is right; HM says
where it went wrong. It found the 4:2:2 chroma mode table's two wrong entries (11 and 14 map to 12 and 17) while the
range extensions were written.
"""
import glob, os, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
DECODER = os.path.join(ROOT, 'build', 'hm', 'TAppDecoder.exe')
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hevc_conformance as hc


def build():
    roots = [d for d in glob.glob(os.path.join(ROOT, 'build', 'hm', 'src', '*')) if os.path.isdir(os.path.join(d, 'source'))]
    if not roots:
        sys.exit('unzip HM into build\\hm\\src first')
    src = os.path.join(roots[0], 'source')
    dirs = ['Lib/TLibCommon', 'Lib/TLibDecoder', 'Lib/TLibVideoIO', 'Lib/libmd5', 'Lib/TAppCommon', 'App/TAppDecoder']
    files = [os.path.join(src, d, f) for d in dirs for f in os.listdir(os.path.join(src, d)) if f.endswith(('.cpp', '.c'))]
    obj = DECODER + '.obj'
    os.makedirs(obj, exist_ok=True)
    flags = ['-O2', '-std=c++11', '-w', '-DRExt__HIGH_BIT_DEPTH_SUPPORT=1', '-I', os.path.join(src, 'Lib'),
             '-I', os.path.join(src, 'App', 'TAppDecoder'), '-I', os.path.join(src, 'App')]

    def compile_one(f):
        o = os.path.join(obj, os.path.basename(f) + '.o')
        if os.path.exists(o) and os.path.getmtime(o) > os.path.getmtime(f):
            return o, 0, ''
        cmd = (['g++'] + flags if f.endswith('.cpp') else ['gcc', '-O2', '-w']) + ['-c', f, '-o', o]
        r = subprocess.run(cmd, capture_output=True, text=True)
        return o, r.returncode, r.stderr

    with ThreadPoolExecutor(os.cpu_count()) as ex:
        results = list(ex.map(compile_one, files))
    for o, rc, err in results:
        if rc:
            print(o, err[:2000])
    if any(rc for _, rc, _ in results):
        sys.exit(1)
    r = subprocess.run(['g++', '-O2', '-o', DECODER] + [o for o, _, _ in results] + ['-static'], capture_output=True,
                       text=True)
    print(r.stderr[:3000] or 'built ' + DECODER)
    sys.exit(r.returncode)


def compare(stream, show):
    fd, ref = tempfile.mkstemp(suffix='_hm.yuv')
    os.close(fd)
    fd, ours = tempfile.mkstemp(suffix='_gvg.yuv')
    os.close(fd)
    try:
        r = subprocess.run([DECODER, '-b', stream, '-o', ref, '-d', '0'], capture_output=True, text=True)
        if r.returncode:
            print('HM failed:', (r.stdout + r.stderr)[-500:])
        subprocess.run([os.path.join(ROOT, 'build', 'gvg.exe'), '--compare', stream, '--yuv', ours, '--frames', '1000000',
                        '--software'], capture_output=True)
        got = list(hc.frames(ours))
        data = open(ref, 'rb').read()
        print('ours %d frames, %d bytes; HM %d bytes' % (len(got), sum(len(d) for *_, d in got), len(data)))
        at, listed = 0, 0
        for k, (w, h, bps, sizes, frame) in enumerate(got):
            off = 0
            for name, (pw, ph) in zip(('Y', 'Cb', 'Cr'), sizes):
                n = pw * ph * bps
                a, b = frame[off:off + n], data[at + off:at + off + n]
                if a != b:
                    diffs = [j // bps for j in range(0, n, bps) if a[j:j + bps] != b[j:j + bps]]
                    xs, ys = [i % pw for i in diffs], [i // pw for i in diffs]
                    print('frame %d %s: %d samples differ, x %d..%d, y %d..%d'
                          % (k, name, len(diffs), min(xs), max(xs), min(ys), max(ys)))
                    for i in diffs[:show]:
                        va = int.from_bytes(a[i * bps:(i + 1) * bps], 'little')
                        vb = int.from_bytes(b[i * bps:(i + 1) * bps], 'little') if len(b) >= (i + 1) * bps else -1
                        print('   (%d, %d): ours %d, HM %d' % (i % pw, i // pw, va, vb))
                    listed += 1
                off += n
            at += len(frame)
            if listed >= 6:
                break
        if not listed:
            print('identical' if at == len(data) else 'identical as far as ours go')
    finally:
        os.remove(ref)
        os.remove(ours)


if __name__ == '__main__':
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    if sys.argv[1] == '--build':
        build()
    compare(sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 5)
