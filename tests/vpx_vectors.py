# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Check our VP8, VP9 and AV1 decoders against the libvpx and libaom test
vectors (test tool).

The vectors (VECTOR.ivf, VECTOR.webm or VECTOR.mkv, each with VECTOR.md5
holding one MD5 per decoded frame, of its I420 planes) are those libvpx and
libaom test themselves with, from
https://storage.googleapis.com/downloads.webmproject.org/test_data/libvpx/
(names in libvpx's test/test_vectors.cc) and
https://storage.googleapis.com/aom-test-data/ (names in libaom's
test/test_vectors.cc; their monochrome MD5s count grey chroma, as gvg
writes it). For each one in FOLDER this runs
`gvg --compare VECTOR --yuv FILE` (VP9 on the GPU, or in software with
--software; VP8 in software) and compares every frame's MD5 with the
expected one. Software VP9 hands the player 4:2:0 (from 4:2:2, 4:4:0 and
4:4:4) and 10 bits (from 12), so those vectors can't match through it.
--no-simd decodes AV1 with the decoder's C functions instead of our SIMD;
--threads N passes on gvg's --threads (the software decoders' threads; by
default, one per logical processor). --gpu-dry-run takes AV1's GPU path
without a GPU (gvg --compare --gpu-dry-run): our DXVA parameters, tile
tables and reference slots, checked frame by frame against the software
decoder, whose pictures are then the ones compared; a vector with a
mismatch fails.

Usage: vpx_vectors.py FOLDER [--gvg build\\gvg.exe] [--only TEXT] [--software] [--no-simd] [--threads N]
                      [--gpu-dry-run]
"""
import hashlib, os, struct, subprocess, sys, tempfile


def frames(path):
    """The frames gvg --yuv wrote: width, height and bytes per sample, then I420."""
    data = open(path, 'rb').read()
    i = 0
    while i + 12 <= len(data):
        w, h, bps = struct.unpack_from('<3I', data, i)
        i += 12
        n = (w * h + 2 * ((w + 1) // 2) * ((h + 1) // 2)) * bps
        yield w, h, data[i:i + n]
        i += n


def main():
    args = sys.argv[1:]
    folder = args[0]
    gvg = args[args.index('--gvg') + 1] if '--gvg' in args else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), '..', 'build', 'gvg.exe')
    only = args[args.index('--only') + 1] if '--only' in args else ''
    software = ['--software'] if '--software' in args else []
    software += ['--no-simd'] if '--no-simd' in args else []
    software += ['--threads', args[args.index('--threads') + 1]] if '--threads' in args else []
    software += ['--gpu-dry-run'] if '--gpu-dry-run' in args else []
    fd, out = tempfile.mkstemp(suffix='.yuv')
    os.close(fd)
    passed = failed = 0
    for name in sorted(os.listdir(folder)):
        path = os.path.join(folder, name)
        if not name.endswith(('.ivf', '.webm', '.mkv')) or only not in name or not os.path.exists(path + '.md5'):
            continue
        expected = [line.split()[0] for line in open(path + '.md5') if line.strip()]
        if os.path.exists(out):
            os.remove(out)
        r = subprocess.run([gvg, '--compare', path, '--yuv', out, '--frames', '1000000'] + software,
                           capture_output=True, text=True, errors='replace')
        backend = next((l.split('test: ', 1)[1] for l in r.stderr.splitlines() if 'test: ' in l), 'no decoder')
        got = [(w, h, hashlib.md5(d).hexdigest()) for w, h, d in frames(out)] if os.path.exists(out) else []
        bad = [i for i, (e, g) in enumerate(zip(expected, got)) if e != g[2]]
        dry = [l.split('dry run: ', 1)[1] for l in r.stderr.splitlines() if 'dry run: ' in l]
        dry_bad = [l for l in dry if not l.endswith(' 0 mismatches') and 'pictures checked' not in l]
        if dry_bad:
            failed += 1
            result = 'FAIL: dry run: ' + dry_bad[0]
        elif not bad and len(got) == len(expected):
            passed += 1
            result = 'ok, %d frames' % len(got)
        else:
            failed += 1
            result = 'FAIL: %d of %d frames match' % (len(expected) - len(bad) - max(0, len(expected) - len(got)),
                                                     len(expected))
            if len(got) != len(expected):
                result += ', %d frames decoded' % len(got)
            if bad:
                w, h, _ = got[bad[0]]
                result += ', first difference at frame %d (%dx%d)' % (bad[0] + 1, w, h)
        print('%-52s %-22s %s' % (name, backend, result))
    os.remove(out)
    print('%d passed, %d failed' % (passed, failed))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
