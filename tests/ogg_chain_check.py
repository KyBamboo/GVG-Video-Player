# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Checks chained Ogg files (RFC 3533 section 4: logical streams one after another, as recorded radio keeps songs)
through the player's own path, gvg --compare.

    py -3.11 tests/ogg_chain_check.py OUTDIR

It writes its own streams, there being no Ogg encoder in Windows: Opus streams of random CELT frames (every frame
decodes, to sound that differs from stream to stream), a minimal Vorbis stream (a real setup header, silent
packets) at 44.1 kHz, and the Theora clips tests/theora_check.py writes (build/testmedia/theora). Each stream alone
and the chains of them are decoded by ours:
- three Opus links, stereo, mono, stereo: the chain's samples must be the three files' one after another exactly
  (the mono link repeated in both channels), and its length theirs together; a seek into the second link must give
  that link's sound from there on;
- a Vorbis link at 44.1 kHz, then an Opus one at 48 kHz: the chain plays at the first link's rate, the second link
  converted to it (linear interpolation), which is checked against the same interpolation of the Opus file alone;
- two Theora links of different picture sizes: the chain's frames must be the two files' exactly, from the start
  and after a seek into the second link.
"""
import os, random, re, struct, subprocess, sys
import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
THEORA = os.path.join(ROOT, 'build', 'testmedia', 'theora')

# ------------------------------------------------------------------------------------------------- Ogg pages
CRC = []
for i in range(256):
    c = i << 24
    for _ in range(8):
        c = ((c << 1) ^ 0x04c11db7) & 0xffffffff if c & 0x80000000 else (c << 1) & 0xffffffff
    CRC.append(c)


def crc(data):
    c = 0
    for b in data:
        c = ((c << 8) & 0xffffffff) ^ CRC[(c >> 24) ^ b]
    return c


def page(serial, seq, granule, flags, segs, body):
    h = b'OggS\0' + bytes([flags]) + struct.pack('<qII', granule, serial, seq) + b'\0\0\0\0' + bytes([len(segs)]) + bytes(segs)
    p = bytearray(h + body)
    p[22:26] = struct.pack('<I', crc(p))
    return bytes(p)


def ogg(packets, serial, headers=1):
    """packets: [(bytes, granule)]. The first `headers` packets each on a page of its own, then pages of up to 16."""
    out, seq, i = [], 0, 0
    while i < len(packets):
        n = 1 if i < headers else min(16, len(packets) - i)
        group = packets[i:i + n]
        segs, body = [], b''
        for data, _ in group:
            k = len(data)
            segs += [255] * (k // 255) + [k % 255]
            body += data
        flags = (2 if i == 0 else 0) | (4 if i + n == len(packets) else 0)
        out.append(page(serial, seq, group[-1][1], flags, segs, body))
        seq += 1
        i += n
    return b''.join(out)


def reserial(data, serial):
    """A file with its (one) stream's serial number changed, every page's CRC with it."""
    out, at = bytearray(), 0
    while at + 27 <= len(data):
        n = data[at + 26]
        size = 27 + n + sum(data[at + 27:at + 27 + n])
        p = bytearray(data[at:at + size])
        p[14:18] = struct.pack('<I', serial)
        p[22:26] = b'\0\0\0\0'
        p[22:26] = struct.pack('<I', crc(p))
        out += p
        at += size
    return bytes(out)


# ------------------------------------------------------------------------------------------------- streams
def opus(channels, seconds, seed, serial):
    """Ogg Opus (RFC 7845) of 20 ms CELT fullband frames of random bytes."""
    rng = random.Random(seed)
    head = b'OpusHead' + struct.pack('<BBHIhB', 1, channels, 312, 48000, 0, 0)
    tags = b'OpusTags' + struct.pack('<I', 3) + b'GVG' + struct.pack('<I', 0)
    packets = [(head, 0), (tags, 0)]
    for i in range(int(seconds * 50)):
        toc = 31 << 3 | (channels == 2) << 2
        packets.append((bytes([toc]) + bytes(rng.randrange(256) for _ in range(rng.randrange(40, 120))), 312 + (i + 1) * 960))
    return ogg(packets, serial, headers=2)


class BitsLE:
    """Vorbis packs bits from the low end of each byte."""
    def __init__(self):
        self.v, self.n = 0, 0

    def put(self, value, n):
        self.v |= (value & ((1 << n) - 1)) << self.n
        self.n += n

    def bytes(self):
        return self.v.to_bytes((self.n + 7) // 8, 'little')


def vorbis(channels, rate, seconds, serial):
    """Ogg Vorbis (Vorbis I): headers with the smallest setup there is (one 2-entry codebook, a floor 1 of no
    partitions, a residue 0 of one class and no books, one mapping, one short-block mode), and audio packets whose
    floors are all unused: silence, 128 samples each."""
    ident = b'\x01vorbis' + struct.pack('<IBIiiiB', 0, channels, rate, 0, 128000, 0, 0x8 | 0xb << 4) + b'\x01'
    comment = b'\x03vorbis' + struct.pack('<I', 3) + b'GVG' + struct.pack('<I', 0) + b'\x01'
    b = BitsLE()
    for c in b'\x05vorbis':
        b.put(c, 8)
    b.put(0, 8)               # one codebook
    b.put(0x564342, 24)
    b.put(1, 16)              # dimensions
    b.put(2, 24)              # entries
    b.put(0, 1)               # not ordered
    b.put(0, 1)               # not sparse
    b.put(0, 5)
    b.put(0, 5)               # both length 1
    b.put(0, 4)               # no lookup
    b.put(0, 6)
    b.put(0, 16)              # one time domain transform, 0
    b.put(0, 6)
    b.put(1, 16)              # one floor, type 1
    b.put(0, 5)               # no partitions
    b.put(1, 2)               # multiplier 2
    b.put(8, 4)               # range bits
    b.put(0, 6)
    b.put(0, 16)              # one residue, type 0
    b.put(0, 24)
    b.put(0, 24)              # begin, end
    b.put(31, 24)             # partition size 32
    b.put(0, 6)               # one classification
    b.put(0, 8)               # its book
    b.put(0, 3)
    b.put(0, 1)               # no books in the cascade
    b.put(0, 6)
    b.put(0, 16)              # one mapping, type 0
    b.put(0, 1)               # one submap
    b.put(0, 1)               # no coupling
    b.put(0, 2)
    b.put(0, 8)
    b.put(0, 8)
    b.put(0, 8)               # submap 0: time, floor, residue
    b.put(0, 6)               # one mode
    b.put(0, 1)               # short blocks
    b.put(0, 16)
    b.put(0, 16)
    b.put(0, 8)               # window, transform, mapping
    b.put(1, 1)               # framing
    setup = b.bytes()
    packets = [(ident, 0), (comment, 0), (setup, 0)]
    a = BitsLE()
    a.put(0, 1)               # audio packet
    a.put(0, channels)        # every floor unused
    audio = a.bytes()
    n = int(seconds * rate / 128)
    for i in range(n):
        packets.append((audio, i * 128))  # (the first packet only primes the overlap)
    return ogg(packets, serial, headers=3)


# ------------------------------------------------------------------------------------------------- the player
def run(args):
    return subprocess.run([GVG] + args, capture_output=True, text=True, errors='replace', timeout=600)


def audio(path, start=None):
    """Our samples (gvg --compare --audio --dump), as (frames, channels) float32, and the log."""
    prefix = path + '.dump'
    out = prefix + '.ours.f32'
    if os.path.exists(out):
        os.remove(out)
    args = ['--compare', path, '--audio', '--dump', prefix, '--frames', '60']
    if start is not None:
        args += ['--start', '%.4f' % start]
    r = run(args)
    if not os.path.exists(out):
        return None, r.stderr
    d = np.fromfile(out, dtype=np.float32)
    os.remove(out)
    if os.path.exists(prefix + '.ref.f32'):
        os.remove(prefix + '.ref.f32')
    return d, r.stderr


def video(path, n, start=None):
    out = path + '.yuv'
    if os.path.exists(out):
        os.remove(out)
    args = ['--compare', path, '--software', '--yuv', out, '--frames', str(n)]
    if start is not None:
        args += ['--start', '%.4f' % start]
    r = run(args)
    if not os.path.exists(out):
        return None, r.stderr
    d = open(out, 'rb').read()
    os.remove(out)
    frames, at = [], 0
    while at + 12 <= len(d):
        w, h, f = struct.unpack('<3I', d[at:at + 12])
        size = w * h + 2 * ((w + 1) // 2) * ((h + 1) // 2)
        frames.append(d[at:at + 12 + size])
        at += 12 + size
    return frames, r.stderr


def duration_of(log):
    m = re.search(r'([0-9.]+) s in all', log)
    return float(m.group(1)) if m else None


def resample(x, ch, rate_in, rate_out):
    """What media_ogg.c's convert() does, in one go: linear interpolation at rate_in / rate_out steps."""
    x = x.reshape(-1, ch).astype(np.float64)
    step = rate_in / rate_out
    t = np.arange(0, len(x) - 1 + 1e-9, step)
    i = np.floor(t).astype(int)
    f = t - i
    j = np.minimum(i + 1, len(x) - 1)
    return (x[i] + (x[j] - x[i]) * f[:, None]).astype(np.float32)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    folder = sys.argv[1]
    os.makedirs(folder, exist_ok=True)
    j = lambda n: os.path.join(folder, n)
    fails = 0

    # --- three Opus links: stereo, mono, stereo
    parts = [opus(2, 2.0, 1, 101), opus(1, 1.5, 2, 102), opus(2, 1.0, 3, 103)]
    for k, p in enumerate(parts):
        open(j('opus%d.opus' % k), 'wb').write(p)
    open(j('chain_opus.opus'), 'wb').write(b''.join(parts))
    alone = [audio(j('opus%d.opus' % k))[0] for k in range(3)]
    chain, log = audio(j('chain_opus.opus'))
    if chain is None or any(a is None for a in alone):
        print('opus chain: no samples (%s)' % (log.strip().splitlines() or ['?'])[-1])
        fails += 1
    else:
        mono = alone[1]
        expect = np.concatenate([alone[0], np.repeat(mono, 2), alone[2]])
        same = chain.size == expect.size and np.array_equal(chain, expect)
        dur = duration_of(log)
        print('opus chain: 3 links (stereo, mono, stereo), %d samples%s; duration %s s' % (
            chain.size // 2, ' exactly the three files\' one after another' if same else
            ' NOT the files\' (%d expected)' % (expect.size // 2), dur))
        # (each link's length is its samples less the pre-skip: the duration must be the samples played)
        fails += not same or dur is None or abs(dur - chain.size / 2 / 48000) > 0.002
        # a seek into the second link (which starts after the first's 95688 samples): the chain's own samples from
        # 2.5 s on, once the decoder has settled (its 80 ms of pre-roll)
        seek, _ = audio(j('chain_opus.opus'), start=2.5)
        want = chain[2 * 120000:]
        ok = seek is not None and seek.size == want.size
        if ok:
            settle = 2 * 4800
            err = np.abs(seek[settle:] - want[settle:]).max() if seek.size > settle else 1
            ok = err < 1e-3
        print('opus chain: seek to 2.5 s (into the second link): %s' % (
            'the chain\'s sound from there on' if ok else 'WRONG (%s samples)' % (None if seek is None else seek.size // 2)))
        fails += not ok

    # --- a Vorbis link at 44.1 kHz, then an Opus link at 48 kHz: converted to 44.1 kHz
    v = vorbis(2, 44100, 1.0, 201)
    open(j('vorbis.ogg'), 'wb').write(v)
    a = reserial(parts[0], 202)
    open(j('chain_mixed.ogg'), 'wb').write(v + a)
    va, vlog = audio(j('vorbis.ogg'))
    mixed, log = audio(j('chain_mixed.ogg'))
    if va is None or mixed is None:
        print('mixed chain: no samples (%s)' % ((vlog if va is None else log).strip().splitlines() or ['?'])[-1])
        fails += 1
    else:
        first = va.size
        conv = resample(alone[0], 2, 48000, 44100).ravel()
        rest = mixed[first:]
        n = min(rest.size, conv.size)
        err = np.abs(rest[:n] - conv[:n]).max() if n else 1
        ok = np.array_equal(mixed[:first], va) and abs(rest.size - conv.size) <= 4 and err < 1e-4
        print('mixed chain: Vorbis 44.1 kHz (%d samples, silent) then Opus 48 kHz converted: %d samples, within %.1e of '
              'the Opus file interpolated%s' % (first // 2, rest.size // 2, err, '' if ok else ' WRONG'))
        fails += not ok

    # --- two Theora links of different sizes
    ta, tb = os.path.join(THEORA, 'yuv420.ogv'), os.path.join(THEORA, 'odd.ogv')
    if not (os.path.exists(ta) and os.path.exists(tb)):
        print('theora chain: no clips in %s (tests/theora_check.py writes them)' % THEORA)
        fails += 1
    else:
        da, db = reserial(open(ta, 'rb').read(), 301), reserial(open(tb, 'rb').read(), 302)
        open(j('chain_theora.ogv'), 'wb').write(da + db)
        fa, la = video(ta, 500)
        fb, lb = video(tb, 500)
        fc, log = video(j('chain_theora.ogv'), 1000)
        ok = fc is not None and fc == fa + fb
        fps = lambda l: float(re.search(r'([0-9.]+) fps', l).group(1))
        dur_a = float(re.search(r'colour space \d+, ([0-9.]+) s', la).group(1))
        print('theora chain: %d + %d frames (%s then %s): %s' % (len(fa), len(fb), 'yuv420', 'odd',
                                                                   'every frame the files\' own' if ok else 'WRONG'))
        fails += not ok
        # a seek into the second link: what the same seek in the second file alone gives (it repeats frames, so
        # its frames aren't numbered by their place in fb)
        local = (len(fb) // 2 + 0.5) / fps(lb)
        fs, _ = video(j('chain_theora.ogv'), 1000, start=dur_a + local)
        fl, _ = video(tb, 1000, start=local)
        ok = fs is not None and fl is not None and fs == fl and 0 < len(fs) < len(fb)
        print('theora chain: seek into the second link (%.3f s into it): %s' % (local, '%d frames, the file\'s own '
              'from there' % len(fs) if ok else 'WRONG (%s frames, alone %s)' % (len(fs) if fs else 0, len(fl) if fl else 0)))
        fails += not ok
    print('all chains pass' if not fails else '%d checks FAIL' % fails)
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
