# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Motion JPEG clips in AVI (test tool): moving pictures encoded by tests\\jpeg_enc.py, a JPEG to each '00dc' chunk.

  OUTDIR\\mjpeg420.avi      4:2:0 with the Huffman tables in every frame (the Annex K ones)
  OUTDIR\\mjpeg420_nodht.avi the same frames without their tables (as AVI's Motion JPEG leaves them out)
  OUTDIR\\mjpeg422.avi      4:2:2, as cameras and capture cards write it
  OUTDIR\\mjpeg_fields.avi  interlaced: each chunk two JPEGs, the top field then the bottom one

Usage: mjpeg_clips.py OUTDIR [FRAMES]
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import jpeg_enc

W, H, FPS = 320, 240, 25


def picture(i):
    """Frame i: a gradient with a square moving across and a bar moving down."""
    rgb = bytearray()
    sx, by = 20 + i * 9 % (W - 80), 10 + i * 5 % (H - 30)
    for y in range(H):
        for x in range(W):
            if sx <= x < sx + 60 and 90 <= y < 150:
                c = (230, 60 + i * 7 % 150, 40)
            elif by <= y < by + 12:
                c = (40, 200, 230)
            else:
                c = (x * 255 // W, y * 255 // H, (x + y + i * 4) % 256)
            rgb += bytes(c)
    return bytes(rgb)


def jpeg(rgb, w, h, sampling):
    fr = jpeg_enc.build_frame(rgb, w, h, sampling, 85)
    data, _ = jpeg_enc.encode(fr, jpeg_enc.Opts(sampling=sampling, quality=85, mode='base', huff='k', jfif=False))
    return data


def strip_dht(data):
    """The JPEG without its DHT segments."""
    out, i = bytearray(data[:2]), 2
    while i + 4 <= len(data):
        m, n = data[i + 1], struct.unpack('>H', data[i + 2:i + 4])[0]
        if m == 0xDA:  # the scan and all after it
            out += data[i:]
            break
        if m != 0xC4:
            out += data[i:i + 2 + n]
        i += 2 + n
    return bytes(out)


def chunk(cid, data):
    return cid + struct.pack('<I', len(data)) + data + (b'\0' if len(data) & 1 else b'')


def avi(frames, w, h):
    movi, index, pos = bytearray(b'movi'), bytearray(), 4
    for f in frames:
        index += b'00dc' + struct.pack('<III', 0x10, pos, len(f))
        c = chunk(b'00dc', f)
        movi += c
        pos += len(c)
    big = max(len(f) for f in frames)
    avih = struct.pack('<IIIIIIIIII16x', 1000000 // FPS, big * FPS, 0, 0x10, len(frames), 0, 1, big, w, h)
    strh = b'vids' + b'MJPG' + struct.pack('<IHHIIIIIIIIhhhh', 0, 0, 0, 0, 1, FPS, 0, len(frames), big, 0xffffffff,
                                           0, 0, 0, w, h)
    strf = struct.pack('<IiiHH4sIiiII', 40, w, h, 1, 24, b'MJPG', w * h * 3, 0, 0, 0, 0)
    strl = chunk(b'LIST', b'strl' + chunk(b'strh', strh) + chunk(b'strf', strf))
    hdrl = chunk(b'LIST', b'hdrl' + chunk(b'avih', avih) + strl)
    body = b'AVI ' + hdrl + chunk(b'LIST', bytes(movi)) + chunk(b'idx1', bytes(index))
    return b'RIFF' + struct.pack('<I', len(body)) + body


def main():
    out = sys.argv[1]
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 20
    os.makedirs(out, exist_ok=True)
    pics = [picture(i) for i in range(count)]
    f420 = [jpeg(p, W, H, [(2, 2), (1, 1), (1, 1)]) for p in pics]
    open(os.path.join(out, 'mjpeg420.avi'), 'wb').write(avi(f420, W, H))
    open(os.path.join(out, 'mjpeg420_nodht.avi'), 'wb').write(avi([strip_dht(f) for f in f420], W, H))
    f422 = [jpeg(p, W, H, [(2, 1), (1, 1), (1, 1)]) for p in pics]
    open(os.path.join(out, 'mjpeg422.avi'), 'wb').write(avi(f422, W, H))
    fields = []
    for p in pics:
        rows = [p[y * W * 3:(y + 1) * W * 3] for y in range(H)]
        top, bottom = b''.join(rows[0::2]), b''.join(rows[1::2])
        fields.append(jpeg(top, W, H // 2, [(2, 1), (1, 1), (1, 1)]) + jpeg(bottom, W, H // 2, [(2, 1), (1, 1), (1, 1)]))
    open(os.path.join(out, 'mjpeg_fields.avi'), 'wb').write(avi(fields, W, H))
    for i, f in enumerate(f420[:3]):  # a few frames as still pictures, to check against
        open(os.path.join(out, 'frame%d.jpg' % i), 'wb').write(f)
    print('%d frames each: mjpeg420, mjpeg420_nodht, mjpeg422, mjpeg_fields' % count)


if __name__ == '__main__':
    main()
