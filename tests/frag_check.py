# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our fragmented-MP4 reader on every form of file mp42frag.py writes, against the MP4 it came from.

Each fragmented file's packets, as our demuxer hands them out (`gvg --compare --packets`), must be the
source's: the same bytes, times and key flags, in the same order. Uncompressed audio comes out in other
pieces than from the tables, so its sound is compared decoded instead, and its times piece by piece.
Usage: frag_check.py MEDIA_DIR WORK_DIR [name-part ...]
"""
import os, re, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
GVG = os.path.join(HERE, '..', 'build', 'gvg.exe')
MUX = os.path.join(HERE, 'mp42frag.py')


def packets(path, out):
    subprocess.run([GVG, '--compare', '--packets', out, path], capture_output=True, timeout=120)
    heads, rows = {}, {'v': [], 'a': []}
    for line in open(out):
        f = line.split()
        if f[0] in ('video', 'audio'):
            heads[f[0][0]] = f
        else:
            rows[f[0]].append(f[2:])
    return heads, rows


def decoded(path, prefix):
    subprocess.run([GVG, '--compare', '--audio', path, '--frames', '30', '--dump', prefix], capture_output=True, timeout=120)
    name = prefix + '.ours.f32'
    return open(name, 'rb').read() if os.path.exists(name) else None


def main():
    media, work = sys.argv[1], sys.argv[2]
    only = sys.argv[3:]
    os.makedirs(work, exist_ok=True)
    av, bf, pcm = os.path.join(media, 'av.mp4'), os.path.join(media, 'bf.mp4'), os.path.join(media, 'pcm', 'i16.mov')
    forms = [
        ('plain', av, []),
        ('explicit', av, ['--base', 'explicit']),
        ('legacy', av, ['--base', 'legacy']),
        ('runs', av, ['--runs', '3']),
        ('interleave', av, ['--runs', '4', '--interleave']),
        ('legacyint', av, ['--base', 'legacy', '--runs', '3', '--interleave']),
        ('split', av, ['--split-traf', '--base', 'legacy']),
        ('fields', av, ['--every-field', '--seconds', '0.5']),
        ('notfdt', av, ['--no-tfdt']),
        ('keep', av, ['--keep', '2.5']),
        ('keepnotfdt', av, ['--keep', '2.5', '--no-tfdt']),
        ('from', av, ['--from', '3600']),
        ('extras', av, ['--extras', '--keep-durations']),
        ('keys', av, ['--at-keys']),
        ('bframes', bf, []),
        ('negative', bf, ['--negative']),
        ('bfnotfdt', bf, ['--negative', '--no-tfdt', '--every-field']),
        ('bffrom', bf, ['--from', '100', '--runs', '2', '--interleave', '--base', 'explicit']),
        ('hevc', os.path.join(media, 'hevc10.mp4'), ['--seconds', '0.25']),
        ('ac3', os.path.join(media, 'ac3.mp4'), ['--base', 'legacy', '--split-traf']),
        ('pcm', pcm, []),
        ('pcm1', pcm, ['--pcm-frames', '1']),
        ('pcmbig', pcm, ['--pcm-frames', '48000', '--seconds', '2']),
        ('pcmkeep', pcm, ['--keep', '1.5', '--no-tfdt']),
    ]
    bad = 0
    source = {}
    for name, src, opts in forms:
        if only and not any(o in name for o in only):
            continue
        path = os.path.join(work, name + '.mp4')
        r = subprocess.run([sys.executable, MUX, src, path] + opts, capture_output=True, text=True, errors='replace')
        if r.returncode:
            print(name, 'mux failed', r.stderr[-300:])
            bad += 1
            continue
        if src not in source:
            source[src] = packets(src, os.path.join(work, 'src%d.txt' % len(source)))
        (wh, want), (gh, got) = source[src], packets(path, path + '.txt')
        line = '%-10s %s;' % (name, r.stdout.strip())
        ok = True
        for k, kind in (('v', 'video'), ('a', 'audio')):
            if k not in wh or wh[k][1] == 'none:':
                continue
            if k not in gh or gh[k][1] == 'none:':
                line += ' %s NOT READ (%s)' % (kind, ' '.join(gh.get(k, ['?'])[2:]))
                ok = False
                continue
            codec = wh[k][3]
            # the heads: codec and configuration; the duration within a frame of the source's
            frame = int(wh[k][5]) // max(1, int(wh[k][7]))
            head = gh[k][3] == codec and gh[k][9] == wh[k][9] and abs(int(gh[k][5]) - int(wh[k][5])) <= frame + 1
            if codec != '70636d20':  # 'pcm ': each packet the same
                same = sum(a == b for a, b in zip(want[k], got[k]))
                good = head and same == len(want[k]) == len(got[k])
                line += ' %s %d of %d packets the same%s;' % (kind, same, len(want[k]), '' if good else ' WRONG')
            else:  # the same sound, each piece's time where its frames say
                x, y = decoded(path, path + '.a'), decoded(src, os.path.join(work, name + '_src'))
                rate, fb = 48000, 4  # i16.mov: 16-bit stereo
                t0, frames, times = int(got[k][0][1]), 0, True
                for p in got[k]:
                    times = times and abs(int(p[1]) - (t0 + frames * 10_000_000 // rate)) <= 1
                    frames += int(p[0]) // fb
                good = head and x is not None and x == y and times
                line += ' %s %d pieces (%d from the tables), sound %s, times %s;' % (
                    kind, len(got[k]), len(want[k]), 'the same' if x == y else 'DIFFERENT', 'right' if times else 'WRONG')
            ok = ok and good
        bad += not ok
        print(line, flush=True)
    # Windows' own fragmented muxer (mktestvid --fragmented): against Windows reading the same file
    win = os.path.join(media, 'winfrag.mp4')
    if os.path.exists(win) and (not only or any(o in 'windows' for o in only)):
        r = subprocess.run([GVG, '--compare', win, '--frames', '240', '--software'], capture_output=True, text=True, errors='replace', timeout=300)
        m = re.search(r'(\d+) frames compared, (\d+) differ', r.stderr)
        r = subprocess.run([GVG, '--compare', '--audio', win, '--frames', '30'], capture_output=True, text=True, errors='replace', timeout=300)
        start = re.search(r'ours starts (-?\d+) samples after', r.stderr)
        snr = [float(x) for x in re.findall(r'SNR (-?[\d.]+) dB', r.stderr)]
        ok = bool(m and int(m.group(1)) >= 240 and m.group(2) == '0' and start and start.group(1) == '0' and snr and min(snr) > 100)
        bad += not ok
        print('%-10s against Windows: video %s; sound from %s samples later, SNR %s dB%s' % (
            'windows', '%s frames, %s differ' % m.groups() if m else 'NOT COMPARED', start.group(1) if start else '?',
            min(snr) if snr else '?', '' if ok else ' WRONG'), flush=True)
    print(bad, 'bad')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
