# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Two builds of gvg.exe (say GCC's build\\gvg.exe and Visual Studio's build\\msvc\\x64\\Release\\gvg.exe) on the
same files: every output byte for byte the same. The local collections in build\\ (whichever are there):

- video, the software decoders' frames (gvg --compare FILE --yuv OUT --software --frames N): AV1 (libaom's vectors,
  dav1d's test data), HEVC and H.264 conformance, and build\\testmedia's and the other folders' clips (VP8, VP9,
  MPEG-2, MPEG-4 Part 2, VC-1, WMV, Motion JPEG...), the real DV files (DVCPRO50 and DVCPRO HD among them), the MXF
  samples, MPEG-2's 4:2:2 profile (conformance streams, D-10 and IMX files), VC-3 (conformance streams, real
  files) and ProRes (real files, and tests\prores_check.py's made-up ones);
- audio, the decoders' samples (gvg --compare FILE --audio --dump PREFIX): the test media's FLAC, AAC, WMA, MP3...,
  the real DV files' sound, the MXF samples' first tracks;
- pictures as decoded (gvg --decode IN OUT), as colour-managed (--colour) and in wide colour (--wide 4): the PNG,
  JPEG, GIF, WebP, HEIF, BMP, TIFF, ICC and gain-map suites.

Usage: compare_builds.py [EXE_A [EXE_B]] [--per N] [--only TEXT]
  --per N      N files from each collection (default 40; 0 for all)
  --only TEXT  only the collections whose names have TEXT in them ("AV1", "audio", "colour"...)
"""
import glob, hashlib, os, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
B = os.path.join(ROOT, 'build')


def pick(patterns, n):
    files = sorted(set(f for p in patterns for f in glob.glob(os.path.join(B, p), recursive=True) if os.path.isfile(f)))
    if n and len(files) > n:  # (spread through the list, not just its start)
        step = len(files) / n
        files = [files[int(i * step)] for i in range(n)]
    return files


def run(exe, args, out_files):
    for f in out_files:
        if os.path.exists(f):
            os.remove(f)
    try:
        r = subprocess.run([exe] + args, capture_output=True, timeout=300)
        code = r.returncode
    except subprocess.TimeoutExpired:
        code = 'timeout'
    h = hashlib.sha256()
    found = False
    for f in out_files:
        if os.path.exists(f):
            found = True
            with open(f, 'rb') as fh:
                for chunk in iter(lambda: fh.read(1 << 20), b''):
                    h.update(chunk)
    return code, (h.hexdigest() if found else None)


def job(task):
    kind, path, extra, a, b, tmp = task
    rel = os.path.relpath(path, B)
    res = []
    for k, exe in enumerate((a, b)):
        d = os.path.join(tmp, '%d_%d' % (k, abs(hash((kind, path, tuple(extra)))) % 10 ** 12))
        if kind == 'video':
            outs = [d + '.yuv']
            args = ['--compare', path, '--yuv', outs[0], '--software', '--frames', '12']
        elif kind == 'audio':
            outs = [d + '.ours.f32']
            args = ['--compare', path, '--audio', '--frames', '3', '--dump', d]
        else:
            outs = [d + '.bin']
            args = ['--decode', path, outs[0]] + extra
        res.append(run(exe, args, outs))
        for f in outs:
            if os.path.exists(f):
                os.remove(f)
    (ca, ha), (cb, hb) = res
    if ha is None and hb is None:
        verdict = 'both refuse'
    elif ha == hb:
        verdict = 'same'
    else:
        verdict = 'DIFFERENT' if ha and hb else 'only one decodes'
    return kind, rel + (' ' + ' '.join(extra) if extra else ''), verdict


def main():
    args = sys.argv[1:]
    per = 40
    if '--per' in args:
        i = args.index('--per')
        per = int(args[i + 1])
        del args[i:i + 2]
    only = None
    if '--only' in args:
        i = args.index('--only')
        only = args[i + 1].lower()
        del args[i:i + 2]
    a = args[0] if len(args) > 0 else os.path.join(B, 'gvg.exe')
    b = args[1] if len(args) > 1 else os.path.join(B, 'msvc', 'x64', 'Release', 'gvg.exe')
    for e in (a, b):
        if not os.path.exists(e):
            sys.exit('no %s' % e)
    video_ext = ['*.ivf', '*.obu', '*.mp4', '*.mkv', '*.webm', '*.wmv', '*.asf', '*.avi', '*.mpg', '*.m2ts', '*.ts',
                 '*.flv', '*.mov', '*.vc1', '*.rcv']
    sets = [
        ('video', 'AV1, libaom vectors', ['aomvec/**/*.ivf', 'aomvec/**/*.obu', 'aomvec/**/*.mkv', 'aomvec/**/*.webm'], []),
        ('video', 'AV1, dav1d test data', ['dav1d_data/**/*.ivf', 'dav1d_data/**/*.obu'], []),
        ('video', 'HEVC conformance', ['hevc/**/*.bit', 'hevc/**/*.bin', 'hevc/**/*.hevc', 'hevc/**/*.265'], []),
        ('video', 'H.264 conformance', ['jvt/**/*.264', 'jvt/**/*.jsv', 'jvt/**/*.avc', 'jvt/**/*.26l', 'jvt/**/*.h264',
                                        'jvt/**/*.jvt'], []),
        ('video', 'other clips', ['testmedia/' + e for e in video_ext] + ['vc1_containers/**/' + e for e in video_ext] +
         ['wmv8files/**/' + e for e in video_ext] + ['flv/**/*.flv', 'mjpeg/**/*.avi', 'mjpeg/**/*.mkv', 'mjpeg/**/*.mov'] +
         ['theora/**/*.ogv', 'testmedia/theora/*.ogv', 'testmedia/oggchain/*.ogv'] +
         ['testmedia/h263/' + e for e in ('*.3gp', '*.mp4', '*.avi', '*.mkv', '*.flv')] +
         ['testmedia/mp43/*.avi', 'testmedia/mp43/*.mkv', 'testmedia/mp42/*.avi', 'testmedia/mp42/*.mkv'] +
         ['samples/msmpeg4/*.avi', 'samples/msmpeg4/*.asf', 'samples/msmpeg4/*.wmv'] +
         ['testmedia/dv/' + e for e in ('*.dv', '*.avi', '*.mov', '*.mkv')], []),
        ('video', 'DV samples', ['samples/dv/' + e for e in ('*.dv', '*.dif', '*.avi', '*.mov', '*.mkv')], []),
        ('video', 'MXF samples', ['samples/mxf/*.mxf', 'samples/dv/**/*.mxf'], []),
        ('video', 'MPEG-2 4:2:2 and D-10', ['samples/d10/*', 'samples/mpeg2_422/streams/*'], []),
        ('video', 'VC-3', ['samples/vc3/*', 'samples/vc3conf/**/*.cmp'], []),
        ('video', 'ProRes', ['samples/prores/*.mov', 'samples/prores/*.mxf', 'samples/prores/*.mkv',
                             'prores_tests/*.mov', 'prores_tests/*.mkv', 'prores_tests/*.avi'], []),
        ('audio', 'audio',['testmedia/*.flac', 'testmedia/*.m4a', 'testmedia/*.wma', 'testmedia/*.mp3', 'testmedia/*.ogg',
                            'testmedia/*.opus', 'testmedia/*.ac3', 'testmedia/*.mka', 'testmedia/**/*.flac',
                            'testmedia/**/*.ogg', 'testmedia/**/*.opus', 'testmedia/**/*.mp3', 'wmaprobe/**/*.wma'], []),
        ('audio', 'DV sound', ['samples/dv/' + e for e in ('*.dv', '*.dif', '*.avi', '*.mov')], []),
        ('audio', 'MXF sound', ['samples/mxf/*.mxf', 'samples/dv/**/*.mxf', 'samples/d10/*.mxf'], []),
        ('picture', 'PNG', ['pngcheck/**/*.png'], []),
        ('picture', 'JPEG', ['jpegcheck/**/*.jpg'], []),
        ('picture', 'GIF', ['gifcheck/**/*.gif'], []),
        ('picture', 'WebP', ['webpcheck/**/*.webp'], []),
        ('picture', 'HEIF', ['heifcheck/**/*.heic', 'heifcheck/**/*.avif'], []),
        ('picture', 'BMP, ICO', ['bmpcheck/**/*.bmp', 'bmpcheck/**/*.ico'], []),
        ('picture', 'TIFF', ['tiffcheck/**/*.tif'], []),
        ('picture', 'netpbm, QOI, TGA, HDR, DDS, PSD, EXR, SVG',
         ['morepics/*.' + e for e in ('ppm', 'pgm', 'pbm', 'pam', 'qoi', 'tga', 'hdr', 'dds', 'psd', 'psb', 'exr', 'svg',
                                      'svgz')], []),
        ('picture', 'colour managed', ['icccheck/pictures/*.' + e for e in ('png', 'jpg', 'webp')], ['--colour']),
        ('picture', 'wide colour', ['icccheck/pictures/*.' + e for e in ('png', 'jpg', 'webp')] + ['gainmapcheck/*.jpg'],
         ['--wide', '4']),
    ]
    if only:
        sets = [s for s in sets if only in s[1].lower()]
    tmp = tempfile.mkdtemp(prefix='gvgcmp')
    tasks, names = [], []
    for kind, name, pats, extra in sets:
        files = pick(pats, per)
        names.append((name, len(files)))
        tasks += [(kind, f, extra, a, b, tmp) for f in files]
    print('%s\n  against %s\n%d runs each' % (a, b, len(tasks)))
    with ThreadPoolExecutor(max_workers=max(2, (os.cpu_count() or 4) // 2)) as ex:
        results = list(ex.map(job, tasks))
    bad = 0
    k = 0
    for name, n in names:
        part = results[k:k + n]
        k += n
        same = sum(1 for r in part if r[2] == 'same')
        both = sum(1 for r in part if r[2] == 'both refuse')
        odd = [r for r in part if r[2] not in ('same', 'both refuse')]
        bad += len(odd)
        print('%-22s %4d files: %4d the same%s%s' % (name, n, same, ', %d refused by both' % both if both else '',
                                                    ', %d NOT' % len(odd) if odd else ''))
        for r in odd[:8]:
            print('    %s: %s' % (r[1], r[2]))
    print('%d differ' % bad)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
