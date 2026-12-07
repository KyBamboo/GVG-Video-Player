# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Write FLV files (test tool), from Adobe's FLV specification (10.1) and Enhanced RTMP: windows has no FLV writer.

Video from an MP4 (H.264 or HEVC) or an IVF (AV1 or VP9, Enhanced RTMP's av01 / vp09); sound from an MP4 (AAC),
an MP3 file's frames or a WAV's 16-bit samples. Tags go in decode order, sound and video interleaved by time, each
with the PreviousTagSize after it, and onMetaData first (duration, size, frame rate and, unless --no-index, the
keyframe index: times and filepositions).

Usage: mp42flv.py OUT.flv [options]
  --video FILE       an MP4 (H.264 or HEVC) or IVF (AV1, VP9)
  --join FILE.mp4    then this MP4's video (its own configuration record mid-stream: a change of size, say)
  --audio FILE       an MP4 (AAC), an .mp3 or a .wav (16-bit)
  --enhanced         H.264 and HEVC in Enhanced RTMP's form (avc1, hvc1) rather than FLV's codecs 7 and 12
  --no-meta          no onMetaData at all
  --no-index         onMetaData without the keyframe index
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
from mp42mkv import boxes, find, track, asc_from_esds


def mp4_tracks(path):
    d = open(path, 'rb').read()
    moov = find(d, 0, len(d), [b'moov'])
    return d, [track(d, s, e) for typ, s, e in boxes(d, moov[0], moov[1]) if typ == b'trak']


def tag(kind, ms, data):
    return (bytes([kind]) + len(data).to_bytes(3, 'big') + (ms & 0xffffff).to_bytes(3, 'big') + bytes([ms >> 24 & 0xff])
            + b'\0\0\0' + data + struct.pack('>I', 11 + len(data)))


def si24(v):
    return (v & 0xffffff).to_bytes(3, 'big')


def mp4_video(path, enhanced, start_ms=0):
    """[(dts_ms, data, key)] for an MP4's H.264/HEVC track: its configuration record, then the frames."""
    d, tracks = mp4_tracks(path)
    t = next(t for t in tracks if t['handler'] == b'vide')
    hevc = t['codec'] in (b'hvc1', b'hev1')
    ts = t['timescale']
    shift = max([0] + [s['dts'] - s['cts'] for s in t['samples']])  # presentation never before decoding
    out = []
    cc = b'hvc1' if hevc else b'avc1'
    if enhanced: # (not a key frame for the index: a configuration record)
        out.append((start_ms, bytes([0x80 | 1 << 4 | 0]) + cc + t['config'], False))
    else:
        out.append((start_ms, bytes([0x10 | (12 if hevc else 7), 0]) + si24(0) + t['config'], False))
    for s in t['samples']:
        dts = start_ms + s['dts'] * 1000 // ts
        cts = start_ms + (s['cts'] + shift) * 1000 // ts - dts
        raw = d[s['off']:s['off'] + s['size']]
        ftype = 1 if s['key'] else 2
        if enhanced: # composition time only where there is one (CodedFramesX otherwise)
            head = bytes([0x80 | ftype << 4 | 1]) + cc + si24(cts) if cts else bytes([0x80 | ftype << 4 | 3]) + cc
        else:
            head = bytes([ftype << 4 | (12 if hevc else 7), 1]) + si24(cts)
        out.append((dts, head + raw, s['key']))
    end = start_ms + (t['samples'][-1]['dts'] + (t['samples'][-1]['dts'] - t['samples'][-2]['dts'])) * 1000 // ts
    return out, end


def obus(tu):
    """The OBU types in an AV1 temporal unit."""
    i, types = 0, []
    while i < len(tu):
        h = tu[i]
        typ, ext, has_size = h >> 3 & 15, h >> 2 & 1, h >> 1 & 1
        i += 1 + ext
        size = len(tu) - i
        if has_size:
            size, shift = 0, 0
            while True:
                b = tu[i]
                i += 1
                size |= (b & 127) << shift
                shift += 7
                if not b & 128:
                    break
        types.append(typ)
        i += size
    return types


def vp9_key(frame):
    """A VP9 frame's frame_type (0: key), after frame_marker, the profile (and profile 3's reserved bit) and
    show_existing_frame."""
    bits = ''.join(format(b, '08b') for b in frame[:2])
    profile = int(bits[2]) | int(bits[3]) << 1
    i = 5 if profile == 3 else 4
    return bits[i] == '0' and bits[i + 1] == '0'


def ivf_video(path):
    d = open(path, 'rb').read()
    cc, w, h, rate, scale = d[8:12], *struct.unpack('<HHII', d[12:24])
    av1 = cc == b'AV01'
    fourcc = b'av01' if av1 else b'vp09'
    # (an av1C of the four fixed bytes alone: the sequence header comes in the stream)
    out = [(0, bytes([0x80 | 1 << 4 | 0]) + fourcc + (b'\x81\x00\x0c\x00' if av1 else b''), False)]
    i = 32
    while i + 12 <= len(d):
        n, pts = struct.unpack('<IQ', d[i:i + 12])
        frame = d[i + 12:i + 12 + n]
        i += 12 + n
        key = 1 in obus(frame) if av1 else vp9_key(frame)
        ms = pts * scale * 1000 // rate
        out.append((ms, bytes([0x80 | (1 if key else 2) << 4 | 1]) + fourcc + frame, key))
    return out, out[-1][0] + scale * 1000 // rate, w, h, rate / scale


def aac_audio(path):
    d, tracks = mp4_tracks(path)
    t = next(t for t in tracks if t['handler'] == b'soun')
    asc = asc_from_esds(t['config'])
    out = [(0, b'\xaf\x00' + asc, True)]
    for s in t['samples']:
        out.append((s['cts'] * 1000 // t['timescale'], b'\xaf\x01' + d[s['off']:s['off'] + s['size']], True))
    return out


def mp3_audio(path):
    d = open(path, 'rb').read()
    i = 0
    if d[:3] == b'ID3':
        i = 10 + (d[6] << 21 | d[7] << 14 | d[8] << 7 | d[9])
    rates = {3: (44100, 48000, 32000), 2: (22050, 24000, 16000), 0: (11025, 12000, 8000)}
    kbps = {1: (0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320),
            2: (0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160)}
    out, samples = [], 0
    while i + 4 <= len(d):
        if d[i] != 0xff or d[i + 1] & 0xe0 != 0xe0:
            i += 1
            continue
        ver = d[i + 1] >> 3 & 3  # 3: MPEG-1, 2: MPEG-2, 0: 2.5
        layer, bri, sri, pad = d[i + 1] >> 1 & 3, d[i + 2] >> 4, d[i + 2] >> 2 & 3, d[i + 2] >> 1 & 1
        if layer != 1 or ver == 1 or bri in (0, 15) or sri == 3:
            i += 1
            continue
        sr = rates[ver][sri]
        per = 1152 if ver == 3 else 576
        size = (144 if ver == 3 else 72) * kbps[1 if ver == 3 else 2][bri] * 1000 // sr + pad
        frame = d[i:i + size]
        if len(frame) < size:
            break
        stereo = (d[i + 3] >> 6) != 3
        out.append((samples * 1000 // sr, bytes([2 << 4 | 3 << 2 | 2 | int(stereo)]) + frame, True))
        samples += per
        i += size
    return out


def wav_audio(path):
    d = open(path, 'rb').read()
    i, fmt, data = 12, None, None
    while i + 8 <= len(d):
        cid, n = d[i:i + 4], struct.unpack('<I', d[i + 4:i + 8])[0]
        if cid == b'fmt ':
            fmt = struct.unpack('<HHIIHH', d[i + 8:i + 24])
        elif cid == b'data':
            data = d[i + 8:i + 8 + n]
        i += 8 + n + (n & 1)
    tag_, ch, rate, _, align, bits = fmt
    assert tag_ == 1 and bits == 16 and ch <= 2 and rate in (5512, 11025, 22050, 44100), 'a 16-bit WAV at an FLV rate'
    head = bytes([3 << 4 | (5512, 11025, 22050, 44100).index(rate) << 2 | 2 | (ch == 2)])
    step = 1024 * align
    return [(k // align * 1000 // rate, head + data[k:k + step], True) for k in range(0, len(data), step)]


def amf(v):
    if isinstance(v, bool):
        return b'\x01' + bytes([v])
    if isinstance(v, (int, float)):
        return b'\x00' + struct.pack('>d', v)
    if isinstance(v, str):
        return b'\x02' + struct.pack('>H', len(v)) + v.encode()
    if isinstance(v, list):
        return b'\x0a' + struct.pack('>I', len(v)) + b''.join(amf(x) for x in v)
    return b'\x03' + pairs(v) + b'\x00\x00\x09'


def pairs(d):
    return b''.join(struct.pack('>H', len(k)) + k.encode() + amf(v) for k, v in d.items())


def main():
    args = sys.argv[1:]
    out_path = args.pop(0)
    opt = lambda name: args[args.index(name) + 1] if name in args else None
    enhanced, no_meta, no_index = '--enhanced' in args, '--no-meta' in args, '--no-index' in args
    video, audio, w, h, fps, end = [], [], 0, 0, 0, 0
    if opt('--video'):
        v = opt('--video')
        if v.lower().endswith('.ivf'):
            video, end, w, h, fps = ivf_video(v)
        else:
            video, end = mp4_video(v, enhanced)
            fps = 30
        if opt('--join'):
            more, end = mp4_video(opt('--join'), enhanced, start_ms=end)
            video += more
    a = opt('--audio')
    if a:
        audio = mp3_audio(a) if a.lower().endswith('.mp3') else wav_audio(a) if a.lower().endswith('.wav') else aac_audio(a)
    # decode order, sound and video interleaved (a configuration record before the frames of its time)
    tags = sorted([(ms, 9, data, key) for ms, data, key in video] + [(ms, 8, data, key) for ms, data, key in audio],
                  key=lambda x: (x[0], x[1] == 9))
    duration = max([end / 1000] + [t[0] / 1000 for t in tags])
    head = b'FLV\x01' + bytes([(1 if video else 0) | (4 if audio else 0)]) + struct.pack('>I', 9) + b'\0\0\0\0'
    body = [tag(kind, ms, data) for ms, kind, data, key in tags]

    def meta(positions):
        m = {'duration': duration, 'width': w, 'height': h, 'framerate': fps, 'encoder': 'mp42flv.py'}
        if not no_index and video:
            m['keyframes'] = {'times': [t[0] / 1000 for t in tags if t[1] == 9 and t[3]], 'filepositions': positions}
        data = b'\x02' + struct.pack('>H', 10) + b'onMetaData' + b'\x08' + struct.pack('>I', len(m)) + pairs(m) + b'\x00\x00\x09'
        return tag(18, 0, data)

    if no_meta:
        out = head + b''.join(body)
    else:
        count = sum(1 for t in tags if t[1] == 9 and t[3])
        first = meta([0.0] * count)  # (numbers have one size: the positions don't change it)
        pos, positions = len(head) + len(first), []
        for (ms, kind, data, key), b in zip(tags, body):
            if kind == 9 and key:
                positions.append(float(pos))
            pos += len(b)
        out = head + meta(positions) + b''.join(body)
    open(out_path, 'wb').write(out)
    print('%s: %d video and %d sound tags, %.3f s' % (out_path, len(video), len(audio), duration))


if __name__ == '__main__':
    main()
