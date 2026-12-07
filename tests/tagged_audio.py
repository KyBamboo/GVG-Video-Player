# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Test audio with tags and cover pictures, in every format GVG reads tags from.

  tagged_audio.py synth DIR   DIR/music.wav: 12 s of synthesised music (drums,
                              bass, chords, an arpeggio) with RIFF INFO tags
  tagged_audio.py tag DIR     from DIR/music.m4a and DIR/music.flac (mktestvid
                              encodes those from music.wav) writes tagged copies:
      music_tagged.m4a   MP4 ilst items + covr (JPEG)
      music_tagged.flac  VORBIS_COMMENT + PICTURE (PNG)
      music_tagged.mka   Matroska Tags + an attached cover, after the clusters
                         (found through the SeekHead), FLAC audio
      music_v23.mp3      ID3v2.3, UTF-16 text, APIC (JPEG), plus ID3v1; silent
      music_v24.mp3      ID3v2.4, UTF-8 text, APIC (PNG), unsynchronised; silent
      music.opus         Ogg Opus, OpusTags with METADATA_BLOCK_PICTURE; silent
      folder/music.m4a   no tags, with folder/cover.jpg next to it
Every cover is a different colour, so a screenshot shows which one was used.
Needs numpy and Pillow.
"""
import base64, io, math, os, shutil, struct, sys
import numpy as np
from PIL import Image, ImageDraw
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mp42mkv import el, uint, flt, string, size_field
from audio2mkv import flac_frames

RATE = 44100
TITLE, ARTIST, ALBUM = 'Synth Groove', 'GVG Test Band', 'Generated Sounds'

# ---------------------------------------------------------------- music
def note_hz(n):  # MIDI note number
    return 440.0 * 2 ** ((n - 69) / 12)

def synth(seconds=12.0):
    n = int(RATE * seconds)
    t = np.arange(n) / RATE
    out = np.zeros((n, 2))
    rng = np.random.default_rng(7)
    beat = 0.5  # 120 bpm
    chords = [(57, 60, 64), (53, 57, 60), (48, 52, 55), (55, 59, 62)]  # Am F C G
    def add(start, sig, pan=0.0, gain=1.0):
        a = int(start * RATE)
        b = min(n, a + len(sig))
        if a >= n:
            return
        out[a:b, 0] += sig[:b - a] * gain * (1 - pan) / 2 * 2
        out[a:b, 1] += sig[:b - a] * gain * (1 + pan) / 2 * 2
    for i in range(int(seconds / beat)):
        s = i * beat
        k = np.arange(int(0.35 * RATE)) / RATE  # kick: falling sine
        add(s, np.sin(2 * np.pi * (45 * k + 75 / 18 * (1 - np.exp(-18 * k)))) * np.exp(-7 * k), 0, 0.9)
        if i % 2 == 1:  # snare: noise and a tone
            k = np.arange(int(0.2 * RATE)) / RATE
            add(s, (rng.standard_normal(len(k)) * 0.5 + np.sin(2 * np.pi * 185 * k)) * np.exp(-18 * k), 0.1, 0.35)
        for h in (0, beat / 2):  # hi-hats on eighths: high-passed noise
            k = np.arange(int(0.05 * RATE)) / RATE
            noise = rng.standard_normal(len(k))
            add(s + h, np.diff(noise, prepend=0) * np.exp(-60 * k), -0.4, 0.12)
    bar = 4 * beat
    for b in range(int(seconds / bar)):
        root, third, fifth = chords[b % 4]
        k = np.arange(int(bar * RATE)) / RATE
        bass = sum(np.sin(2 * np.pi * note_hz(root - 24) * h * k) / h for h in range(1, 6))
        add(b * bar, bass * np.minimum(1, k * 40) * (0.7 + 0.3 * np.cos(2 * np.pi * k / beat)), 0, 0.25)
        pad = sum(sum(np.sin(2 * np.pi * note_hz(m) * h * k + h) / h ** 1.5 for h in range(1, 5)) for m in (root, third, fifth))
        add(b * bar, pad * np.minimum(1, k * 3) * np.exp(-0.3 * k), 0.2, 0.06)
        arp = [root + 12, third + 12, fifth + 12, root + 24]
        for j in range(16):  # sixteenth-note arpeggio
            k2 = np.arange(int(beat / 4 * RATE)) / RATE
            tone = np.sin(2 * np.pi * note_hz(arp[j % 4]) * k2) + 0.3 * np.sin(4 * np.pi * note_hz(arp[j % 4]) * k2)
            add(b * bar + j * beat / 4, tone * np.exp(-14 * k2), -0.3 + 0.6 * (j % 2), 0.11)
    out *= 0.9 / np.max(np.abs(out))
    return (out * 32767).astype('<i2')

def riff_info(tags):
    body = b'INFO'
    for key, value in tags:
        v = value.encode() + b'\0'
        if len(v) & 1:
            v += b'\0'
        body += key + struct.pack('<I', len(v)) + v
    return b'LIST' + struct.pack('<I', len(body)) + body

def write_wav(path, pcm):
    fmt = struct.pack('<HHIIHH', 1, 2, RATE, RATE * 4, 4, 16)
    data = pcm.tobytes()
    chunks = (b'fmt ' + struct.pack('<I', len(fmt)) + fmt +
              riff_info([(b'INAM', TITLE), (b'IART', ARTIST), (b'IPRD', ALBUM)]) +
              b'data' + struct.pack('<I', len(data)) + data)
    open(path, 'wb').write(b'RIFF' + struct.pack('<I', 4 + len(chunks)) + b'WAVE' + chunks)

# ---------------------------------------------------------------- covers
def cover(top, bottom, fmt, size=600):
    img = Image.new('RGB', (size, size))
    d = ImageDraw.Draw(img)
    for y in range(size):
        f = y / (size - 1)
        d.line([(0, y), (size, y)], fill=tuple(int(a + (b - a) * f) for a, b in zip(top, bottom)))
    for i, r in enumerate(range(260, 20, -40)):
        c = 255 if i % 2 else 30
        d.ellipse([size / 2 - r, size / 2 - r, size / 2 + r, size / 2 + r], outline=(c, c, c), width=6)
    d.rectangle([40, 40, 200, 90], fill=(255, 255, 255))
    buf = io.BytesIO()
    img.save(buf, fmt, quality=90)
    return buf.getvalue()

# ---------------------------------------------------------------- MP4
def box(typ, payload):
    return struct.pack('>I', 8 + len(payload)) + typ + payload

def mp4_tagged(src, dst, jpeg):
    d = open(src, 'rb').read()
    p, out = 0, b''
    while p < len(d):  # mktestvid writes moov last; growing it moves nothing else
        size, typ = struct.unpack('>I4s', d[p:p + 8])
        if typ == b'moov':
            def item(t, value, kind):
                return box(t, box(b'data', struct.pack('>II', kind, 0) + value))
            ilst = box(b'ilst', item(b'\xa9nam', TITLE.encode(), 1) + item(b'\xa9ART', ARTIST.encode(), 1) +
                       item(b'\xa9alb', ALBUM.encode(), 1) + item(b'covr', jpeg, 13))
            hdlr = box(b'hdlr', b'\0' * 8 + b'mdirappl' + b'\0' * 9)
            udta = box(b'udta', box(b'meta', b'\0\0\0\0' + hdlr + ilst))
            out += box(b'moov', d[p + 8:p + size] + udta)
        else:
            out += d[p:p + size]
        p += size
    open(dst, 'wb').write(out)

# ---------------------------------------------------------------- FLAC
def flac_picture(data, mime, pic_type=3, w=600, h=600):
    m = mime.encode()
    return (struct.pack('>II', pic_type, len(m)) + m + struct.pack('>I', 0) +
            struct.pack('>IIIII', w, h, 24, 0, len(data)) + data)

def vorbis_comment(entries):
    vendor = b'GVG test'
    out = struct.pack('<I', len(vendor)) + vendor + struct.pack('<I', len(entries))
    for e in entries:
        b = e.encode()
        out += struct.pack('<I', len(b)) + b
    return out

def flac_tagged(src, dst, png):
    d = open(src, 'rb').read()
    p, blocks = 4, []
    while True:
        last, typ, n = d[p] & 0x80, d[p] & 0x7f, int.from_bytes(d[p + 1:p + 4], 'big')
        if typ not in (4, 6):
            blocks.append((typ, d[p + 4:p + 4 + n]))
        p += 4 + n
        if last:
            break
    blocks.append((4, vorbis_comment(['TITLE=' + TITLE, 'ARTIST=' + ARTIST, 'ALBUM=' + ALBUM])))
    blocks.append((6, flac_picture(png, 'image/png')))
    out = b'fLaC'
    for i, (typ, body) in enumerate(blocks):
        out += bytes([typ | (0x80 if i == len(blocks) - 1 else 0)]) + len(body).to_bytes(3, 'big') + body
    open(dst, 'wb').write(out + d[p:])

# ---------------------------------------------------------------- Matroska
def mka_tagged(src_flac, dst, jpeg):
    priv, rate, channels, frames = flac_frames(open(src_flac, 'rb').read())
    track = el(0xAE, uint(0xD7, 1) + uint(0x73C5, 1) + uint(0x83, 2) + el(0x86, b'A_FLAC') + el(0x63A2, priv) +
               el(0xE1, flt(0xB5, float(rate)) + uint(0x9F, channels)))
    info = el(0x1549A966, uint(0x2AD7B1, 1000000) + string(0x4D80, 'tagged_audio') + string(0x5741, 'tagged_audio'))
    tracks = el(0x1654AE6B, track)
    clusters, pos, cur, cur_ms = b'', 0, b'', None
    for data, n in frames:
        ms = pos * 1000 // rate
        if cur_ms is None or ms - cur_ms > 1000:
            if cur:
                clusters += el(0x1F43B675, uint(0xE7, cur_ms) + cur)
            cur, cur_ms = b'', ms
        cur += el(0xA3, size_field(1) + struct.pack('>hB', ms - cur_ms, 0x80) + data)
        pos += n
    clusters += el(0x1F43B675, uint(0xE7, cur_ms) + cur)
    def simple(name, value):
        return el(0x67C8, string(0x45A3, name) + string(0x4487, value))
    tags = el(0x1254C367, el(0x7373, el(0x63C0, uint(0x68CA, 50)) + simple('TITLE', ALBUM) + simple('ARTIST', ARTIST)) +
              el(0x7373, el(0x63C0, uint(0x68CA, 30)) + simple('TITLE', TITLE)))
    attachments = el(0x1941A469, el(0x61A7, string(0x466E, 'cover.jpg') + string(0x4660, 'image/jpeg') +
                                    el(0x465C, jpeg) + uint(0x46AE, 1)))
    def seekhead(positions):
        return el(0x114D9B74, b''.join(el(0x4DBB, el(0x53AB, i.to_bytes(4, 'big')) + uint(0x53AC, p, 8))
                                       for i, p in positions))
    ids = [0x1549A966, 0x1654AE6B, 0x1254C367, 0x1941A469]
    head = len(seekhead([(i, 0) for i in ids]))  # fixed-width positions: the size doesn't change
    order = [info, tracks, clusters, tags, attachments]
    offsets, p = {}, head
    for part in order:
        offsets[id(part)] = p
        p += len(part)
    sh = seekhead([(0x1549A966, offsets[id(info)]), (0x1654AE6B, offsets[id(tracks)]),
                   (0x1254C367, offsets[id(tags)]), (0x1941A469, offsets[id(attachments)])])
    header = el(0x1A45DFA3, uint(0x4286, 1) + uint(0x42F7, 1) + uint(0x42F2, 4) + uint(0x42F3, 8) +
                string(0x4282, 'matroska') + uint(0x4287, 4) + uint(0x4285, 2))
    open(dst, 'wb').write(header + el(0x18538067, sh + b''.join(order)))

# ---------------------------------------------------------------- MP3 (silent)
def mp3_frames(seconds):
    # MPEG-1 Layer III, 128 kbit/s, 44.1 kHz, stereo; side info all zero: silence.
    frame = b'\xff\xfb\x90\x00' + b'\0' * (417 - 4)
    return frame * int(seconds * RATE / 1152)

def syncsafe(n):
    return bytes([(n >> 21) & 0x7f, (n >> 14) & 0x7f, (n >> 7) & 0x7f, n & 0x7f])

def id3v23(jpeg):
    def frame(fid, body):
        return fid + struct.pack('>I', len(body)) + b'\0\0' + body
    def text(fid, s):
        return frame(fid, b'\x01' + b'\xff\xfe' + s.encode('utf-16-le') + b'\0\0')
    frames = (text(b'TIT2', TITLE) + text(b'TPE1', ARTIST) + text(b'TALB', ALBUM) +
              frame(b'APIC', b'\x00image/jpeg\0\x03Front\0' + jpeg))
    frames += b'\0' * 256  # padding
    return b'ID3\x03\x00\x00' + syncsafe(len(frames)) + frames

def unsync(b):
    out = bytearray()
    for i, c in enumerate(b):
        out.append(c)
        if c == 0xff and (i + 1 == len(b) or b[i + 1] == 0 or b[i + 1] >= 0xe0):
            out.append(0)
    return bytes(out)

def id3v24(png, other):
    def frame(fid, body):  # frame-level unsynchronisation (flag 0x0002)
        body = unsync(body)
        return fid + syncsafe(len(body)) + b'\x00\x02' + body
    def text(fid, s):
        return frame(fid, b'\x03' + s.encode() + b'\0')
    frames = (text(b'TIT2', TITLE) + text(b'TPE1', ARTIST) + text(b'TALB', ALBUM) +
              frame(b'APIC', b'\x03image/png\0\x00Other\0' + other) +  # an "other" picture first...
              frame(b'APIC', b'\x03image/png\0\x03Cover\0' + png))     # ...the front cover must win
    return b'ID3\x04\x00\x80' + syncsafe(len(frames)) + frames

def id3v1():
    def f(s):
        return s.encode('latin-1')[:30].ljust(30, b'\0')
    return b'TAG' + f('v1 title') + f('v1 artist') + f('v1 album') + b'2026' + b'\0' * 30 + b'\xff'

# ---------------------------------------------------------------- Ogg Opus (silent)
CRC = []
for i in range(256):
    c = i << 24
    for _ in range(8):
        c = ((c << 1) ^ 0x04C11DB7) if c & 0x80000000 else c << 1
    CRC.append(c & 0xffffffff)

def ogg_crc(b):
    c = 0
    for x in b:
        c = ((c << 8) & 0xffffffff) ^ CRC[(c >> 24) ^ x]
    return c

def ogg_pages(packets, serial=0x47564721):
    """packets: (bytes, granule after it). One packet may span pages."""
    pages, seq = [], 0
    for i, (pkt, granule) in enumerate(packets):
        lacing = [255] * (len(pkt) // 255) + [len(pkt) % 255]
        p = 0
        while lacing:
            segs, lacing = lacing[:255], lacing[255:]
            body = pkt[p:p + sum(segs)]
            p += len(body)
            cont = 1 if p - len(body) > 0 else 0
            flags = cont | (2 if seq == 0 else 0) | (4 if i == len(packets) - 1 and not lacing else 0)
            g = granule if not lacing else 0xffffffffffffffff
            h = b'OggS\0' + bytes([flags]) + struct.pack('<QIII', g, serial, seq, 0) + bytes([len(segs)]) + bytes(segs)
            page = bytearray(h + body)
            struct.pack_into('<I', page, 22, ogg_crc(page))
            pages.append(bytes(page))
            seq += 1
    return b''.join(pages)

def opus_tagged(dst, jpeg, seconds=12.0):
    head = b'OpusHead' + struct.pack('<BBHIhB', 1, 2, 312, 48000, 0, 0)
    pic = base64.b64encode(flac_picture(jpeg, 'image/jpeg')).decode()
    tags = b'OpusTags' + vorbis_comment(['TITLE=' + TITLE, 'ARTIST=' + ARTIST, 'ALBUM=' + ALBUM,
                                          'METADATA_BLOCK_PICTURE=' + pic])
    packets = [(head, 0), (tags, 0)]
    n = int(seconds * 50)
    for i in range(n):  # 20 ms CELT frames, empty: silence
        packets.append((bytes([0xfc]), 312 + (i + 1) * 960))
    open(dst, 'wb').write(ogg_pages(packets))

# ---------------------------------------------------------------- main
def main():
    cmd, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    j = lambda *p: os.path.join(out, *p)
    if cmd == 'synth':
        write_wav(j('music.wav'), synth())
        return
    jpeg_orange = cover((250, 150, 40), (200, 30, 110), 'JPEG')
    png_green = cover((40, 200, 120), (20, 70, 160), 'PNG')
    jpeg_red = cover((230, 40, 40), (90, 10, 40), 'JPEG')
    jpeg_teal = cover((30, 200, 210), (40, 60, 150), 'JPEG')
    jpeg_yellow = cover((245, 220, 40), (160, 120, 0), 'JPEG')
    png_purple = cover((170, 80, 240), (60, 20, 120), 'PNG')
    mp4_tagged(j('music.m4a'), j('music_tagged.m4a'), jpeg_orange)
    flac_tagged(j('music.flac'), j('music_tagged.flac'), png_green)
    mka_tagged(j('music.flac'), j('music_tagged.mka'), jpeg_red)
    open(j('music_v23.mp3'), 'wb').write(id3v23(jpeg_teal) + mp3_frames(12) + id3v1())
    open(j('music_v24.mp3'), 'wb').write(id3v24(png_purple, cover((255, 0, 0), (255, 0, 0), 'PNG', 64)) +
                                         mp3_frames(12))
    opus_tagged(j('music.opus'), jpeg_yellow)
    os.makedirs(j('folder'), exist_ok=True)
    shutil.copy(j('music.m4a'), j('folder', 'music.m4a'))
    open(j('folder', 'cover.jpg'), 'wb').write(cover((240, 240, 240), (120, 120, 130), 'JPEG'))

if __name__ == '__main__':
    main()
