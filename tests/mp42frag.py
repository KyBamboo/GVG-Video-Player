# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Rewrite an MP4 as a fragmented MP4 (test tool).

Exercises our fragment reader (ISO/IEC 14496-12 8.8): each way of saying where a run's data is, sample fields
given or taken from tfhd's or trex's defaults, first_sample_flags, trun version 1's negative composition
offsets, tfdt or none, several trafs to a track and several runs to a traf, samples left in the moov's tables,
boxes to pass over (styp, sidx, free, mfra), uncompressed audio a frame to a sample or many.

Usage: mp42frag.py IN.mp4 OUT.mp4 [options]
  --seconds S       a fragment every S seconds (default 1), at the video sample there
  --at-keys         fragments start at the video's key frames only
  --base KIND       moof (default-base-is-moof, the default), explicit (tfhd's base_data_offset), legacy (neither:
                    the moof's first traf from the moof's start, the next from where the traf before ended)
  --runs N          each traf's samples in N runs, the later ones without a data offset (they follow on)
  --interleave      the tracks' runs interleaved in the mdat, every run with its offset (with --runs)
  --split-traf      each track's samples in two trafs of the same moof
  --every-field     every sample's duration, size, flags and offset in the trun, no defaults
  --negative        trun version 1: composition offsets around zero, decode times later by as much (version 1
                    is also used wherever the source's offsets are negative)
  --no-tfdt         no tfdt: each fragment's times follow on from the one before
  --from S          decode times S seconds in, as segments picked up partway into a stream
  --keep S          the samples before the first fragment at or after S seconds left in the moov's tables
  --extras          styp and sidx before each moof, a free box, mehd, mfra at the end
  --pcm-frames N    uncompressed audio: N frames to a sample (default 1024)
  --keep-durations  the moov's durations as they were (otherwise 0, as in most fragmented files)
"""
import os, struct, sys
from fractions import Fraction
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
from mp42mkv import boxes, find, track, u32

PCM_CODECS = {b'sowt', b'twos', b'lpcm', b'in24', b'in32', b'fl32', b'fl64', b'ipcm', b'fpcm', b'raw ', b'NONE'}
CONTAINERS = {b'moov', b'trak', b'mdia', b'minf', b'edts'}
TABLES = {b'stts', b'ctts', b'stsc', b'stsz', b'stz2', b'stco', b'co64', b'stss', b'sdtp', b'sbgp', b'sgpd', b'cslg'}
SYNC, NON_SYNC = 0x02000000, 0x01010000


def box(typ, payload):
    return struct.pack('>I4s', 8 + len(payload), typ) + payload


def full(typ, version, flags, payload):
    return box(typ, struct.pack('>I', version << 24 | flags) + payload)


def pcm_bytes(d, s, e, fb):
    """An uncompressed track's frames, all of them in order, from its chunks."""
    a, b = find(d, s, e, [b'mdia', b'minf', b'stbl'])
    sz = find(d, a, b, [b'stsz'])
    total = u32(d, sz[0] + 8)
    co = find(d, a, b, [b'stco'])
    if co:
        chunks = struct.unpack('>%dI' % u32(d, co[0] + 4), d[co[0] + 8:co[0] + 8 + 4 * u32(d, co[0] + 4)])
    else:
        co = find(d, a, b, [b'co64'])
        chunks = struct.unpack('>%dQ' % u32(d, co[0] + 4), d[co[0] + 8:co[0] + 8 + 8 * u32(d, co[0] + 4)])
    sc = find(d, a, b, [b'stsc'])
    n = u32(d, sc[0] + 4)
    stsc = [struct.unpack('>III', d[sc[0] + 8 + 12 * k:sc[0] + 20 + 12 * k]) for k in range(n)]
    out, left = [], total
    for k, (first, per, _) in enumerate(stsc):
        last = stsc[k + 1][0] if k + 1 < len(stsc) else len(chunks) + 1
        for c in range(first, last):
            m = min(per, left)
            out.append(d[chunks[c - 1]:chunks[c - 1] + m * fb])
            left -= m
    return b''.join(out), total


def read_tracks(d, opts):
    mv = find(d, 0, len(d), [b'moov'])
    tracks = []
    for typ, s, e in boxes(d, mv[0], mv[1]):
        if typ != b'trak':
            continue
        t = track(d, s, e)
        th = find(d, s, e, [b'tkhd'])
        t['id'] = u32(d, th[0] + (20 if d[th[0]] == 1 else 12))
        t['has_ctts'] = find(d, s, e, [b'mdia', b'minf', b'stbl', b'ctts']) is not None
        t['pcm'] = None
        if t['codec'] in PCM_CODECS:
            stbl = find(d, s, e, [b'mdia', b'minf', b'stbl'])
            sd = find(d, stbl[0], stbl[1], [b'stsd'])
            _, es, ee = next(boxes(d, sd[0] + 8, sd[1]))
            version, = struct.unpack('>H', d[es + 8:es + 10])
            bits, = struct.unpack('>H', d[es + 18:es + 20])
            fb = u32(d, es + 36) if version == 1 else t['channels'] * bits // 8
            data, frames = pcm_bytes(d, s, e, fb)
            assert t['deltas'] == [1], 'uncompressed audio a tick to a frame only'
            n = opts['pcm_frames']
            t['pcm'] = fb
            t['samples'] = [dict(data=data[i * fb:(i + n) * fb], dts=i, cts=i, key=True) for i in range(0, frames, n)]
        else:
            for x in t['samples']:
                x['data'] = d[x['off']:x['off'] + x['size']]
        sm = t['samples']
        for i, x in enumerate(sm):
            if t['pcm']:
                x['dur'] = len(x['data']) // t['pcm']
            else:
                x['dur'] = sm[i + 1]['dts'] - x['dts'] if i + 1 < len(sm) else (sm[i]['dts'] - sm[i - 1]['dts'] if i else t['deltas'][0])
            x['cto'] = x['cts'] - x['dts']
            x['flags'] = SYNC if t['handler'] != b'vide' or x['key'] else NON_SYNC
        durs = [x['dur'] for x in sm]
        common = max(set(durs), key=durs.count)
        t['trex'] = (0, 0, 0) if opts['every_field'] else (common, 0, NON_SYNC if t['handler'] == b'vide' else SYNC)
        tracks.append(t)
    return tracks


def boundaries(tracks, opts):
    """Each fragment's start, in seconds (exact)."""
    step = Fraction(opts['seconds']).limit_denominator(1000)
    video = [t for t in tracks if t['handler'] == b'vide']
    end = max(Fraction(t['samples'][-1]['dts'] + t['samples'][-1]['dur'], t['timescale']) for t in tracks)
    out = [Fraction(0)]
    if video:
        v = video[0]
        times = [(Fraction(x['dts'], v['timescale']), x['key']) for x in v['samples']]
        want = step
        for at, key in times[1:]:
            if at >= want and (key or not opts['at_keys']):
                out.append(at)
                while want <= at:
                    want += step
    else:
        while out[-1] + step < end:
            out.append(out[-1] + step)
    return out


def tables(t, kept, at):
    """stbl's sample tables for the samples left in the moov, one chunk at `at`."""
    n = len(kept)
    if t['pcm']:  # QuickTime's way: a size of 1 for a frame
        frames = sum(x['dur'] for x in kept)
        return (full(b'stts', 0, 0, struct.pack('>III', 1 if frames else 0, frames, 1)[:4 + (8 if frames else 0)])
                + full(b'stsc', 0, 0, struct.pack('>IIII', 1, 1, frames, 1) if frames else struct.pack('>I', 0))
                + full(b'stsz', 0, 0, struct.pack('>II', 1, frames))
                + full(b'stco', 0, 0, struct.pack('>II', 1, at) if frames else struct.pack('>I', 0)))
    runs = []
    for x in kept:
        if runs and runs[-1][1] == x['dur']:
            runs[-1][0] += 1
        else:
            runs.append([1, x['dur']])
    out = full(b'stts', 0, 0, struct.pack('>I', len(runs)) + b''.join(struct.pack('>II', c, v) for c, v in runs))
    out += full(b'stsc', 0, 0, struct.pack('>IIII', 1, 1, n, 1) if n else struct.pack('>I', 0))
    out += full(b'stsz', 0, 0, struct.pack('>II', 0, n) + b''.join(struct.pack('>I', len(x['data'])) for x in kept))
    out += full(b'stco', 0, 0, struct.pack('>II', 1, at) if n else struct.pack('>I', 0))
    if t['has_ctts'] and n:
        out += full(b'ctts', 0, 0, struct.pack('>I', n) + b''.join(struct.pack('>Ii', 1, x['cto']) for x in kept))
    if t['handler'] == b'vide' and n and not all(x['key'] for x in kept):
        keys = [i + 1 for i, x in enumerate(kept) if x['key']]
        out += full(b'stss', 0, 0, struct.pack('>I', len(keys)) + b''.join(struct.pack('>I', k) for k in keys))
    return out


def zero_duration(typ, p):
    v = p[0]
    at, width = {b'mvhd': (24, 8) if v == 1 else (16, 4), b'mdhd': (24, 8) if v == 1 else (16, 4),
                 b'tkhd': (28, 8) if v == 1 else (20, 4)}[typ]
    return p[:at] + bytes(width) + p[at + width:]


def rewrite(d, s, e, tracks, kept, chunk_at, opts, mvex, ctx):
    out = b''
    for typ, cs, ce in boxes(d, s, e):
        if typ == b'mvex':
            continue
        if typ == b'trak':
            ctx['trak'] += 1
        if typ in CONTAINERS:
            out += box(typ, rewrite(d, cs, ce, tracks, kept, chunk_at, opts, mvex, ctx))
        elif typ == b'stbl':
            ti = ctx['trak']
            inner = b''.join(box(ct, d[a:b]) for ct, a, b in boxes(d, cs, ce) if ct not in TABLES)
            out += box(typ, inner + tables(tracks[ti], kept[ti], chunk_at[ti]))
        elif typ in (b'mvhd', b'mdhd', b'tkhd') and not opts['keep_durations']:
            out += box(typ, zero_duration(typ, d[cs:ce]))
        else:
            out += box(typ, d[cs:ce])
    return out


def moov_of(d, tracks, kept, chunk_at, opts):
    mvex = b''
    if opts['extras']:
        mvex += full(b'mehd', 0, 0, struct.pack('>I', 0))
    for t in tracks:
        dur, size, flags = t['trex']
        mvex += full(b'trex', 0, 0, struct.pack('>IIIII', t['id'], 1, dur, size, flags))
    mv = find(d, 0, len(d), [b'moov'])
    body = rewrite(d, mv[0], mv[1], tracks, kept, chunk_at, opts, mvex, {'trak': -1})
    return box(b'moov', body + box(b'mvex', mvex))


def traf_parts(t, samples, opts):
    """A traf's samples split into its runs."""
    n = max(1, min(opts['runs'], len(samples)))
    k, r = divmod(len(samples), n)
    runs, at = [], 0
    for i in range(n):
        m = k + (i < r)
        runs.append(samples[at:at + m])
        at += m
    return [x for x in runs if x]


def moof_of(seq, trafs, moof_pos, mdat_start, opts, layout):
    """trafs: (track, runs, tfdt); layout: each run's absolute position, (traf, run) -> pos."""
    parts = [full(b'mfhd', 0, 0, struct.pack('>I', seq))]
    prev_end = moof_pos
    for ti, (t, runs, dts) in enumerate(trafs):
        tdur, tsize, tflags = t['trex']
        every = opts['every_field']
        allx = [x for run in runs for x in run]
        flags = 0
        fields = b''
        base_kind = opts['base']
        if base_kind == 'explicit':
            flags |= 0x1
            fields += struct.pack('>Q', mdat_start)
            base = mdat_start
        elif base_kind == 'moof':
            flags |= 0x20000
            base = moof_pos
        else:
            base = moof_pos if ti == 0 else prev_end
        if every:
            flags |= 0x2
            fields += struct.pack('>I', 1)
        tr = 0x100 | 0x200 | 0x400 if every else 0
        default_flags = tflags
        if not every:
            durs = {x['dur'] for x in allx}
            if len(durs) > 1:
                tr |= 0x100
            elif durs != {tdur}:
                flags |= 0x8
                fields += struct.pack('>I', durs.pop())
            sizes = {len(x['data']) for x in allx}
            if len(sizes) > 1:
                tr |= 0x200
            else:
                flags |= 0x10
                fields += struct.pack('>I', sizes.pop())
            rest = [x['flags'] for run in runs for x in run[1:]]
            if len(set(rest)) > 1:
                tr |= 0x400
            else:
                default_flags = rest[0] if rest else runs[0][0]['flags']
                if default_flags != tflags:
                    flags |= 0x20
                    fields += struct.pack('>I', default_flags)
        if any(x['cto'] for x in allx) or (every and t['has_ctts']):
            tr |= 0x800
        body = full(b'tfhd', 0, flags, struct.pack('>I', t['id']) + fields)
        if not opts['no_tfdt']:
            body += full(b'tfdt', 1, 0, struct.pack('>Q', dts)) if not every else full(b'tfdt', 0, 0, struct.pack('>I', dts))
        for ri, run in enumerate(runs):
            pos = layout[ti, ri]
            rf = tr
            extra = b''
            # The first run of a traf gives its offset, but in legacy files a traf following straight on from
            # the one before doesn't need to; later runs follow on unless the runs are interleaved.
            offset = opts['interleave'] or (ri == 0 and not (base_kind == 'legacy' and ti > 0))
            assert offset or ri > 0 or pos == base or not mdat_start
            if offset:
                rf |= 0x1
                extra += struct.pack('>i', pos - base)
            if not (tr & 0x400) and run[0]['flags'] != default_flags:
                rf |= 0x4
                extra += struct.pack('>I', run[0]['flags'])
            v1 = opts['negative'] or any(x['cto'] < 0 for x in run)  # signed offsets
            rows = b''
            for x in run:
                if rf & 0x100:
                    rows += struct.pack('>I', x['dur'])
                if rf & 0x200:
                    rows += struct.pack('>I', len(x['data']))
                if rf & 0x400:
                    rows += struct.pack('>I', x['flags'])
                if rf & 0x800:
                    rows += struct.pack('>i' if v1 else '>I', x['cto'])
            body += full(b'trun', 1 if v1 else 0, rf, struct.pack('>I', len(run)) + extra + rows)
            prev_end = pos + sum(len(x['data']) for x in run)
        parts.append(box(b'traf', body))
    return box(b'moof', b''.join(parts))


def main():
    a = sys.argv[1:]
    src, dst = a[0], a[1]
    opts = dict(seconds='1', at_keys=False, base='moof', runs=1, interleave=False, split_traf=False, every_field=False,
                negative=False, no_tfdt=False, frm=0, keep=None, extras=False, pcm_frames=1024, keep_durations=False)
    i = 2
    while i < len(a):
        o = a[i]
        if o in ('--seconds', '--base'):
            opts[o[2:]] = a[i + 1]
            i += 1
        elif o in ('--runs', '--pcm-frames'):
            opts[o[2:].replace('-', '_')] = int(a[i + 1])
            i += 1
        elif o == '--from':
            opts['frm'] = int(a[i + 1])
            i += 1
        elif o == '--keep':
            opts['keep'] = Fraction(a[i + 1])
            i += 1
        else:
            opts[o[2:].replace('-', '_')] = True
        i += 1
    assert opts['base'] in ('moof', 'explicit', 'legacy')
    assert not (opts['keep'] is not None and (opts['negative'] or opts['frm'])), '--keep with --negative or --from'
    d = open(src, 'rb').read()
    tracks = read_tracks(d, opts)
    starts = boundaries(tracks, opts)
    first = 0
    if opts['keep'] is not None:
        first = next((k for k, b in enumerate(starts) if b >= opts['keep']), len(starts))
    # each track's samples to the fragment its decode time falls in
    frags = [[[] for _ in tracks] for _ in starts]
    kept = [[] for _ in tracks]
    for ti, t in enumerate(tracks):
        k = 0
        for x in t['samples']:
            at = Fraction(x['dts'], t['timescale'])
            while k + 1 < len(starts) and at >= starts[k + 1]:
                k += 1
            (kept[ti] if k < first else frags[k][ti]).append(x)
        if opts['negative']:  # composition offsets around the first's, decode times that much later
            shift = t['samples'][0]['cto']
            for x in t['samples']:
                x['cto'] -= shift
                x['dts'] += shift
        for x in t['samples']:
            x['dts'] += opts['frm'] * t['timescale']

    ftyp = box(b'ftyp', d[find(d, 0, len(d), [b'ftyp'])[0]:find(d, 0, len(d), [b'ftyp'])[1]])
    free = box(b'free', bytes(64)) if opts['extras'] else b''
    # the moov's size doesn't depend on its chunk offsets: build it once to know where its mdat goes
    moov = moov_of(d, tracks, kept, [0] * len(tracks), opts)
    pos = len(ftyp) + len(moov) + len(free) + 8
    chunk_at, kept_data = [], b''
    for ti in range(len(tracks)):
        chunk_at.append(pos + len(kept_data))
        kept_data += b''.join(x['data'] for x in kept[ti])
    moov = moov_of(d, tracks, kept, chunk_at, opts)
    out = [ftyp, moov, free]
    if kept_data:
        out.append(box(b'mdat', kept_data))
    at = sum(len(x) for x in out)
    seq = 0
    offsets = []
    for k in range(first, len(starts)):
        trafs = []
        order = []
        for half in range(2 if opts['split_traf'] else 1):
            for ti, t in enumerate(tracks):
                sm = frags[k][ti]
                if opts['split_traf']:
                    sm = sm[:len(sm) // 2] if half == 0 else sm[len(sm) // 2:]
                if not sm:
                    continue
                trafs.append((t, traf_parts(t, sm, opts), sm[0]['dts']))
        if not trafs:
            continue
        seq += 1
        # where each run's data goes in the mdat: traf by traf, or the trafs' runs taken in turn
        if opts['interleave']:
            r = 0
            while any(r < len(tf[1]) for tf in trafs):
                order += [(ti, r) for ti, tf in enumerate(trafs) if r < len(tf[1])]
                r += 1
        else:
            order = [(ti, r) for ti, tf in enumerate(trafs) for r in range(len(tf[1]))]
        pre = b''
        if opts['extras']:
            t0 = trafs[0][0]
            pre = box(b'styp', b'msdh' + bytes(4) + b'msdhmsix')
            pre += full(b'sidx', 0, 0, struct.pack('>IIIIHHIII', t0['id'], t0['timescale'], trafs[0][2], 0, 0, 1, 0,
                                                   sum(x['dur'] for x in trafs[0][1][0]), 0x90000000))
        moof_pos = at + len(pre)
        size = len(moof_of(seq, trafs, moof_pos, 0, opts, {key: moof_pos for key in order}))
        mdat_start = moof_pos + size + 8
        layout, p = {}, mdat_start
        for key in order:
            layout[key] = p
            p += sum(len(x['data']) for x in trafs[key[0]][1][key[1]])
        moof = moof_of(seq, trafs, moof_pos, mdat_start, opts, layout)
        assert len(moof) == size
        data = b''.join(b''.join(x['data'] for x in trafs[ti][1][r]) for ti, r in order)
        offsets.append((trafs[0][2], moof_pos))
        out += [pre, moof, box(b'mdat', data)]
        at += len(pre) + len(moof) + 8 + len(data)
    if opts['extras']:
        t0 = tracks[0]
        tfra = full(b'tfra', 1, 0, struct.pack('>III', t0['id'], 0, len(offsets))
                    + b''.join(struct.pack('>QQBBB', time, moof, 1, 1, 1) for time, moof in offsets))
        body = tfra
        out.append(box(b'mfra', body + full(b'mfro', 0, 0, struct.pack('>I', 8 + len(body) + 16))))
    with open(dst, 'wb') as f:
        f.write(b''.join(out))
    print('%d fragments, %d tracks, %d samples left in the moov' % (seq, len(tracks), sum(len(x) for x in kept)))


if __name__ == '__main__':
    main()
