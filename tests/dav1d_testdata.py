# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Check our AV1 decoder against dav1d's own test data (test tool).

FOLDER is a folder of dav1d's test data repository
(https://code.videolan.org/videolan/dav1d-test-data), such as 8-bit/data: its
streams and the meson.build that lists each with the MD5 dav1d's tests expect
(`dav1d -i STREAM --verify MD5 --threads 1`: one MD5 over every output
picture's planes, row by row at the picture's size, luma alone for
monochrome; film grain not applied; every spatial layer of a scalable stream).
For each one this runs `gvg --compare STREAM --yuv FILE --no-grain
--all-layers` and compares the MD5 of what it wrote: the pictures the player
gets (4:2:0), or for 4:2:2 and 4:4:4 the decoder's own planes, which --yuv
writes in their place. With
--gpu-dry-run, AV1's GPU path without a GPU (our DXVA parameters and
reference slots checked against the software decoder) and the features the
stream uses (super-resolution, scaled references, ...) from its log line;
that path shows a scalable stream's top layer only, so those can't match.

Usage: dav1d_testdata.py FOLDER [--gvg build\\gvg.exe] [--only TEXT] [--software] [--no-simd] [--threads N]
                         [--gpu-dry-run]
"""
import hashlib, os, re, struct, subprocess, sys, tempfile


def frames(path):
    """The frames gvg --yuv wrote: width, height, then bytes per sample with the layout above them (0: I420
    as the player has it; 2 and 3: the decoder's own 4:2:2 or 4:4:4 planes; 4: luma alone), then the planes."""
    data = open(path, 'rb').read()
    i = 0
    while i + 12 <= len(data):
        w, h, word = struct.unpack_from('<3I', data, i)
        bps, layout = word & 0xffff, word >> 16
        i += 12
        chroma = {0: 2 * ((w + 1) // 2) * ((h + 1) // 2), 2: 2 * ((w + 1) // 2) * h, 3: 2 * w * h, 4: 0}[layout]
        n = (w * h + chroma) * bps
        yield w, h, bps, layout, data[i:i + n]
        i += n


def main():
    args = sys.argv[1:]
    folder = args[0]
    gvg = args[args.index('--gvg') + 1] if '--gvg' in args else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), '..', 'build', 'gvg.exe')
    only = args[args.index('--only') + 1] if '--only' in args else ''
    dry = '--gpu-dry-run' in args
    extra = ['--no-grain'] + (['--gpu-dry-run'] if dry else ['--all-layers'])
    extra += ['--software'] if '--software' in args else []
    extra += ['--no-simd'] if '--no-simd' in args else []
    extra += ['--threads', args[args.index('--threads') + 1]] if '--threads' in args else []
    tests = re.findall(r"\['(\w+)',\s*files\('([^']+)'\),\s*'([0-9a-f]{32})'\]",
                       open(os.path.join(folder, 'meson.build')).read())
    fd, out = tempfile.mkstemp(suffix='.yuv')
    os.close(fd)
    passed = failed = other = 0
    for name, file, expected in tests:
        path = os.path.join(folder, file)
        if only not in name or not os.path.exists(path):
            continue
        if os.path.exists(out):
            os.remove(out)
        r = subprocess.run([gvg, '--compare', path, '--yuv', out, '--frames', '1000000'] + extra,
                           capture_output=True, text=True, errors='replace')
        log = r.stderr
        backend = next((l.split('test: ', 1)[1] for l in log.splitlines() if 'test: ' in l), 'no decoder')
        m = re.search(r'(\d+)-bit (4:\d:\d)', log)
        layout = m.group(2) if m else '?'
        md5 = hashlib.md5()
        n = own = 0
        for w, h, bps, planes, d in (frames(out) if os.path.exists(out) else []):
            md5.update(d[:w * h * bps] if layout == '4:0:0' and not planes else d)
            n += 1
            own += planes in (2, 3)
        uses = []
        m = re.search(r'superres (\d+), scaled references (\d+), intra block copy (\d+), film grain (\d+)', log)
        if m:
            for label, v in zip(('superres', 'scaled refs', 'intrabc', 'grain'), m.groups()):
                if v != '0':
                    uses.append('%s %s' % (label, v))
        dry_bad = [l.split('dry run: ', 1)[1] for l in log.splitlines()
                   if 'dry run: ' in l and not l.endswith(' 0 mismatches') and 'pictures checked' not in l]
        if dry_bad:
            failed += 1
            result = 'FAIL: dry run: ' + dry_bad[0]
        elif layout in ('4:2:2', '4:4:4') and own < n:
            other += 1
            result = 'not compared (%s, only %d of %d frames with their own planes), %d frames' % (layout, own, n, n)
        elif md5.hexdigest() == expected:
            passed += 1
            result = 'ok, %d frames' % n
        else:
            failed += 1
            result = 'FAIL: MD5 differs, %d frames (%s)' % (n, layout)
        if uses:
            result += '; ' + ', '.join(uses)
        print('%-10s %-24s %s' % (name, backend, result), flush=True)
    os.remove(out)
    print('%d passed, %d failed, %d not compared' % (passed, failed, other))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
