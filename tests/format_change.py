# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Picture size and format changes mid-stream (test tool).

Concatenates conformance streams that each start with an IDR picture into one raw stream, so that it changes
size, bit depth, chroma format or interlacing at every joint, and checks that `gvg --compare STREAM --yuv` gives
frame for frame what it gives for each part on its own (those parts pass their conformance checks:
h264_conformance.py and hevc_conformance.py). The joined streams are written to OUT.

  format_change.py OUT [--jvt build\\jvt\\streams] [--hevc build\\hevc]

Runs: H.264 on the GPU (parts the GPU decodes) and in software (those and 4:2:2, 10-bit ones); H.264 with the
GPU allowed, starting with a 4:2:2 part, so that decoding moves between software and the GPU at the joints
(GPU and software agree bit for bit, so each part decoded on its own, on the decoder its format gets, is the
reference); HEVC in software.
"""
import hashlib, os, subprocess, sys, tempfile

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hevc_conformance as hc

H264_GPU = ['BA1_Sony_D', 'CAMA1_Sony_C', 'CVPA1_TOSHIBA_B', 'FRExt1_Panasonic_D', 'CABA1_SVA_B', 'CAPAMA3_Sand_F']
H264_SW = H264_GPU[:3] + ['Hi422FR1_SONY_A', 'PPH10I1_Panasonic_A', 'FRExt1_Panasonic_D', 'Hi422FR13_SONY_A',
                          'CABA1_SVA_B']
# Decoding moves between the GPU and software: parts the GPU can't decode (4:2:2, 10-bit) among ones it can.
H264_MIXED = ['Hi422FR1_SONY_A', 'CVPA1_TOSHIBA_B', 'PPH10I1_Panasonic_A', 'FRExt1_Panasonic_D', 'Hi422FR13_SONY_A',
              'CABA1_SVA_B', 'BA1_Sony_D']
HEVC_SW = ['v1/WP_A_Toshiba_3', 'rext/GENERAL_10b_422_RExt_Sony_1', 'rext/GENERAL_8b_400_RExt_Sony_1',
           'v1/WP_A_MAIN10_Toshiba_3', 'rext/GENERAL_16b_444_RExt_Sony_2', 'rext/IPCM_A_RExt_NEC_2',
           'v1/CONFWIN_A_Sony_1', 'rext/GENERAL_12b_420_RExt_Sony_1']
STREAM_EXT = ('.bit', '.bin', '.264', '.jsv', '.avc', '.26l', '.jvt', '.h264', '.jvt')


def stream_in(folder):
    found = sorted(os.path.join(r, f) for r, _, fs in os.walk(folder) for f in fs if f.lower().endswith(STREAM_EXT))
    if not found:
        sys.exit('no stream in ' + folder)
    return found[0]


def decode(gvg, stream, options):
    fd, out = tempfile.mkstemp(suffix='.yuv')
    os.close(fd)
    try:
        r = subprocess.run([gvg, '--compare', stream, '--yuv', out, '--frames', '1000000'] + options,
                           capture_output=True, text=True, errors='replace')
        frames = [hashlib.md5(d).hexdigest() + ' %dx%d %d' % (w, h, bps) for w, h, bps, _, d in hc.frames(out)]
        backend = next((l.split('test: ', 1)[1] for l in r.stderr.splitlines() if 'test: ' in l), 'no decoder')
        changes = sum('changes the picture format' in l for l in r.stderr.splitlines())
        moves = sum('decoded on the GPU' in l or 'decoded in software' in l for l in r.stderr.splitlines())
        return frames, backend + (' (%d moves)' % moves if moves else ''), changes
    finally:
        os.remove(out)


def run(gvg, name, parts, out, options, ext):
    joined = os.path.join(out, name + ext)
    with open(joined, 'wb') as f:
        for p in parts:
            f.write(open(p, 'rb').read())
    expected = []
    for p in parts:
        frames, backend, _ = decode(gvg, p, options)
        expected += frames
    got, backend, changes = decode(gvg, joined, options)
    sizes = []
    for g in got:
        if not sizes or sizes[-1] != g.split(' ', 1)[1]:
            sizes.append(g.split(' ', 1)[1])
    ok = got == expected
    print('%-12s %-24s %s: %d frames of %d, %d format changes; %s' % (
        name, backend, 'ok' if ok else 'FAIL', len(got), len(expected), changes, ' -> '.join(sizes)))
    if not ok:
        k = next((i for i in range(min(len(got), len(expected))) if got[i] != expected[i]), min(len(got), len(expected)))
        print('   first difference at frame %d: %s, expected %s' % (
            k, got[k] if k < len(got) else 'none', expected[k] if k < len(expected) else 'none'))
    return ok


def main():
    args = sys.argv[1:]
    out = args[0]
    jvt = args[args.index('--jvt') + 1] if '--jvt' in args else os.path.join(ROOT, 'build', 'jvt', 'streams')
    hevc = args[args.index('--hevc') + 1] if '--hevc' in args else os.path.join(ROOT, 'build', 'hevc')
    gvg = os.path.join(ROOT, 'build', 'gvg.exe')
    os.makedirs(out, exist_ok=True)
    good = run(gvg, 'h264_gpu', [stream_in(os.path.join(jvt, n)) for n in H264_GPU], out, [], '.264')
    good &= run(gvg, 'h264_sw', [stream_in(os.path.join(jvt, n)) for n in H264_SW], out, ['--software'], '.264')
    good &= run(gvg, 'h264_mixed', [stream_in(os.path.join(jvt, n)) for n in H264_MIXED], out, [], '.264')
    good &= run(gvg, 'hevc_sw', [stream_in(os.path.join(hevc, n)) for n in HEVC_SW], out, ['--software'], '.bit')
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
