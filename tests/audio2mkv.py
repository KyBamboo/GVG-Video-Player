# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Wrap a FLAC, MP3, AC-3 or E-AC-3 file's frames into Matroska (test tool).

For checking our Matroska reader's A_FLAC, A_MPEG/L3, A_AC3 and A_EAC3
tracks against Media Foundation decoding the original file:
  gvg --compare --audio OUT.mka --ref-file IN.flac

FLAC frames are found by their sync code and checked with their CRC-16;
MP3 frames by their headers (ID3 tags and the Xing/Info frame are left out,
as mkvmerge does); AC-3 by their sync words and sizes, one access unit (an
independent E-AC-3 frame with the substreams after it) per frame. One frame
per Block, or up to 8 with --lacing.
Usage: audio2mkv.py IN.flac|IN.mp3|IN.ac3|IN.eac3 OUT.mka [--lacing] [--no-cues]
"""
import struct, sys
from mp42mkv import el, uint, flt, string, size_field, ebml_lace_sizes

# ---------------------------------------------------------------- FLAC
CRC16 = []
for i in range(256):
    c = i << 8
    for _ in range(8):
        c = ((c << 1) ^ 0x8005) if c & 0x8000 else c << 1
    CRC16.append(c & 0xffff)

def flac_block_size(d, p):
    code = d[p + 2] >> 4
    q = p + 4  # the coded frame or sample number, UTF-8 style
    b = d[q]
    n = 1
    while n < 8 and b & (0x80 >> (n - 1)):
        n += 1
    q += 1 if n == 1 else n - 1
    if code == 1: return 192
    if 2 <= code <= 5: return 576 << (code - 2)
    if code == 6: return d[q] + 1
    if code == 7: return (d[q] << 8 | d[q + 1]) + 1
    return 256 << (code - 8)

def flac_frames(d):
    assert d[:4] == b'fLaC', 'not a FLAC file'
    p = 4
    while True:
        last = d[p] & 0x80
        n = int.from_bytes(d[p + 1:p + 4], 'big')
        p += 4 + n
        if last:
            break
    head = d[:p]
    si = d[8:8 + 34]
    rate = int.from_bytes(si[10:13], 'big') >> 4
    channels = ((si[12] >> 1) & 7) + 1
    # Frames: a frame ends where the next sync code starts and the CRC-16 so far is 0.
    frames = []
    start, crc, i = p, 0, p
    while i < len(d):
        sync = i > start + 2 and i + 1 < len(d) and d[i] == 0xFF and d[i + 1] in (0xF8, 0xF9)
        if sync and crc == 0:
            frames.append((start, i))
            start = i
        crc = ((crc << 8) & 0xffff) ^ CRC16[(crc >> 8) ^ d[i]]
        i += 1
    frames.append((start, len(d)))
    out = [(d[a:b], flac_block_size(d, a)) for a, b in frames]
    # Matroska's CodecPrivate: "fLaC" and STREAMINFO alone, marked as the last block
    priv = b'fLaC' + bytes([0x80]) + d[5:8] + si
    return priv, rate, channels, out

# ---------------------------------------------------------------- MP3
MP3_RATES = {3: [44100, 48000, 32000], 2: [22050, 24000, 16000], 0: [11025, 12000, 8000]}
MP3_BITRATES = {3: [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320],
                2: [0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160]}

def mp3_frames(d):
    p = 0
    if d[:3] == b'ID3':
        p = 10 + ((d[6] & 0x7f) << 21 | (d[7] & 0x7f) << 14 | (d[8] & 0x7f) << 7 | (d[9] & 0x7f))
    out = []
    rate = channels = None
    while p + 4 <= len(d):
        h = d[p:p + 4]
        if h[0] != 0xFF or (h[1] & 0xE0) != 0xE0 or (h[1] >> 1) & 3 != 1 or (h[1] >> 3) & 3 == 1:
            p += 1
            continue
        version = (h[1] >> 3) & 3
        bri, sri, pad = h[2] >> 4, (h[2] >> 2) & 3, (h[2] >> 1) & 1
        if bri in (0, 15) or sri == 3:
            p += 1
            continue
        br = MP3_BITRATES[3 if version == 3 else 2][bri] * 1000
        sr = MP3_RATES[version][sri]
        size = (144 if version == 3 else 72) * br // sr + pad
        if p + size > len(d):
            break
        frame = d[p:p + size]
        if rate is None:
            rate, channels = sr, 1 if h[3] >> 6 == 3 else 2
            if b'Xing' in frame[:64] or b'Info' in frame[:64]:  # the encoder's tag, not audio
                p += size
                continue
        out.append((frame, 1152 if version == 3 else 576))
        p += size
    return rate, channels, out

# ---------------------------------------------------------------- AC-3
AC3_RATES = [48000, 44100, 32000]
AC3_KBPS = [32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640]
AC3_NFCHANS = [2, 1, 2, 3, 3, 4, 4, 5]

def ac3_frame(d, p):
    """The syncframe at p as a dict, or None."""
    if p + 8 > len(d) or d[p] != 0x0B or d[p + 1] != 0x77:
        return None
    bsid = d[p + 5] >> 3
    if bsid <= 8:  # AC-3: A/52 5.3
        fscod, code = d[p + 4] >> 6, d[p + 4] & 0x3f
        if fscod == 3 or code >= 38:
            return None
        kbps = AC3_KBPS[code >> 1]
        words = kbps * 2 if fscod == 0 else kbps * 3 if fscod == 2 else kbps * 320 // 147 + (code & 1)
        acmod = d[p + 6] >> 5
        bit = 3  # past acmod in byte 6: cmixlev, surmixlev, dsurmod, then lfeon
        bit += (2 if acmod & 1 and acmod != 1 else 0) + (2 if acmod & 4 else 0) + (2 if acmod == 2 else 0)
        lfe = (int.from_bytes(d[p + 6:p + 8], 'big') >> (15 - bit)) & 1
        return dict(eac3=False, size=words * 2, rate=AC3_RATES[fscod], samples=1536, acmod=acmod, lfe=lfe,
                    bsid=bsid, bsmod=d[p + 5] & 7, fscod=fscod, rate_code=code >> 1, strmtyp=0, substreamid=0)
    if 11 <= bsid <= 16:  # E-AC-3: A/52 Annex E
        strmtyp, sub = d[p + 2] >> 6, (d[p + 2] >> 3) & 7
        words = ((d[p + 2] & 7) << 8 | d[p + 3]) + 1
        fscod = d[p + 4] >> 6
        if fscod == 3:
            rate, blocks = [24000, 22050, 16000, 0][(d[p + 4] >> 4) & 3], 6
        else:
            rate, blocks = AC3_RATES[fscod], [1, 2, 3, 6][(d[p + 4] >> 4) & 3]
        if not rate or strmtyp == 3:
            return None
        return dict(eac3=True, size=words * 2, rate=rate, samples=blocks * 256, acmod=(d[p + 4] >> 1) & 7,
                    lfe=d[p + 4] & 1, bsid=bsid, bsmod=0, fscod=fscod, strmtyp=strmtyp, substreamid=sub)
    return None

def ac3_units(d):
    """The access units: (bytes, samples, first frame's dict, dependent substreams)."""
    p, out = 0, []
    while p < len(d):
        f = ac3_frame(d, p)
        if not f or p + f['size'] > len(d):
            p += 1  # junk or a cut-off frame
            continue
        q, deps = p + f['size'], 0
        while True:  # what follows until the next unit: dependent and other independent substreams
            g = ac3_frame(d, q)
            if not g or q + g['size'] > len(d) or (g['strmtyp'] != 1 and g['substreamid'] == 0):
                break
            deps += g['strmtyp'] == 1
            q += g['size']
        out.append((d[p:q], f['samples'], f, deps))
        p = q
    return out

# ---------------------------------------------------------------- main
def main():
    src, dst = sys.argv[1], sys.argv[2]
    opt = set(sys.argv[3:])
    d = open(src, 'rb').read()
    if d[:4] == b'fLaC':
        priv, rate, channels, frames = flac_frames(d)
        codec = el(0x86, b'A_FLAC') + el(0x63A2, priv)
    elif d[:2] == b'\x0b\x77' or src.lower().endswith(('.ac3', '.eac3', '.ec3', '.a52')):
        units = ac3_units(d)
        f = units[0][2]
        rate, channels = f['rate'], AC3_NFCHANS[f['acmod']] + f['lfe']
        frames = [(u, n) for u, n, _, _ in units]
        codec = el(0x86, b'A_EAC3' if f['eac3'] else b'A_AC3')
    else:
        rate, channels, frames = mp3_frames(d)
        codec = el(0x86, b'A_MPEG/L3')
    track = el(0xAE, uint(0xD7, 1) + uint(0x73C5, 1) + uint(0x83, 2) + codec +
               el(0xE1, flt(0xB5, float(rate)) + uint(0x9F, channels)))
    per = 8 if '--lacing' in opt else 1
    clusters, cues = [], []
    pos = 0
    cur = None
    for k in range(0, len(frames), per):
        group = frames[k:k + per]
        ms = round(pos * 1000 / rate)
        if cur is None or ms - cur[0] >= 1000:
            cur = (ms, [])
            clusters.append(cur)
        data = [f for f, _ in group]
        sizes = [len(f) for f in data]
        if len(data) == 1:
            lace = b''
            flags = 0x80
        else:
            lace = bytes([len(data) - 1]) + ebml_lace_sizes(sizes)
            flags = 0x86
        cur[1].append(el(0xA3, size_field(1) + struct.pack('>hB', ms - cur[0], flags) + lace + b''.join(data)))
        pos += sum(n for _, n in group)
    duration = pos * 1000 / rate
    info = el(0x1549A966, uint(0x2AD7B1, 1000000) + string(0x4D80, 'audio2mkv') + string(0x5741, 'audio2mkv') +
              flt(0x4489, duration))
    tracks = el(0x1654AE6B, track)
    # A SeekHead pointing at the Cues (positions relative to the Segment's body, fixed width)
    def seekhead(cues_pos):
        return el(0x114D9B74, el(0x4DBB, el(0x53AB, bytes.fromhex('1C53BB6B')) + uint(0x53AC, cues_pos, 8)))
    with_cues = '--no-cues' not in opt
    body = (seekhead(0) if with_cues else b'') + info + tracks
    for c in clusters:
        cues.append((c[0], len(body)))
        body += el(0x1F43B675, uint(0xE7, c[0]) + b''.join(c[1]))
    if with_cues:
        body = seekhead(len(body)) + body[len(seekhead(0)):]
        body += el(0x1C53BB6B, b''.join(el(0xBB, uint(0xB3, t) + el(0xB7, uint(0xF7, 1) + uint(0xF1, p)))
                                        for t, p in cues))
    header = el(0x1A45DFA3, uint(0x4286, 1) + uint(0x42F7, 1) + uint(0x42F2, 4) + uint(0x42F3, 8) +
                string(0x4282, 'matroska') + uint(0x4287, 4) + uint(0x4285, 2))
    open(dst, 'wb').write(header + el(0x18538067, body))
    print('%d frames, %d clusters, %.3f s' % (len(frames), len(clusters), duration / 1000))

if __name__ == '__main__':
    main()
