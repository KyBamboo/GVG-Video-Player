# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Picture subtitles for tests\\run_tests.ps1: DVD subpicture units (VobSub .idx/.sub) and PGS (.sup).

Usage: picsubs.py OUT_DIR [WIDTH HEIGHT]

Writes OUT_DIR\\vobsub.idx + vobsub.sub and OUT_DIR\\pgs.sup on a WIDTHxHEIGHT canvas (default 1280x720), each
with these events (seconds):
  1.0 - 3.0   one line
  4.0 - 6.5   two lines (PGS: two objects, the second cropped to its top half's width... see EVENTS)
  8.0 - ...   no stop of its own (VobSub: no stop command; PGS: no clearing display set): ends at 10.0
  10.0 - 11.5 the last
VobSub's .sub also has a second language (index 1), which readers that take the first one skip. The functions
are used by mkdvd.py (subpictures in the DVD's VOBs) and mktracks.py (Matroska's S_VOBSUB and S_HDMV/PGS).
"""
import os, struct, sys
from PIL import Image, ImageDraw, ImageFont

EVENTS = [(1.0, 3.0, ['Picture subtitle one']),
          (4.0, 6.5, ['Second picture, two lines', 'with an outline']),
          (8.0, None, ['Third: no stop of its own']),
          (10.0, 11.5, ['The last picture'])]
OTHER = [(2.0, 5.0, ['Zweite Sprache'])]  # VobSub's second language


def font(size):
    for f in (r'C:\Windows\Fonts\arialbd.ttf', r'C:\Windows\Fonts\arial.ttf'):
        if os.path.exists(f):
            return ImageFont.truetype(f, size)
    return ImageFont.load_default()


def render(lines, width, height, size=None):
    """The lines, bottom-centred on the canvas: (x, y, image 'L' of 0 / 128 outline / 255 text) per line."""
    size = size or max(16, height // 18)
    f = font(size)
    out, y = [], height - height // 12
    for text in reversed(lines):
        l, t, r, b = f.getbbox(text, stroke_width=3)
        w, h = r - l + 4, b - t + 4
        img = Image.new('L', (w, h), 0)
        ImageDraw.Draw(img).text((2 - l, 2 - t), text, font=f, fill=255, stroke_width=3, stroke_fill=128)
        y -= h + size // 4
        out.append(((width - w) // 2, y, img))
    return list(reversed(out))


def four_colours(img):
    """0 background, 1 text, 2 outline, 3 the edge between them."""
    px = img.load()
    w, h = img.size
    rows = []
    for j in range(h):
        row = []
        for i in range(w):
            v = px[i, j]
            row.append(0 if v < 40 else 2 if v < 150 else 3 if v < 215 else 1)
        rows.append(row)
    return rows


# ---------------------------------------------------------------- DVD subpicture units
class Nibbles:
    def __init__(self):
        self.n = []

    def put(self, v, count):
        for k in range(count - 1, -1, -1):
            self.n.append(v >> (4 * k) & 15)

    def align(self):
        if len(self.n) & 1:
            self.n.append(0)

    def bytes(self):
        return bytes(self.n[i] << 4 | self.n[i + 1] for i in range(0, len(self.n), 2))


def spu_line(nb, row):
    i, w = 0, len(row)
    while i < w:
        c, j = row[i], i
        while j < w and row[j] == c and j - i < 255:
            j += 1
        run = j - i
        if j == w and c == 0 and run > 3:
            nb.put(c, 4)  # to the end of the line
        elif run < 4:
            nb.put(run << 2 | c, 1)
        elif run < 16:
            nb.put(run << 2 | c, 2)
        elif run < 64:
            nb.put(run << 2 | c, 3)
        else:
            nb.put(run << 2 | c, 4)
        i = j
    nb.align()


def spu_unit(x, y, rows, duration, colours=(0, 1, 2, 3), forced=False):
    """A unit showing rows (colour numbers 0-3) at x, y; it stops after duration seconds (None: no stop)."""
    h, w = len(rows), len(rows[0])
    top, bottom = Nibbles(), Nibbles()
    for j, row in enumerate(rows):
        spu_line(top if j % 2 == 0 else bottom, row)
    tb, bb = top.bytes(), bottom.bytes()
    off_top = 4
    off_bottom = off_top + len(tb)
    seq1 = off_bottom + len(bb)
    b, p, e1, e2 = colours
    cmds = bytes([0x00 if forced else 0x01, 0x03, e2 << 4 | e1, p << 4 | b, 0x04, 0xff, 0xf0, 0x05,
                  x >> 4, (x & 15) << 4 | (x + w - 1) >> 8, (x + w - 1) & 255,
                  y >> 4, (y & 15) << 4 | (y + h - 1) >> 8, (y + h - 1) & 255,
                  0x06]) + struct.pack('>HH', off_top, off_bottom) + b'\xff'
    seq2 = seq1 + 4 + len(cmds)
    if duration is None:
        seq = struct.pack('>HH', 0, seq1) + cmds
    else:
        seq = struct.pack('>HH', 0, seq2) + cmds + struct.pack('>HH', round(duration * 90000 / 1024), seq2) + b'\x02\xff'
    body = tb + bb + seq
    return struct.pack('>HH', 4 + len(body), seq1) + body


def spu_for(lines, width, height, duration):
    """One unit holding all the lines (their union)."""
    parts = render(lines, width, height)
    x0 = min(x for x, _, _ in parts)
    y0 = min(y for _, y, _ in parts)
    x1 = max(x + im.size[0] for x, _, im in parts)
    y1 = max(y + im.size[1] for _, y, im in parts)
    canvas = Image.new('L', (x1 - x0, y1 - y0), 0)
    for x, y, im in parts:
        canvas.paste(im, (x - x0, y - y0))
    return spu_unit(x0, y0, four_colours(canvas), duration)


PALETTE = [0x000000, 0xffffff, 0x101010, 0x808080] + [0x102030 * (i + 1) & 0xffffff for i in range(12)]


def ts_bytes(prefix, t):
    return bytes([prefix << 4 | (t >> 29 & 0xe) | 1, t >> 22 & 0xff, (t >> 14 & 0xfe) | 1, t >> 7 & 0xff, (t << 1 & 0xfe) | 1])


def pack_header(scr):
    return b'\0\0\1\xba' + bytes([0x44 | (scr >> 27 & 0x38) | (scr >> 28 & 3), scr >> 20 & 0xff,
                                  0x04 | (scr >> 12 & 0xf8) | (scr >> 13 & 3), scr >> 5 & 0xff,
                                  (scr << 3 & 0xf8) | 0x04, 0x01, 0x01, 0x89, 0xc3, 0xf8])


def spu_packets(unit, sub, pts, room=2000):
    """A unit in private stream 1 packets of sub-stream `sub`, the first with its PTS (90 kHz)."""
    out, first = [], True
    for i in range(0, len(unit), room):
        piece = bytes([sub]) + unit[i:i + room]
        hdr = bytes([0x81, 0x80, 5]) + ts_bytes(2, pts) if first else bytes([0x81, 0, 0])
        out.append(b'\0\0\1\xbd' + struct.pack('>H', len(hdr) + len(piece)) + hdr + piece)
        first = False
    return out


def write_vobsub(base, width, height):
    langs = [('en', EVENTS), ('de', OTHER)]
    sub, idx_events = bytearray(), {0: [], 1: []}
    merged = sorted([(start, li, stop, lines) for li, (_, evs) in enumerate(langs) for start, stop, lines in evs])
    for start, li, stop, lines in merged:
        unit = spu_for(lines, width, height, None if stop is None else stop - start)
        pts = round(start * 90000)
        idx_events[li].append((start, len(sub)))
        for pk in spu_packets(unit, 0x20 + li, pts):
            sub += pack_header(pts) + pk
    lines = ['# VobSub index file, v7 (do not modify this line!)', 'size: %dx%d' % (width, height), 'org: 0, 0',
             'scale: 100%, 100%', 'alpha: 100%', 'smooth: OFF', 'fadein/out: 0, 0', 'align: OFF at LEFT TOP',
             'time offset: 0', 'forced subs: OFF',
             'palette: ' + ', '.join('%06x' % c for c in PALETTE), 'custom colors: OFF, tridx: 0000, colors: 000000, 000000, 000000, 000000',
             'langidx: 0']
    for li, (lang, _) in enumerate(langs):
        lines += ['', 'id: %s, index: %d' % (lang, li)]
        for start, pos in idx_events[li]:
            ms = round(start * 1000)
            lines.append('timestamp: %02d:%02d:%02d:%03d, filepos: %09x' % (ms // 3600000, ms // 60000 % 60, ms // 1000 % 60, ms % 1000, pos))
    open(base + '.idx', 'w', newline='\r\n').write('\n'.join(lines) + '\n')
    open(base + '.sub', 'wb').write(bytes(sub))


def vobsub_track(width, height):
    """Matroska's S_VOBSUB: CodecPrivate and (start, duration or None, unit) blocks."""
    head = 'size: %dx%d\norg: 0, 0\npalette: %s\n' % (width, height, ', '.join('%06x' % c for c in PALETTE))
    blocks = [(start, None if stop is None else stop - start, spu_for(lines, width, height, None if stop is None else stop - start))
              for start, stop, lines in EVENTS]
    return head.encode(), blocks


# ---------------------------------------------------------------- PGS
def pgs_rle(rows):
    out = bytearray()
    for row in rows:
        i, w = 0, len(row)
        while i < w:
            c, j = row[i], i
            while j < w and row[j] == c and j - i < 16383:
                j += 1
            run = j - i
            if c and run <= 2:
                out += bytes([c]) * run
            elif not c:
                out += bytes([0, run]) if run < 64 else bytes([0, 0x40 | run >> 8, run & 255])
            else:
                out += bytes([0, 0x80 | run, c]) if run < 64 else bytes([0, 0xc0 | run >> 8, run & 255, c])
            i = j
        out += b'\0\0'
    return bytes(out)


def pgs_levels(img):
    """'L' (0 / 128 outline / 255 text, anti-aliased) into palette indices: 1 + 16 grey levels x 15 alphas."""
    px = img.load()
    w, h = img.size
    rows = []
    for j in range(h):
        row = []
        for i in range(w):
            v = px[i, j]
            if v < 24:
                row.append(0)
            else:
                grey = 0 if v <= 128 else min(15, (v - 128) * 16 // 128)
                alpha = min(14, v * 15 // 129) if v <= 128 else 14
                row.append(1 + grey * 15 + alpha)
        rows.append(row)
    return rows


def pgs_palette():
    entries = b''
    for grey in range(16):
        for alpha in range(15):
            y = 16 + grey * 219 // 15
            entries += bytes([1 + grey * 15 + alpha, y, 128, 128, (alpha + 1) * 255 // 15])
    return entries


def seg(kind, body):
    return bytes([kind]) + struct.pack('>H', len(body)) + body


def pgs_display_set(width, height, number, objects, epoch):
    """objects: (id, x, y, rows, crop (x, y, w, h) or None). Empty: the screen cleared."""
    comps = b''
    for oid, x, y, rows, crop in objects:
        comps += struct.pack('>HBBHH', oid, 0, 0x80 if crop else 0, x, y)
        if crop:
            comps += struct.pack('>HHHH', *crop)
    pcs = struct.pack('>HHBHBBBB', width, height, 0x10, number, 0x80 if epoch else 0, 0, 0, len(objects)) + comps
    out = [seg(0x16, pcs)]
    wins = b''.join(struct.pack('>BHHHH', k, x, y, len(rows[0]), len(rows)) for k, (oid, x, y, rows, crop) in enumerate(objects))
    out.append(seg(0x17, bytes([len(objects)]) + wins))
    if objects:
        out.append(seg(0x14, bytes([0, 0]) + pgs_palette()))
        for oid, x, y, rows, crop in objects:
            data = struct.pack('>HH', len(rows[0]), len(rows)) + pgs_rle(rows)
            # in pieces, as long objects are: the first with the length and size
            first, rest = data[:3000], data[3000:]
            pieces = [first] + [rest[i:i + 4000] for i in range(0, len(rest), 4000)]
            for k, piece in enumerate(pieces):
                flags = (0x80 if k == 0 else 0) | (0x40 if k == len(pieces) - 1 else 0)
                head = struct.pack('>HBB', oid, 0, flags) + (struct.pack('>I', len(data))[1:] if k == 0 else b'')
                out.append(seg(0x15, head + piece))
    out.append(seg(0x80, b''))
    return out


def pgs_sets(width, height):
    """(time, [segments]) for EVENTS: the second event's lines as two objects, its second cropped."""
    sets, number = [], 0
    for k, (start, stop, lines) in enumerate(EVENTS):
        parts = render(lines, width, height)
        objs = []
        for i, (x, y, im) in enumerate(parts):
            rows = pgs_levels(im)
            crop = None
            if k == 1 and i == 1:  # shown: its left two thirds only
                cw = len(rows[0]) * 2 // 3
                crop = (0, 0, cw, len(rows))
            objs.append((i, x, y, rows, crop))
        sets.append((start, pgs_display_set(width, height, number, objs, True)))
        number += 1
        if stop is not None:
            sets.append((stop, pgs_display_set(width, height, number, [], False)))
            number += 1
    return sets


def write_sup(path, width, height):
    out = bytearray()
    for t, segs in pgs_sets(width, height):
        pts = round(t * 90000)
        for s in segs:
            out += b'PG' + struct.pack('>II', pts, 0) + s
    open(path, 'wb').write(bytes(out))


def main():
    out = sys.argv[1]
    width = int(sys.argv[2]) if len(sys.argv) > 3 else 1280
    height = int(sys.argv[3]) if len(sys.argv) > 3 else 720
    os.makedirs(out, exist_ok=True)
    write_vobsub(os.path.join(out, 'vobsub'), width, height)
    write_sup(os.path.join(out, 'pgs.sup'), width, height)
    print('vobsub.idx/.sub and pgs.sup, %dx%d' % (width, height))


if __name__ == '__main__':
    main()
