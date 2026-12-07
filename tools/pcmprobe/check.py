# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our PCM readers against what the files hold, and against Windows where it reads them.

Writes each layout with pcmlib (into DIR, which is kept for a look), decodes it
with `gvg --compare --audio FILE --dump` and compares every sample with what
the generator put in. Where Media Foundation opens the file too, that output is
compared as well (after any shift in time, which is printed).
Usage: check.py DIR [name-part ...]
"""
import os, re, struct, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import pcmlib as L

GVG = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'build', 'gvg.exe')
R = 48000
SECONDS = 2
CASES = []


def case(name):
    def add(f):
        CASES.append((name, f))
        return f
    return add


def sig(ch=2, rate=R, seconds=SECONDS, seed=1):
    return L.signal(int(rate * seconds), ch, seed)


def ints(path, s, bits, bytes_=None, **k):
    """WAV of integers, left-justified in containers of `bytes_`."""
    bytes_ = bytes_ or (bits + 7) // 8
    v, want = L.reduce(s, bits)
    return L.pack_int(v, bytes_, bits=bits, unsigned=bytes_ == 1, **k), want


def wav_int(bits, bytes_=None, ch=2, rate=R, ext=False, valid=None, mask=0):
    def f(path):
        s = sig(ch, rate)
        d, want = ints(path, s, bits, bytes_)
        b = bytes_ or (bits + 7) // 8
        L.wav(path, L.fmt_chunk(1, ch, rate, bits, ch * b, ext, valid, mask), d)
        return want
    return f


for bits, b in ((8, 1), (16, 2), (24, 3), (32, 4), (12, 2), (20, 3), (24, 4)):
    CASES.append(('wav-int%d-in%d' % (bits, b * 8) + '.wav', wav_int(bits, b)))
CASES.append(('wav-mono.wav', wav_int(16, 2, 1, 44100)))
CASES.append(('wav-6ch.wav', wav_int(16, 2, 6, R)))
CASES.append(('wav-8ch-24.wav', wav_int(24, 3, 8, 96000)))
CASES.append(('wav-ext24.wav', wav_int(24, 3, 2, R, True, 24, 3)))
CASES.append(('wav-ext6ch.wav', wav_int(24, 3, 6, R, True, 24, 0x3f)))
CASES.append(('wav-ext20-in24.wav', wav_int(20, 3, 2, R, True, 20, 3)))
CASES.append(('wav-8k.wav', wav_int(16, 2, 1, 8000)))
CASES.append(('wav-192k.wav', wav_int(24, 3, 2, 192000)))


@case('wav-f32.wav')
def _(path):
    s = sig()
    want = (s / 2147483648.0).astype(np.float32)
    L.wav(path, L.fmt_chunk(3, 2, R, 32, 8), want.astype('<f4').tobytes())
    return want


@case('wav-extf32.wav')
def _(path):
    s = sig(6)
    want = (s / 2147483648.0).astype(np.float32)
    L.wav(path, L.fmt_chunk(3, 6, R, 32, 24, True, 32, 0x3f), want.astype('<f4').tobytes())
    return want


@case('wav-f64.wav')
def _(path):
    s = sig()
    d = s / 2147483648.0
    L.wav(path, L.fmt_chunk(3, 2, R, 64, 16), d.astype('<f8').tobytes())
    return d.astype(np.float32)


@case('wav-nan.wav')
def _(path):  # stored NaNs and infinities come out as silence; beyond full scale stays
    x = (sig() / 2147483648.0).astype(np.float32)
    x[100, 0], x[101, 1], x[102, 0] = np.nan, np.inf, 3.5
    L.wav(path, L.fmt_chunk(3, 2, R, 32, 8), x.astype('<f4').tobytes())
    x[100, 0], x[101, 1] = 0, 0
    return x


@case('wav-alaw.wav')
def _(path):
    c, want = L.g711(sig(), 'a')
    L.wav(path, L.fmt_chunk(6, 2, R, 8, 2), c)
    return want


@case('wav-mulaw.wav')
def _(path):
    c, want = L.g711(sig(1, 8000), 'u')
    L.wav(path, L.fmt_chunk(7, 1, 8000, 8, 1), c)
    return want


@case('wav-order.wav')
def _(path):  # a chunk with an odd size before the data, one after, and the format after the data
    s = sig()
    d, want = ints(path, s, 16)
    body = b'WAVE' + L.chunk(b'LIST', b'INFOabc') + L.chunk(b'data', d) + L.chunk(b'fmt ', L.fmt_chunk(1, 2, R, 16, 4))
    with open(path, 'wb') as f:
        f.write(b'RIFF' + struct.pack('<I', len(body)) + body)
    return want


@case('wav-nopad.wav')
def _(path):  # an odd chunk without its padding byte
    s = sig()
    d, want = ints(path, s, 16)
    body = b'WAVE' + L.chunk(b'fmt ', L.fmt_chunk(1, 2, R, 16, 4)) + b'LIST' + struct.pack('<I', 7) + b'INFOabc' + L.chunk(b'data', d)
    with open(path, 'wb') as f:
        f.write(b'RIFF' + struct.pack('<I', len(body)) + body)
    return want


@case('wav-stream0.wav')
def _(path):  # a writer that never went back: sizes of 0
    s = sig()
    d, want = ints(path, s, 16)
    L.wav(path, L.fmt_chunk(1, 2, R, 16, 4), d, riff_size=0, data_size=0)
    return want


@case('wav-streamff.wav')
def _(path):  # or all ones
    s = sig()
    d, want = ints(path, s, 16)
    L.wav(path, L.fmt_chunk(1, 2, R, 16, 4), d, riff_size=0xffffffff, data_size=0xffffffff)
    return want


@case('wav-cut.wav')
def _(path):  # the file ends before its data does, in the middle of a frame
    s = sig()
    d, want = ints(path, s, 16)
    L.wav(path, L.fmt_chunk(1, 2, R, 16, 4), d[:-5002], data_size=len(d))
    return want[:(len(d) - 5002) // 4]


@case('wav-alaw8k.wav')
def _(path):
    c, want = L.g711(sig(1, 8000), 'a')
    L.wav(path, L.fmt_chunk(6, 1, 8000, 8, 1), c)
    return want


@case('riffx.wav')
def _(path):
    s = sig()
    v, want = L.reduce(s, 16)
    L.wav(path, L.fmt_chunk(1, 2, R, 16, 4, big=True), L.pack_int(v, 2, big=True), big=True)
    return want


@case('rf64.wav')
def _(path):
    s = sig()
    d, want = ints(path, s, 24)
    L.rf64(path, L.fmt_chunk(1, 2, R, 24, 6), d)
    return want


@case('bw64.wav')
def _(path):
    s = sig()
    d, want = ints(path, s, 16)
    L.rf64(path, L.fmt_chunk(1, 2, R, 16, 4), d, b'BW64')
    return want


@case('s.w64')
def _(path):
    s = sig()
    d, want = ints(path, s, 16)
    L.w64(path, L.fmt_chunk(1, 2, R, 16, 4), d)
    return want


def aiff_int(bits, kind=None, big=True, name=b''):
    def f(path):
        s = sig()
        b = (bits + 7) // 8
        v, want = L.reduce(s, bits)
        L.aiff(path, 2, R, bits, L.pack_int(v, b, big=big, bits=bits), s.shape[0], kind, name)
        return want
    return f


CASES.append(('i16.aiff', aiff_int(16)))
CASES.append(('i8.aiff', aiff_int(8)))
CASES.append(('i24.aiff', aiff_int(24)))
CASES.append(('i12.aiff', aiff_int(12)))
CASES.append(('none.aifc', aiff_int(16, b'NONE', True, b'not compressed')))
CASES.append(('sowt.aifc', aiff_int(16, b'sowt', False)))


@case('fl32.aifc')
def _(path):
    want = (sig() / 2147483648.0).astype(np.float32)
    L.aiff(path, 2, R, 32, want.astype('>f4').tobytes(), want.shape[0], b'fl32')
    return want


@case('s16.au')
def _(path):
    v, want = L.reduce(sig(), 16)
    L.au(path, 3, 2, R, L.pack_int(v, 2, big=True))
    return want


@case('s8.au')
def _(path):
    v, want = L.reduce(sig(), 8)
    L.au(path, 2, 2, R, L.pack_int(v, 1, big=True))
    return want


@case('mulaw.au')
def _(path):
    c, want = L.g711(sig(1, 8000), 'u')
    L.au(path, 1, 1, 8000, c, size=0xffffffff)
    return want


@case('alaw.au')
def _(path):
    c, want = L.g711(sig(1, 8000), 'a')
    L.au(path, 27, 1, 8000, c)
    return want


@case('f64.au')
def _(path):
    d = sig() / 2147483648.0
    L.au(path, 7, 2, R, d.astype('>f8').tobytes())
    return d.astype(np.float32)


# ---------------------------------------------------------------- tracks
def mka_int(codec, bits, big=False, unsigned=False):
    def f(path):
        s = sig()
        v, want = L.reduce(s, bits)
        b = (bits + 7) // 8
        L.mka(path, codec, L.pack_int(v, b, big=big, unsigned=unsigned, bits=bits), 2, R, bits, 2 * b)
        return want
    return f


CASES.append(('lit16.mka', mka_int(b'A_PCM/INT/LIT', 16)))
CASES.append(('lit24.mka', mka_int(b'A_PCM/INT/LIT', 24)))
CASES.append(('lit8.mka', mka_int(b'A_PCM/INT/LIT', 8, unsigned=True)))
CASES.append(('big16.mka', mka_int(b'A_PCM/INT/BIG', 16, big=True)))
CASES.append(('big8.mka', mka_int(b'A_PCM/INT/BIG', 8, big=True)))


@case('flt32.mka')
def _(path):
    want = (sig() / 2147483648.0).astype(np.float32)
    L.mka(path, b'A_PCM/FLOAT/IEEE', want.astype('<f4').tobytes(), 2, R, 32, 8)
    return want


@case('acm.mka')
def _(path):
    v, want = L.reduce(sig(), 16)
    L.mka(path, b'A_MS/ACM', L.pack_int(v, 2), 2, R, 16, 4, priv=L.fmt_chunk(1, 2, R, 16, 4) + b'\0\0')
    return want


def mov_int(fourcc, bits, big, version=0, stsz_one=True, qt=True, extra=b'', flags=0, ch=2, frames=None):
    def f(path):
        s = sig(ch)
        v, want = L.reduce(s, bits)
        b = (bits + 7) // 8
        L.mov(path, fourcc, L.pack_int(v, b, big=big, bits=bits), ch, R, ch * b, bits, version, extra, qt,
              stsz_one=stsz_one, flags=flags)
        return want
    return f


CASES.append(('sowt.mov', mov_int(b'sowt', 16, False)))
CASES.append(('twos.mov', mov_int(b'twos', 16, True)))
CASES.append(('twos8.mov', mov_int(b'twos', 8, True)))
CASES.append(('in24.mov', mov_int(b'in24', 24, True, 1)))
CASES.append(('in24le.mov', mov_int(b'in24', 24, False, 1, extra=L.box(b'wave', L.box(b'frma', b'in24'), L.box(b'enda', b'\0\1')))))
CASES.append(('in32.mov', mov_int(b'in32', 32, True, 1)))
CASES.append(('lpcm16.mov', mov_int(b'lpcm', 16, False, 2, False, flags=4 | 8)))
CASES.append(('lpcm24be.mov', mov_int(b'lpcm', 24, True, 2, False, flags=2 | 4 | 8)))
CASES.append(('sowt.mp4', mov_int(b'sowt', 16, False, 0, False, False)))
CASES.append(('ipcm16.mp4', mov_int(b'ipcm', 16, False, 0, False, False, L.full(b'pcmC', 0, 0, bytes([1, 16])))))
CASES.append(('ipcm24be.mp4', mov_int(b'ipcm', 24, True, 0, False, False, L.full(b'pcmC', 0, 0, bytes([0, 24])))))
CASES.append(('sowt6.mov', mov_int(b'sowt', 16, False, ch=6)))


@case('fl32.mov')
def _(path):
    want = (sig() / 2147483648.0).astype(np.float32)
    L.mov(path, b'fl32', want.astype('>f4').tobytes(), 2, R, 8, 32, 1, stsz_one=True)
    return want


@case('fpcm64.mp4')
def _(path):
    d = sig() / 2147483648.0
    L.mov(path, b'fpcm', d.astype('<f8').tobytes(), 2, R, 16, 64, 0, L.full(b'pcmC', 0, 0, bytes([1, 64])), False, stsz_one=False)
    return d.astype(np.float32)


@case('ulaw.mov')
def _(path):
    c, want = L.g711(sig(), 'u')
    L.mov(path, b'ulaw', c, 2, R, 2, 16, 0, stsz_one=True)
    return want


@case('i16.wma')
def _(path):
    v, want = L.reduce(sig(), 16)
    L.asf(path, L.fmt_chunk(1, 2, R, 16, 4) + b'\0\0', L.pack_int(v, 2), 4, R)
    return want


@case('i24.asf')
def _(path):
    v, want = L.reduce(sig(), 24)
    L.asf(path, L.fmt_chunk(1, 2, R, 24, 6) + b'\0\0', L.pack_int(v, 3), 6, R)
    return want


# ---------------------------------------------------------------- MPEG
def dvd(bits, ch=2, rate=R, sub=0xa0, **k):
    def f(path):
        return L.dvd_lpcm_ps(path, sig(ch, rate), rate, bits, sub, **k)
    return f


CASES.append(('dvd16.vob', dvd(16)))
CASES.append(('dvd20.vob', dvd(20)))
CASES.append(('dvd24.vob', dvd(24)))
CASES.append(('dvd16-96k.vob', dvd(16, 2, 96000)))
CASES.append(('dvd24-96k.vob', dvd(24, 2, 96000)))
CASES.append(('dvd16-mono.vob', dvd(16, 1)))
CASES.append(('dvd20-6ch.vob', dvd(20, 6)))
CASES.append(('dvd24-8ch.vob', dvd(24, 8)))
CASES.append(('dvd16-sub.vob', dvd(16, sub=0xa3, other=True)))
CASES.append(('dvd16-44k.vob', dvd(16, 2, 44100)))


def bd(bits, code, rate=R):
    def f(path):
        return L.bd_lpcm_ts(path, sig(L.BD_LAYOUTS[code][0], rate), rate, bits, code)
    return f


CASES.append(('bd16.m2ts', bd(16, 3)))
CASES.append(('bd20.m2ts', bd(20, 3)))
CASES.append(('bd24.m2ts', bd(24, 3)))
CASES.append(('bd16-96k.m2ts', bd(16, 3, 96000)))
CASES.append(('bd24-192k.m2ts', bd(24, 3, 192000)))
for code in (1, 4, 5, 6, 7, 8, 9, 10, 11):
    CASES.append(('bd16-c%d.m2ts' % code, bd(16, code)))
CASES.append(('bd24-c9.m2ts', bd(24, 9)))
CASES.append(('bd24-c11.m2ts', bd(24, 11)))


# Long enough that seeking has to find its place in the file.
def long_case(name, make, seek=40):
    def f(path):
        return make(path, 60)
    CASES.append((name, f))
    SEEKS[name] = seek


SEEKS = {}
long_case('long-i16.wav', lambda p, s: (lambda v, w: (L.wav(p, L.fmt_chunk(1, 2, R, 16, 4), L.pack_int(v, 2)), w)[1])(*L.reduce(sig(seconds=s), 16)))
long_case('long-i16.mov', lambda p, s: (lambda v, w: (L.mov(p, b'sowt', L.pack_int(v, 2), 2, R, 4, 16, stsz_one=True), w)[1])(*L.reduce(sig(seconds=s), 16)))
long_case('long-i16.mka', lambda p, s: (lambda v, w: (L.mka(p, b'A_PCM/INT/LIT', L.pack_int(v, 2), 2, R, 16, 4), w)[1])(*L.reduce(sig(seconds=s), 16)))
long_case('long-i16.asf', lambda p, s: (lambda v, w: (L.asf(p, L.fmt_chunk(1, 2, R, 16, 4) + b'\0\0', L.pack_int(v, 2), 4, R), w)[1])(*L.reduce(sig(seconds=s), 16)))
long_case('long-dvd20.vob', lambda p, s: L.dvd_lpcm_ps(p, sig(seconds=s), R, 20))
long_case('long-bd24.m2ts', lambda p, s: L.bd_lpcm_ts(p, sig(seconds=s), R, 24, 3))


def damage(name, make, hurt):
    """Hurt the file in its middle; the end must still come out right, no matter what was lost."""
    def f(path):
        want = make(path)
        d = bytearray(open(path, 'rb').read())
        open(path, 'wb').write(hurt(d))
        return want
    CASES.append((name, f))
    DAMAGED.add(name)


DAMAGED = set()
damage('hurt-dvd16.vob', dvd(16), lambda d: d[:len(d) // 2] + d[len(d) // 2 + 3000:])     # a cut inside packets
damage('hurt-dvd24.vob', dvd(24), lambda d: d[:len(d) // 2] + bytes(777) + d[len(d) // 2:])  # zeros put in
damage('hurt-bd16.m2ts', bd(16, 3), lambda d: d[:len(d) // 2 // 192 * 192] + d[(len(d) // 2 // 192 + 9) * 192:])  # packets lost
damage('hurt-bd24.m2ts', bd(24, 9), lambda d: d[:len(d) // 2 // 192 * 192] + d[(len(d) // 2 // 192 + 9) * 192:])


def run(path, prefix, start=None, seconds=30):
    args = [GVG, '--compare', '--audio', path, '--dump', prefix, '--frames', str(seconds + 60)]
    if start is not None:
        args += ['--start', str(start)]
    return subprocess.run(args, capture_output=True, text=True, errors='replace', timeout=120).stderr


def load(name, ch):
    return np.fromfile(name, dtype=np.float32).reshape(-1, ch)


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    only = sys.argv[2:]
    bad = 0
    for name, make in CASES:
        if only and not any(o in name for o in only):
            continue
        path = os.path.join(out, name)
        want = make(path)
        ch = want.shape[1]
        prefix = path + '.x'
        for e in ('.ours.f32', '.ref.f32'):
            if os.path.exists(prefix + e):
                os.remove(prefix + e)
        log = run(path, prefix)
        if not os.path.exists(prefix + '.ours.f32'):
            m = re.search(r'(our audio decoders[^\n]*)', log)
            print('%-20s FAILED: %s' % (name, m.group(1) if m else log[-200:]))
            bad += 1
            continue
        ours = load(prefix + '.ours.f32', ch)
        # MPEG files count from the first clock reference, 0.1 s before the audio here: silence comes first
        rate = int(re.search(r'(\d+) Hz', log).group(1))
        lead = rate // 10 if name.endswith(('.vob', '.m2ts')) else 0
        if lead and (len(ours) < lead or ours[:lead].any()):
            print('%-20s no silence before the audio' % name)
            bad += 1
        full = ours
        ours = ours[lead:]
        if name in DAMAGED:  # what was lost may be anything: the start and the end must be right
            k = rate // 2
            good = len(ours) > k and not (ours[:k] != want[:k]).any() and not (ours[-k:] != want[-k:]).any()
            print('%-20s %7d frames of %d: %s' % (name, len(ours), len(want), 'start and end exact' if good else 'WRONG after the damage'), flush=True)
            bad += not good
            continue
        n = min(len(ours), len(want))
        d = np.abs(ours[:n] - want[:n]) if n else np.zeros((0, ch))
        same = len(ours) == len(want) and not d.any()
        line = '%-20s %7d frames: %s' % (name, len(ours), 'exact' if same else 'DIFFERENT (%d vs %d frames, largest %.3g, first at %s)' % (
            len(ours), len(want), d.max() if n else 0, np.argwhere(d)[0] if d.any() else '-'))
        bad += not same
        if os.path.exists(prefix + '.ref.f32'):
            ref = load(prefix + '.ref.f32', ch)
            m = re.search(r'best match at (-?\d+)', log)
            off = int(m.group(1)) if m else 0
            a, b = max(0, -off), max(0, off)
            k = min(len(full) - a, len(ref) - b)
            dd = np.abs(full[a:a + k] - ref[b:b + k]) if k > 0 else np.zeros((0, ch))
            line += '; Windows %d frames, at %d, %s' % (
                len(ref), off, 'identical' if k > 0 and not dd.any() else 'largest difference %.3g in %d' % (dd.max() if k > 0 else 0, (dd > 0).sum()))
        else:
            line += '; Windows can\'t open it'
        print(line, flush=True)
        # From a seek: the output starts at the target, with what the file has there
        at = SEEKS.get(name, 1)
        log = run(path, prefix, at)
        got = load(prefix + '.ours.f32', ch)
        first = at * rate - lead
        tail = want[first:]
        n = min(len(got), len(tail))
        # (Matroska's timestamps are in whole milliseconds: output may start that far off.)
        shifts = [s for s in range(-rate // 500, rate // 500 + 1) if len(got) >= 1000 and first + s >= 0
                  and not (got[:1000] != want[first + s:first + s + 1000]).any()]
        if not shifts:
            print('    %s: seek to %d s WRONG, %d frames' % (name, at, len(got)))
            bad += 1
        elif len(got) != len(tail) - shifts[0] or shifts[0]:
            print('    %s: seek to %d s lands %+d frames off, %d frames of %d' % (name, at, shifts[0], len(got), len(tail)))
    print('%d differ' % bad)


if __name__ == '__main__':
    main()
