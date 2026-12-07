# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""VC-1 (Advanced profile) in MPEG-TS and MP4: streams from Windows' encoder written into both containers, played through
GVG's demuxers and VC-1 decoder (gvg --compare FILE --yuv OUT), against Windows' decoder on the same access units: every
frame, in order.

Containers, as their standards have them (and as written here):
- MPEG-TS (ISO/IEC 13818-1 with SMPTE RP 227): stream_type 0xEA, a registration descriptor 'VC-1', PES packets of
  stream_id 0xFD with stream_id_extension 0x55, one frame each with PTS and DTS; the elementary stream with its start
  codes: a sequence header and entry point before each key frame, every frame behind its frame start code.
- M2TS (Blu-ray): the same in 192-byte packets (a 4-byte arrival time first), 'HDMV' registered, stream_type 0xEA alone.
- MP4 (ISO/IEC 14496-12 with SMPTE RP 2025): a 'vc-1' sample entry with a 'dvc1' box ending in the sequence header and
  entry point; samples the frames as ASF has them (no start codes), or ('mp4-sc') with start codes and in-band headers.

  python vc1_containers.py [--quick]      files in build\\vc1_containers
"""
import os, sys, struct, subprocess
import numpy as np
import wmvlib as W, check_streams as S, vc1_interlace as V

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
OUT = os.path.join(ROOT, 'build', 'vc1_containers')
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
SC = b'\x00\x00\x01'


def headers(priv):
    """The sequence header and entry point behind their start codes (the private data's byte before them dropped)."""
    return priv[priv.find(SC):]


def es_frames(units, keys, priv):
    """The elementary stream's frames: every frame behind its start code, key frames after the headers."""
    out = []
    for u, k in zip(units, keys):
        f = u if u.startswith(SC) else SC + b'\x0d' + u
        out.append((headers(priv) if k else b'') + f)
    return out


def timing(times, n):
    """90 kHz PTS (from the encoder's times) and DTS (the PTS in order, a frame earlier when frames are reordered)."""
    pts = [t * 9 // 1000 + 90000 for t in times[:n]]
    step = sorted(np.diff(sorted(pts)))[len(pts) // 2] if n > 1 else 3000
    reorder = any(b < a for a, b in zip(pts, pts[1:]))
    dts = [p - (step if reorder else 0) for p in sorted(pts)]
    return pts, dts, int(step)


# ---------------------------------------------------------------------------- MPEG-TS

def crc32_mpeg(data):
    crc = 0xffffffff
    for b in data:
        crc ^= b << 24
        for _ in range(8):
            crc = ((crc << 1) ^ 0x04c11db7) & 0xffffffff if crc & 0x80000000 else (crc << 1) & 0xffffffff
    return crc


def psi(table_id, ext, body):
    sec = bytes([table_id]) + struct.pack('>H', 0xb000 | (len(body) + 9)) + struct.pack('>H', ext) + b'\xc1\x00\x00' + body
    return sec + struct.pack('>I', crc32_mpeg(sec))


def ts_time(flag, t):
    return bytes([flag << 4 | ((t >> 29) & 0x0e) | 1, (t >> 22) & 0xff, ((t >> 14) & 0xfe) | 1, (t >> 7) & 0xff, ((t << 1) & 0xfe) | 1])


def write_ts(path, frames, keys, pts, dts, bluray=False):
    PMT, VID = 0x100, 0x1011
    cc = {}
    pkts = []

    def packets(pid, payload, start, pcr=None):
        """payload in transport packets: a PCR in the first one's adaptation field if given, the last one stuffed
        through its adaptation field"""
        first = True
        while first or payload:
            af = None  # the adaptation field's content (after its length byte)
            if first and pcr is not None:
                af = bytes([0x10]) + struct.pack('>IH', (pcr >> 1) & 0xffffffff, ((pcr & 1) << 15) | 0x7e00)
            cap = 184 - (1 + len(af) if af is not None else 0)
            chunk, payload = payload[:cap], payload[cap:]
            need = 184 - len(chunk)  # what the adaptation field must fill, its length byte included
            if need == 0:
                field = b''
            elif need == 1:
                field = b'\x00'
            else:
                content = af if af is not None else b'\x00'
                field = bytes([need - 1]) + content + b'\xff' * (need - 1 - len(content))
            c = cc.get(pid, 0)
            cc[pid] = (c + 1) & 15
            head = bytes([0x47, (0x40 if first and start else 0) | pid >> 8, pid & 0xff, (0x30 if field else 0x10) | c])
            pkt = head + field + chunk
            assert len(pkt) == 188, (len(pkt), len(field), len(chunk))
            pkts.append(pkt)
            first = False

    pat = psi(0x00, 1, struct.pack('>HH', 1, 0xe000 | PMT))
    prog_info = b'\x05\x04HDMV' if bluray else b''
    es_info = b'' if bluray else b'\x05\x04VC-1'
    pmt = psi(0x02, 1, struct.pack('>HH', 0xe000 | VID, 0xf000 | len(prog_info)) + prog_info +
              bytes([0xea]) + struct.pack('>HH', 0xe000 | VID, 0xf000 | len(es_info)) + es_info)
    for i, frame in enumerate(frames):  # in decode order, as the units are
        if i % 10 == 0:
            packets(0, b'\x00' + pat, True)
            packets(PMT, b'\x00' + pmt, True)
        # PTS and DTS, and the PES extension: stream_id_extension 0x55 (RP 227)
        hdr = b'\x80' + b'\xc1' + bytes([10 + 3]) + ts_time(3, pts[i]) + ts_time(1, dts[i]) + b'\x0f\x81\x55'
        pes = b'\x00\x00\x01\xfd' + struct.pack('>H', 0) + hdr + frame   # length 0: unbounded (video)
        packets(VID, pes, True, pcr=dts[i] - 4500)
    with open(path, 'wb') as f:
        for k, p in enumerate(pkts):
            if bluray:
                f.write(struct.pack('>I', (k * 1000) & 0x3fffffff))
            f.write(p)


# ---------------------------------------------------------------------------- MP4

def box(kind, *parts):
    body = b''.join(parts)
    return struct.pack('>I', 8 + len(body)) + kind + body


def full(kind, version, flags, *parts):
    return box(kind, bytes([version]) + flags.to_bytes(3, 'big'), *parts)


def write_mp4(path, samples, keys, pts, dts, step, w, h, priv):
    ts = 90000
    mdat_body = b''.join(samples)
    ftyp = box(b'ftyp', b'isom', struct.pack('>I', 512), b'isomiso2mp41')
    mdat_at = len(ftyp) + 8
    offsets, at = [], mdat_at
    for s in samples:
        offsets.append(at)
        at += len(s)
    n = len(samples)
    dur = (max(pts) - min(pts) + step)
    deltas = [dts[i + 1] - dts[i] for i in range(n - 1)] + [step]
    stts = full(b'stts', 0, 0, struct.pack('>I', n), b''.join(struct.pack('>II', 1, d) for d in deltas))
    ctts = full(b'ctts', 0, 0, struct.pack('>I', n), b''.join(struct.pack('>II', 1, pts[i] - dts[i]) for i in range(n)))
    stss = full(b'stss', 0, 0, struct.pack('>I', sum(keys)), b''.join(struct.pack('>I', i + 1) for i, k in enumerate(keys) if k))
    stsc = full(b'stsc', 0, 0, struct.pack('>IIII', 1, 1, n, 1))
    stsz = full(b'stsz', 0, 0, struct.pack('>II', 0, n), b''.join(struct.pack('>I', len(s)) for s in samples))
    stco = full(b'stco', 0, 0, struct.pack('>I', 1), struct.pack('>I', offsets[0]))
    # dvc1 (SMPTE RP 2025): profile (Advanced, 12) and level, then the decoder's specifics, a frame rate (unknown), then
    # the sequence header and entry point
    dvc1 = box(b'dvc1', bytes([12 << 4 | 2 << 1, 2 << 5, 0x0c]), b'\xff\xff\xff\xff', headers(priv))
    entry = box(b'vc-1', b'\x00' * 6, struct.pack('>H', 1), b'\x00' * 16, struct.pack('>HH', w, h),
                struct.pack('>II', 0x00480000, 0x00480000), b'\x00' * 4, struct.pack('>H', 1), b'\x00' * 32,
                struct.pack('>Hh', 0x18, -1), dvc1)
    stsd = full(b'stsd', 0, 0, struct.pack('>I', 1), entry)
    stbl = box(b'stbl', stsd, stts, ctts, stss, stsc, stsz, stco)
    minf = box(b'minf', full(b'vmhd', 0, 1, b'\x00' * 8),
               box(b'dinf', full(b'dref', 0, 0, struct.pack('>I', 1), full(b'url ', 0, 1))), stbl)
    mdia = box(b'mdia', full(b'mdhd', 0, 0, struct.pack('>IIIIHH', 0, 0, ts, dur, 0x55c4, 0)),
               full(b'hdlr', 0, 0, b'\x00' * 4, b'vide', b'\x00' * 12, b'VC-1\x00'), minf)
    matrix = struct.pack('>9I', 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000)
    tkhd = full(b'tkhd', 0, 3, struct.pack('>IIIII', 0, 0, 1, 0, dur * 1000 // ts), b'\x00' * 8, struct.pack('>hhhH', 0, 0, 0, 0),
                matrix, struct.pack('>II', w << 16, h << 16))
    edts = box(b'edts', full(b'elst', 0, 0, struct.pack('>I', 1), struct.pack('>IiI', dur * 1000 // ts, min(pts) - dts[0], 0x10000)))
    trak = box(b'trak', tkhd, edts, mdia)
    mvhd = full(b'mvhd', 0, 0, struct.pack('>IIII', 0, 0, 1000, dur * 1000 // ts), struct.pack('>IH', 0x10000, 0x100), b'\x00' * 10,
                matrix, b'\x00' * 24, struct.pack('>I', 2))
    with open(path, 'wb') as f:
        f.write(ftyp + struct.pack('>I', 8 + len(mdat_body)) + b'mdat' + mdat_body + box(b'moov', mvhd, trak))


# ---------------------------------------------------------------------------- checking

def gvg_frames(path, extra=()):
    yuv = path + '.yuv'
    if os.path.exists(yuv):
        os.remove(yuv)
    r = subprocess.run([GVG, '--compare', path, '--yuv', yuv, '--frames', '100000'] + list(extra), capture_output=True,
                       text=True, errors='replace')
    log = (r.stderr or '') + (r.stdout or '')
    frames = []
    if os.path.exists(yuv):
        data = open(yuv, 'rb').read()
        at = 0
        while at + 12 <= len(data):
            w, h, bps = struct.unpack_from('<III', data, at)
            at += 12
            cw, ch = (w + 1) // 2, (h + 1) // 2
            n = (w * h + 2 * cw * ch) * (bps & 0xffff)
            f = np.frombuffer(data[at:at + n], np.uint8)
            at += n
            frames.append((f[:w * h].reshape(h, w), f[w * h:w * h + cw * ch].reshape(ch, cw), f[w * h + cw * ch:].reshape(ch, cw)))
    return frames, log


def check(name, w, h, units, keys, times, priv):
    win, wtimes, fails, (ww, wh) = W.decode('WVC1', w, h, priv, units)
    n = len(units)
    pts, dts, step = timing(times, n)
    files = {}
    es = es_frames(units, keys, priv)
    files['ts'] = os.path.join(OUT, name + '.ts')
    write_ts(files['ts'], es, keys, pts, dts)
    files['m2ts'] = os.path.join(OUT, name + '.m2ts')
    write_ts(files['m2ts'], es, keys, pts, dts, bluray=True)
    files['mp4'] = os.path.join(OUT, name + '.mp4')
    write_mp4(files['mp4'], units, keys, pts, dts, step, w, h, priv)
    files['mp4-sc'] = os.path.join(OUT, name + '_sc.mp4')
    write_mp4(files['mp4-sc'], es, keys, pts, dts, step, w, h, priv)
    res = []
    for kind, path in files.items():
        ours, log = gvg_frames(path)
        same = sum(1 for a, b in zip(win, ours) if all(np.array_equal(a[i], b[i]) for i in range(3)))
        ok = same == len(win) == len(ours)
        res.append(ok)
        line = [l for l in log.splitlines() if 'vc1:' in l or 'error' in l.lower() or 'mpeg' in l.lower()][:2]
        # seeking: from 0.9 s in, ours must be Windows' frames from some frame on, to the end
        seek, _ = gvg_frames(path, ['--start', '0.9'])
        k = next((j for j in range(len(win)) if seek and all(np.array_equal(win[j][i], seek[0][i]) for i in range(3))), None)
        sok = k is not None and len(seek) == len(win) - k and all(
            all(np.array_equal(a[i], b[i]) for i in range(3)) for a, b in zip(win[k:], seek))
        res.append(sok)
        print('  %-26s %-6s Windows %3d frames, ours %3d, %3d the same; from 0.9 s: %s%s' % (
            name, kind, len(win), len(ours), same, 'frames %d-%d the same' % (k, len(win) - 1) if sok else
            'NOT (%d frames, first = Windows frame %s)' % (len(seek), k), '' if ok else '   ' + ' | '.join(line)), flush=True)
    return all(res)


def main():
    os.makedirs(OUT, exist_ok=True)
    quick = '--quick' in sys.argv
    n = 24 if quick else 48
    cases = []
    w, h = 320, 240
    fr = S.pan(w, h, n)
    for bf in (0, 1):
        W.clear_attrs()
        u, k, t, p = W.encode('WVC1', fr, w, h, kbps=1500, props=[W.prop(S.GOP, -1, 12), W.prop(S.BFRAMES, -1, bf)])
        cases.append(('progressive_b%d' % bf, w, h, u, k, t, p))
    if not quick:
        for coding, bf in ((2, 0), (1, 1), (2, 1)):
            u, k, t, p = V.encode(fr, w, h, 3000, coding=coding, bframes=bf, extra=[W.prop(S.GOP, -1, 12)])
            cases.append(('interlaced_c%d_b%d' % (coding, bf), w, h, u, k, t, p))
        W.clear_attrs()
    good = 0
    for c in cases:
        good += check(*c)
    print('%d of %d streams the same in every frame in all four containers' % (good, len(cases)))


if __name__ == '__main__':
    main()
