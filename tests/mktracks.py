# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Matroska or MP4 files with several audio and subtitle tracks (test tool).

Usage: mktracks.py OUT.mkv|OUT.mp4 VIDEO.mp4 [options]
  --audio FILE.mp4[:LANG[:NAME[:FLAGS]]]   an audio track: FILE's first one (AAC or AC-3); repeatable
  --sub FILE[:LANG[:NAME[:FLAGS]]]         a subtitle track from an .srt, .ass or .vtt file; repeatable
                                           (MP4: .srt as 3GPP timed text, .vtt as ISO WebVTT); Matroska
                                           also: .idx (VobSub, with its .sub: S_VOBSUB, the first language)
                                           and .sup (PGS: S_HDMV/PGS, a display set a Block)
  FLAGS: any of d (default), n (not default), f (forced), z (zlib-compressed Blocks)
  --seconds S                              only the first S seconds of everything

The video is VIDEO's first video track. Matroska's subtitles are S_TEXT/UTF8,
S_TEXT/ASS (the script's header in CodecPrivate, each Block an event's
fields from ReadOrder on) and S_TEXT/WEBVTT, in BlockGroups with their
durations. MP4's tracks are written afresh around one mdat; a track's
default flag is its tkhd's enabled bit, its language mdhd's.
"""
import os, re, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mp42mkv import boxes, find, track, asc_from_esds, el, uint, sint, flt, string, size_field, ebml_id


def spec(arg):
    parts = arg.split(':')
    # a drive letter's colon belongs to the path
    if len(parts) > 1 and len(parts[0]) == 1:
        parts = [parts[0] + ':' + parts[1]] + parts[2:]
    path = parts[0]
    lang = parts[1] if len(parts) > 1 else ''
    name = parts[2] if len(parts) > 2 else ''
    flags = parts[3] if len(parts) > 3 else ''
    return dict(path=path, lang=lang, name=name, flags=flags)


# ---------------------------------------------------------------- subtitle files
def ms(t):
    t = t.strip().replace(',', '.')
    parts = t.split(':')
    sec = float(parts[-1])
    mins = int(parts[-2]) if len(parts) > 1 else 0
    hrs = int(parts[-3]) if len(parts) > 2 else 0
    return round(((hrs * 60 + mins) * 60 + sec) * 1000)


def read_srt(path):
    text = open(path, encoding='utf-8-sig').read().replace('\r\n', '\n')
    out = []
    for block in re.split(r'\n\s*\n', text.strip()):
        lines = block.split('\n')
        i = next(k for k, l in enumerate(lines) if '-->' in l)
        a, b = lines[i].split('-->')
        out.append((ms(a), ms(b.split()[0]), '\n'.join(lines[i + 1:])))
    return out


def read_vtt(path):
    text = open(path, encoding='utf-8-sig').read().replace('\r\n', '\n')
    out = []
    for block in re.split(r'\n\s*\n', text.strip())[1:]:
        lines = block.split('\n')
        k = next((k for k, l in enumerate(lines) if '-->' in l), None)
        if k is None:
            continue
        a, rest = lines[k].split('-->')
        rest = rest.split()
        out.append((ms(a), ms(rest[0]), '\n'.join(lines[k + 1:]), ' '.join(rest[1:])))
    return out


def read_ass(path):
    """The header (up to the Events' Format line) and the events as (start, end, fields after End)."""
    text = open(path, encoding='utf-8-sig').read().replace('\r\n', '\n')
    head, events, section, fmt = [], [], '', None
    for line in text.split('\n'):
        s = line.strip()
        if s.startswith('['):
            section = s.lower()
        if section == '[events]' and s.lower().startswith('format:'):
            fmt = [f.strip().lower() for f in s[7:].split(',')]
            head.append(line)
            continue
        if section == '[events]' and s.startswith('Dialogue:'):
            f = s[9:].lstrip().split(',', len(fmt) - 1)
            d = dict(zip(fmt, f))
            events.append((ms(d['start']), ms(d['end']), [d[k] for k in fmt if k not in ('start', 'end')]))
            continue
        if section != '[events]' or s.startswith('['):
            head.append(line)
    return '\n'.join(head) + '\n', events


# ---------------------------------------------------------------- Matroska
def read_vobsub(idx_path):
    """The .idx's setup lines (to the first language) and the first language's (ms, unit) from the .sub."""
    lines = open(idx_path, encoding='latin-1').read().splitlines()
    sub = open(idx_path[:-4] + '.sub', 'rb').read()
    head, units, lang = [], [], -1
    for l in lines:
        if l.lower().startswith('id:'):
            lang = int(l.split('index:')[1]) if 'index:' in l else -1
            if units:
                break
            continue
        if lang < 0 and l and not l.startswith('#'):
            head.append(l)
        if lang >= 0 and l.lower().startswith('timestamp:'):
            t, pos = l[10:].split(', filepos:')
            h, m, sec, ms = (int(x) for x in t.strip().split(':'))
            at, unit, want = int(pos, 16), b'', None
            while at + 6 <= len(sub) and (want is None or len(unit) < want):
                code = sub[at + 3]
                if code == 0xba:
                    at += 14 + (sub[at + 13] & 7)
                    continue
                n = sub[at + 4] << 8 | sub[at + 5]
                if code == 0xbd:
                    pay = sub[at + 9 + sub[at + 8]:at + 6 + n]
                    if pay[0] == 0x20 + lang:
                        unit += pay[1:]
                        if want is None and len(unit) >= 2:
                            want = unit[0] << 8 | unit[1]
                at += 6 + n
            units.append((((h * 60 + m) * 60 + sec) * 1000 + ms, unit[:want]))
    return ('\n'.join(head) + '\n').encode(), units


def read_sup(path):
    """PGS display sets: (ms, segments from the composition to the end)."""
    d = open(path, 'rb').read()
    sets, cur, at = [], None, 0
    while at + 13 <= len(d) and d[at:at + 2] == b'PG':
        pts = struct.unpack('>I', d[at + 2:at + 6])[0]
        n = d[at + 11] << 8 | d[at + 12]
        segment = d[at + 10:at + 13 + n]
        if segment[0] == 0x16:
            cur = [round(pts / 90), b'']
            sets.append(cur)
        if cur:
            cur[1] += segment
        at += 13 + n
    return [tuple(x) for x in sets]


def mkv(out, video, vdata, audios, subs, limit):
    entries, items = [], []  # items: (time ms, track, data, key, duration ms, group)
    num = 1
    codec = 'V_MPEG4/ISO/AVC' if video['codec'] in (b'avc1', b'avc3') else 'V_MPEGH/ISO/HEVC'
    ts = video['timescale']
    frame_ms = video['deltas'][0] / ts * 1000
    entries.append(el(0xAE, uint(0xD7, 1) + uint(0x73C5, 1) + uint(0x83, 1) + string(0x86, codec) +
                      el(0x63A2, video['config']) + uint(0x23E383, round(frame_ms * 1e6)) +
                      el(0xE0, uint(0xB0, video['width']) + uint(0xBA, video['height']))))
    for s in video['samples']:
        t = round(s['cts'] / ts * 1000)
        if t < limit:
            items.append((s['dts'] / ts * 1000, 1, vdata[s['off']:s['off'] + s['size']], s['key'], round(frame_ms), False, t))

    def flags_of(sp, body):
        f = sp['flags']
        if 'n' in f:
            body += uint(0x88, 0)
        if 'f' in f:
            body += uint(0x55AA, 1)
        if sp['lang']:
            body += string(0x22B59C, sp['lang'])
        if sp['name']:
            body += string(0x536E, sp['name'])
        return body

    for sp, t, data in audios:
        num += 1
        ats = t['timescale']
        if t['codec'] == b'ac-3':
            body = uint(0xD7, num) + uint(0x73C5, num) + uint(0x83, 2) + string(0x86, 'A_AC3')
            per = 1536
        else:
            body = (uint(0xD7, num) + uint(0x73C5, num) + uint(0x83, 2) + string(0x86, 'A_AAC') +
                    el(0x63A2, asc_from_esds(t['config'])))
            per = 1024
        body += el(0xE1, flt(0xB5, float(t['rate'])) + uint(0x9F, t['channels']))
        entries.append(el(0xAE, flags_of(sp, body)))
        for s in t['samples']:
            tm = round(s['cts'] / ats * 1000)
            if tm < limit:
                items.append((s['dts'] / ats * 1000, num, data[s['off']:s['off'] + s['size']], True,
                              round(per / t['rate'] * 1000), False, tm))
    for sp in subs:
        num += 1
        ext = sp['path'].lower().rsplit('.', 1)[-1]
        body = uint(0xD7, num) + uint(0x73C5, num) + uint(0x83, 0x11)
        if ext in ('idx', 'sup'):
            zipped = 'z' in sp['flags']
            if ext == 'idx':
                head, units = read_vobsub(sp['path'])
                body += string(0x86, 'S_VOBSUB') + el(0x63A2, head)
            else:
                units = read_sup(sp['path'])
                body += string(0x86, 'S_HDMV/PGS')
            if zipped:  # ContentEncodings: zlib for every frame
                body += el(0x6D80, el(0x6240, uint(0x5031, 0) + uint(0x5032, 1) + uint(0x5033, 0) +
                                      el(0x5034, uint(0x4254, 0))))
            entries.append(el(0xAE, flags_of(sp, body)))
            for a, unit in units:
                if a < limit:
                    items.append((a, num, zlib.compress(unit) if zipped else unit, True, 0, False, a))
            continue
        if ext == 'ass' or ext == 'ssa':
            head, events = read_ass(sp['path'])
            body += string(0x86, 'S_TEXT/ASS' if ext == 'ass' else 'S_TEXT/SSA') + el(0x63A2, head.encode())
            evs = [(a, b, (str(k) + ',' + ','.join(f)).encode()) for k, (a, b, f) in enumerate(events)]
        elif ext == 'vtt':
            body += string(0x86, 'S_TEXT/WEBVTT')
            evs = [(a, b, t.encode()) for a, b, t, _ in read_vtt(sp['path'])]
        else:
            body += string(0x86, 'S_TEXT/UTF8')
            evs = [(a, b, t.encode()) for a, b, t in read_srt(sp['path'])]
        entries.append(el(0xAE, flags_of(sp, body)))
        for a, b, d in evs:
            if a < limit:
                items.append((a, num, d, True, b - a, True, a))
    items.sort(key=lambda x: (x[0], x[1]))
    duration = max(i[6] + i[4] for i in items)

    clusters, cues, cur = [], [], None
    for _, n, data, key, dur, group, pts in items:
        if cur is None or (n == 1 and key and pts - cur[0] >= 1000) or pts - cur[0] > 30000 or pts - cur[0] < -30000:
            cur = (pts, [])
            clusters.append(cur)
            if n == 1 and key:
                cues.append((pts, len(clusters) - 1))
        rel = pts - cur[0]
        if group:
            cur[1].append(el(0xA0, el(0xA1, size_field(n) + struct.pack('>hB', rel, 0) + data) + uint(0x9B, max(dur, 0))))
        else:
            cur[1].append(el(0xA3, size_field(n) + struct.pack('>hB', rel, 0x80 if key else 0) + data))
    info = el(0x1549A966, uint(0x2AD7B1, 1000000) + string(0x4D80, 'mktracks') + string(0x5741, 'mktracks') +
              flt(0x4489, float(duration)))
    tracks_el = el(0x1654AE6B, b''.join(entries))
    cluster_els = [el(0x1F43B675, uint(0xE7, c[0]) + b''.join(c[1])) for c in clusters]

    def seekhead(info_pos, tracks_pos, cues_pos):
        def seek(i, p):
            return el(0x4DBB, el(0x53AB, ebml_id(i)) + uint(0x53AC, p, 8))
        return el(0x114D9B74, seek(0x1549A966, info_pos) + seek(0x1654AE6B, tracks_pos) + seek(0x1C53BB6B, cues_pos))
    sh = len(seekhead(0, 0, 0))
    pos = sh + len(info) + len(tracks_el)
    cpos = []
    for c in cluster_els:
        cpos.append(pos)
        pos += len(c)
    cues_el = el(0x1C53BB6B, b''.join(el(0xBB, uint(0xB3, t) + el(0xB7, uint(0xF7, 1) + uint(0xF1, cpos[ci])))
                                      for t, ci in cues))
    body = seekhead(sh, sh + len(info), pos) + info + tracks_el + b''.join(cluster_els) + cues_el
    header = el(0x1A45DFA3, uint(0x4286, 1) + uint(0x42F7, 1) + uint(0x42F2, 4) + uint(0x42F3, 8) +
                string(0x4282, 'matroska') + uint(0x4287, 4) + uint(0x4285, 2))
    open(out, 'wb').write(header + el(0x18538067, body))
    print('%d tracks, %d clusters, %d ms' % (num, len(clusters), duration))


# ---------------------------------------------------------------- MP4
def box(typ, payload):
    return struct.pack('>I4s', 8 + len(payload), typ) + payload


def full(typ, version, flags, payload):
    return box(typ, struct.pack('>I', version << 24 | flags) + payload)


def lang_code(lang):
    lang = (lang or 'und')[:3]
    v = 0
    for c in lang:
        v = v << 5 | (ord(c) - 0x60) & 31
    return v


def raw(d, s, e):
    """A box's bytes, header included, from its body's span."""
    i = s - 8
    if struct.unpack('>I', d[i:i + 4])[0] == 1:
        i = s - 16
    return d[i:e]


def mp4_track(d, s, e, tid, enabled, lang, limit, payload, mdat_at):
    """A trak from a source trak: its samples (those before limit) moved into the new mdat."""
    t = track(d, s, e)
    ts = t['timescale']
    smp = [x for x in t['samples'] if x['cts'] / ts * 1000 < limit]
    offs = []
    for x in smp:
        offs.append(len(payload))
        payload += d[x['off']:x['off'] + x['size']]
    tk = find(d, s, e, [b'tkhd'])
    tkhd = bytearray(raw(d, *tk))
    v = tkhd[8]
    tkhd[9:12] = struct.pack('>I', (1 if enabled else 0) | 2)[1:]
    struct.pack_into('>I', tkhd, 8 + 4 + (16 if v == 1 else 8), tid)
    mdia = find(d, s, e, [b'mdia'])
    mdhd = bytearray(raw(d, *find(d, mdia[0], mdia[1], [b'mdhd'])))
    mv = mdhd[8]
    if lang:
        struct.pack_into('>H', mdhd, 8 + 4 + (28 if mv == 1 else 16), lang_code(lang))
    hdlr = raw(d, *find(d, mdia[0], mdia[1], [b'hdlr']))
    minf = find(d, mdia[0], mdia[1], [b'minf'])
    minf_rest = b''.join(raw(d, a, b) for typ, a, b in boxes(d, minf[0], minf[1]) if typ != b'stbl')
    stbl = find(d, minf[0], minf[1], [b'stbl'])
    stsd = raw(d, *find(d, stbl[0], stbl[1], [b'stsd']))
    tables = sample_tables(smp, offs, mdat_at)
    edts = find(d, s, e, [b'edts'])
    trak = box(b'trak', bytes(tkhd) + (raw(d, *edts) if edts else b'') +
               box(b'mdia', bytes(mdhd) + hdlr + box(b'minf', minf_rest + box(b'stbl', stsd + tables))))
    return trak, payload


def sample_tables(smp, offs, mdat_at):
    stts, prev = [], None
    for i, x in enumerate(smp):
        delta = smp[i + 1]['dts'] - x['dts'] if i + 1 < len(smp) else x.get('dur', stts[-1][1] if stts else 1)
        if stts and stts[-1][1] == delta:
            stts[-1][0] += 1
        else:
            stts.append([1, delta])
    out = full(b'stts', 0, 0, struct.pack('>I', len(stts)) + b''.join(struct.pack('>II', c, d) for c, d in stts))
    if any(x['cts'] != x['dts'] for x in smp):
        out += full(b'ctts', 0, 0, struct.pack('>I', len(smp)) +
                    b''.join(struct.pack('>II', 1, x['cts'] - x['dts']) for x in smp))
    if not all(x['key'] for x in smp):
        keys = [i + 1 for i, x in enumerate(smp) if x['key']]
        out += full(b'stss', 0, 0, struct.pack('>I', len(keys)) + b''.join(struct.pack('>I', k) for k in keys))
    out += full(b'stsc', 0, 0, struct.pack('>IIII', 1, 1, 1, 1))
    out += full(b'stsz', 0, 0, struct.pack('>II', 0, len(smp)) + b''.join(struct.pack('>I', x['size']) for x in smp))
    out += full(b'co64', 0, 0, struct.pack('>I', len(smp)) + b''.join(struct.pack('>Q', mdat_at + o) for o in offs))
    return out


def tx3g_entry():
    style = struct.pack('>HHHBB4B', 0, 0, 1, 0, 18, 255, 255, 255, 255)
    ftab = box(b'ftab', struct.pack('>HHB', 1, 1, 5) + b'Arial')
    return box(b'tx3g', bytes(6) + struct.pack('>HIbb4B4h', 1, 0, 1, -1, 0, 0, 0, 0, 0, 0, 0, 0) + style + ftab)


def tx3g_sample(text):
    """The text; SRT's <b>, <i>, <u> and <font color> spans as styl's runs (by character), other tags dropped."""
    text = re.sub(r'\{\\[^}]*\}', '', text)
    runs, plain, i = [], '', 0
    for m in re.finditer(r'<(/?)([a-z]+)([^>]*)>', text):
        plain += text[i:m.start()]
        i = m.end()
        tag = m.group(2)
        if tag not in ('b', 'i', 'u', 'font'):
            continue
        if not m.group(1):
            face = {'b': 1, 'i': 2, 'u': 4}.get(tag, 0)
            c = re.search(r'#([0-9a-fA-F]{6})', m.group(3))
            rgba = (int(c.group(1), 16) << 8 | 255) if c else 0xffffffff
            runs.append([len(plain), None, face, rgba])
        else:
            for r in reversed(runs):
                if r[1] is None:
                    r[1] = len(plain)
                    break
    plain += text[i:]
    data = plain.encode()
    out = struct.pack('>H', len(data)) + data
    runs = [r for r in runs if r[1] is not None]
    if runs:
        out += box(b'styl', struct.pack('>H', len(runs)) + b''.join(
            struct.pack('>HHHBBI', a, b, 1, f, 18, rgba) for a, b, f, rgba in runs))
    return out


def wvtt_sample(cues):
    if not cues:
        return box(b'vtte', b'')
    out = b''
    for text, settings in cues:
        inner = box(b'payl', text.encode())
        if settings:
            inner = box(b'sttg', settings.encode()) + inner
        out += box(b'vttc', inner)
    return out


def text_trak(sp, tid, limit, payload, mdat_at):
    ext = sp['path'].lower().rsplit('.', 1)[-1]
    if ext == 'vtt':
        cues = [(a, b, t, st) for a, b, t, st in read_vtt(sp['path']) if a < limit]
        entry = box(b'wvtt', bytes(6) + struct.pack('>H', 1) + box(b'vttC', b'WEBVTT'))
    else:
        cues = [(a, b, t, '') for a, b, t in read_srt(sp['path']) if a < limit]
        entry = tx3g_entry()
    # samples: the gaps empty, each cue its own (cues mustn't overlap here)
    smp, offs, t = [], [], 0
    for a, b, text, st in cues:
        if a > t:
            offs.append(len(payload))
            data = struct.pack('>H', 0) if ext != 'vtt' else wvtt_sample([])
            payload += data
            smp.append(dict(dts=t, cts=t, size=len(data), key=True))
        offs.append(len(payload))
        data = tx3g_sample(text) if ext != 'vtt' else wvtt_sample([(text, st)])
        payload += data
        smp.append(dict(dts=a, cts=a, size=len(data), key=True, dur=b - a))
        t = b
    smp_tables = sample_tables(smp, offs, mdat_at)
    dur = t
    tkhd = full(b'tkhd', 0, (1 if 'n' not in sp['flags'] else 0) | 2,
                struct.pack('>IIIII', 0, 0, tid, 0, dur) + bytes(8) + struct.pack('>hhhH', 0, 0, 0, 0) +
                struct.pack('>9I', 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000) + struct.pack('>II', 0, 0))
    mdhd = full(b'mdhd', 0, 0, struct.pack('>IIIIHH', 0, 0, 1000, dur, lang_code(sp['lang']), 0))
    hdlr = full(b'hdlr', 0, 0, struct.pack('>I4s', 0, b'sbtl' if ext != 'vtt' else b'subt') + bytes(12) + b'Subtitles\0')
    dinf = box(b'dinf', full(b'dref', 0, 0, struct.pack('>I', 1) + full(b'url ', 0, 1, b'')))
    stsd = full(b'stsd', 0, 0, struct.pack('>I', 1) + entry)
    trak = box(b'trak', tkhd + box(b'mdia', mdhd + hdlr + box(b'minf', full(b'nmhd', 0, 0, b'') + dinf +
                                                                       box(b'stbl', stsd + smp_tables))))
    return trak, payload


def mp4(out, vpath, audios, subs, limit):
    def build(mdat_at):
        payload = b''
        d = open(vpath, 'rb').read()
        mv = find(d, 0, len(d), [b'moov'])
        traks = []
        vt = next((s, e) for typ, s, e in boxes(d, mv[0], mv[1]) if typ == b'trak' and track(d, s, e)['handler'] == b'vide')
        tr, payload = mp4_track(d, vt[0], vt[1], 1, True, '', limit, payload, mdat_at)
        traks.append(tr)
        mvhd = bytearray(raw(d, *find(d, mv[0], mv[1], [b'mvhd'])))
        tid = 1
        for k, sp in enumerate(audios):
            a = open(sp['path'], 'rb').read()
            am = find(a, 0, len(a), [b'moov'])
            at = next((s, e) for typ, s, e in boxes(a, am[0], am[1]) if typ == b'trak' and track(a, s, e)['handler'] == b'soun')
            tid += 1
            enabled = 'n' not in sp['flags'] and (k == 0 or 'd' in sp['flags'])
            tr, payload = mp4_track(a, at[0], at[1], tid, enabled, sp['lang'], limit, payload, mdat_at)
            traks.append(tr)
        for sp in subs:
            tid += 1
            tr, payload = text_trak(sp, tid, limit, payload, mdat_at)
            traks.append(tr)
        struct.pack_into('>I', mvhd, len(mvhd) - 4, tid + 1)  # next_track_ID
        moov = box(b'moov', bytes(mvhd) + b''.join(traks))
        return moov, payload
    ftyp = box(b'ftyp', b'isom' + struct.pack('>I', 512) + b'isomiso2mp41')
    moov, payload = build(0)
    at = len(ftyp) + len(moov) + 16
    moov, payload = build(at)
    assert len(ftyp) + len(moov) + 16 == at
    mdat = struct.pack('>I4sQ', 1, b'mdat', 16 + len(payload)) + payload
    open(out, 'wb').write(ftyp + moov + mdat)
    print('%d tracks, %d bytes' % (1 + len(audios) + len(subs), len(ftyp) + len(moov) + len(mdat)))


def main():
    a = sys.argv[1:]
    out, vpath = a[0], a[1]
    audios = [spec(a[i + 1]) for i in range(len(a)) if a[i] == '--audio']
    subs = [spec(a[i + 1]) for i in range(len(a)) if a[i] == '--sub']
    limit = float(a[a.index('--seconds') + 1]) * 1000 if '--seconds' in a else 1e18
    if out.lower().endswith('.mp4'):
        mp4(out, vpath, audios, subs, limit)
        return
    d = open(vpath, 'rb').read()
    mv = find(d, 0, len(d), [b'moov'])
    video = next(t for t in (track(d, s, e) for typ, s, e in boxes(d, mv[0], mv[1]) if typ == b'trak')
                 if t['handler'] == b'vide')
    al = []
    for sp in audios:
        x = open(sp['path'], 'rb').read()
        m = find(x, 0, len(x), [b'moov'])
        t = next(t for t in (track(x, s, e) for typ, s, e in boxes(x, m[0], m[1]) if typ == b'trak')
                 if t['handler'] == b'soun')
        al.append((sp, t, x))
    mkv(out, video, d, al, subs, limit)


if __name__ == '__main__':
    main()
