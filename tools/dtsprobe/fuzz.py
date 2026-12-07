# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random DTS core streams: ours against the black box (see measure_vq.py), feature by feature.

Real streams use a few of the format's paths. These frames use all of them, chosen at random from a
seed: every channel layout, LFE at both factors, subframes and subsubframes of each size, transients,
every Huffman book for scale factors, bit allocation, transients and samples, block codes, plain codes,
ADPCM, high-frequency VQ, joint intensity, sum/difference, ASPF, DYNF, CPF.
Usage: fuzz.py SPEC.pdf AV_LIB_DIR WORK_DIR [--seeds N] [--config NAME] [--first S]
Prints per config how far ours is from it, in units of 2^-23 of full scale.
"""
import os, random, re, struct, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'pcmprobe'))
import numpy as np
import dtslib as L
import dtscheck as C
import spectables

GVG = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'build', 'gvg.exe')
MODE_CHANNELS = [1, 2, 2, 2, 2, 3, 3, 4, 4, 5]
LEVELS = {1: 3, 2: 5, 3: 7, 4: 9, 5: 13, 6: 17, 7: 25, 8: 33, 9: 65, 10: 129}
BLOCK_BITS = {1: 7, 2: 10, 3: 12, 4: 13, 5: 15, 6: 17, 7: 19}
LAST_SEL = {1: 1, 2: 3, 3: 3, 4: 3, 5: 3, 6: 7, 7: 7, 8: 7, 9: 7, 10: 7}

# name: what may vary. Anything left out stays plain.
BASE = dict(modes=[0, 2, 9], lff=[0], subframes=[1, 2, 4], ssc=[1, 2, 4], huff_samples=0, block=0, pred=0, vq=0, joint=0, sumdiff=0,
            tmode=0, shuff=[6], bhuff=[6], thuff=[3], aspf=0, dynf=0, cpf=0, hflag=1, lossless=0, abits=[12, 14, 16], level=80)
CONFIGS = {
    'plain': dict(),
    'modes': dict(modes=list(range(10))),
    'lfe128': dict(lff=[1], modes=[0, 2, 9]),
    'lfe64': dict(lff=[2], modes=[0, 2, 9]),
    'subs': dict(subframes=[1, 2, 3, 5, 8, 16], ssc=[1, 2, 3, 4]),
    'plaincodes': dict(abits=list(range(8, 27))),
    'tmode': dict(tmode=1, ssc=[2, 3, 4], thuff=[0, 1, 2, 3]),
    'shuff': dict(shuff=[0, 1, 2, 3, 4, 5, 6]),
    'bhuff': dict(bhuff=[0, 1, 2, 3, 4, 5, 6], abits=list(range(1, 13))),
    'samples': dict(huff_samples=1, abits=list(range(1, 11))),
    'block': dict(block=1, abits=list(range(1, 8))),
    'adj': dict(huff_samples=1, abits=list(range(1, 11))),
    'pred': dict(pred=1, level=50),
    'prednohist': dict(pred=1, hflag=0, level=50),
    'vq': dict(vq=1),
    'joint': dict(joint=1, modes=[2, 5, 8, 9]),
    'jointhuff': dict(joint=1, modes=[2, 5, 8, 9], shuff=[0, 1, 2, 3, 4]),
    'sumdiff': dict(sumdiff=1, modes=[2, 3, 5, 7, 8, 9]),
    'sumvq': dict(sumdiff=1, vq=1, modes=[2, 3, 5, 7, 8, 9]),
    'aspf': dict(aspf=1, ssc=[2, 3, 4]),
    'dynf': dict(dynf=1),
    'cpf': dict(cpf=1),
    'lossless': dict(lossless=1),
    'all': dict(modes=list(range(10)), lff=[0, 2], subframes=[1, 2, 4, 8], ssc=[1, 2, 3, 4], huff_samples=1, block=1, pred=1, vq=1, joint=1,
                sumdiff=1, tmode=1, shuff=[0, 1, 2, 3, 4, 5, 6], bhuff=[0, 1, 2, 3, 4, 5, 6], thuff=[0, 1, 2, 3], aspf=1, dynf=1, cpf=1,
                abits=list(range(1, 17)), level=50),
}


class Gen:
    def __init__(self, t, seed, cfg):
        self.t, self.r, self.c = t, random.Random(seed), {**BASE, **cfg}
        self.huff = dict(t['huff'])

    def code(self, h, book, level):
        for lv, n, c in self.huff[book]:
            if lv == level:
                h.put(c, n)
                return
        raise ValueError((book, level))

    def frame(self, frames_stable):
        r, c = self.r, self.c
        mode = self.mode
        chs = MODE_CHANNELS[mode]
        lff = self.lff
        # A stream's frames all have one length, as the container's timestamps expect
        if not hasattr(self, 'sizes'):
            nsub = r.choice(c['subframes'])
            self.sizes = [r.choice(c['ssc']) for _ in range(nsub)]
            while sum(self.sizes) * 8 > 128:
                self.sizes.pop()
        sizes = self.sizes
        nblks = sum(sizes) * 8
        h = L.Bits()
        h.put(0x7ffe8001, 32)
        h.put(1, 1)
        h.put(31, 5)
        cpf = c['cpf']
        h.put(cpf, 1)
        h.put(nblks - 1, 7)
        at = len(h.parts)
        h.put(0, 14)
        h.put(mode, 6)
        h.put(13, 4)
        h.put(31 if c['lossless'] else 15, 5)
        h.put(0, 1)
        dynf = c['dynf']
        h.put(dynf, 1)
        h.put(0, 1)
        h.put(0, 1)
        h.put(0, 1)
        h.put(0, 3)
        h.put(0, 1)
        aspf = c['aspf']
        h.put(aspf, 1)
        h.put(lff, 2)
        h.put(c['hflag'], 1)
        if cpf:
            h.put(r.randrange(65536), 16)
        h.put(0, 1)  # FILTS: the non-perfect bank, where the black box follows the print
        h.put(7, 4)
        h.put(0, 2)
        h.put(6, 3)
        # For a stream as a whole. (Where the flags change, the spec works on subband samples and the
        # black box on PCM, which differ around the change for as long as the filter is.)
        if not hasattr(self, 'sumf'):
            self.sumf = int(c['sumdiff'] and mode in (2, 5, 7, 8, 9) and r.randrange(4) > 0)
            self.sums = int(c['sumdiff'] and mode in (8, 9) and r.randrange(4) > 0)
        h.put(self.sumf, 1)
        h.put(self.sums, 1)
        h.put(0, 4)
        # Audio header
        h.put(len(sizes) - 1, 4)
        h.put(chs - 1, 3)
        # Which subbands a channel has stays through a stream: where it changes, a predictor's history
        # for a subband that comes back is a matter the spec doesn't settle.
        if not hasattr(self, 'nsubs'):
            self.nsubs = [r.randrange(4, 33) for _ in range(chs)]
            if c['joint']:  # later channels stop lower, and borrow from a channel before
                self.nsubs = [r.randrange(20, 33)] + [r.randrange(4, 18) for _ in range(chs - 1)]
            self.nvq = [n if not c['vq'] else r.randrange(1, n + 1) for n in self.nsubs]
            self.join = [0] * chs
            if c['joint']:
                for k in range(1, chs):
                    if r.randrange(3):
                        self.join[k] = r.randrange(k) + 1
        nsubs, nvq, join = self.nsubs, self.nvq, self.join
        thuff = [r.choice(c['thuff']) for _ in range(chs)]
        shuff = [r.choice(c['shuff']) for _ in range(chs)]
        bhuff = [r.choice(c['bhuff']) for _ in range(chs)]
        for x in nsubs:
            h.put(x - 2, 5)
        for x in nvq:
            h.put(x - 1, 5)
        for x in join:
            h.put(x, 3)
        for x in thuff:
            h.put(x, 2)
        for x in shuff:
            h.put(x, 3)
        for x in bhuff:
            h.put(x, 3)
        sel = [[0] * 10 for _ in range(chs)]
        for k in range(chs):
            for n in range(10):
                last = LAST_SEL[n + 1]
                choices = [last]
                if c['huff_samples']:
                    choices += list(range(last))
                if c['block'] and n < 7:
                    choices = [last] + ([*range(last)] if c['huff_samples'] else [])
                sel[k][n] = r.choice(choices)
                if c['block'] and n < 7 and not c['huff_samples']:
                    sel[k][n] = last
        for k in range(chs):
            h.put(sel[k][0], 1)
        for n in range(1, 5):
            for k in range(chs):
                h.put(sel[k][n], 2)
        for n in range(5, 10):
            for k in range(chs):
                h.put(sel[k][n], 3)
        adj_values = [1.0, 1.125, 1.25, 1.4375]
        for n in range(10):
            for k in range(chs):
                if sel[k][n] < LAST_SEL[n + 1]:
                    h.put(r.randrange(4), 2)
        if cpf:
            h.put(r.randrange(65536), 16)
        # Subframes
        for nssc in sizes:
            h.put(nssc - 1, 2)
            h.put(0, 3)
            pmode = [[0] * 32 for _ in range(chs)]
            pvq = [[0] * 32 for _ in range(chs)]
            abits = [[0] * 32 for _ in range(chs)]
            for k in range(chs):
                for n in range(nsubs[k]):
                    pmode[k][n] = 1 if c['pred'] and n < nvq[k] and r.randrange(2) else 0
                    h.put(pmode[k][n], 1)
            for k in range(chs):
                for n in range(nsubs[k]):
                    if pmode[k][n]:
                        h.put(r.choice(frames_stable), 12)
            for k in range(chs):
                q = bhuff[k]
                for n in range(nvq[k]):
                    if q == 5:
                        v = r.choice([0] + [a for a in c['abits'] if a <= 15])
                        h.put(v, 4)
                    elif q == 6:
                        v = r.choice([0] + list(c['abits']))
                        h.put(v, 5)
                    else:
                        v = r.choice([a for a in c['abits'] if 1 <= a <= 12] or [1])
                        self.code(h, 'ABCDE'[q] + '12', v)
                    abits[k][n] = v
            tmode = [[0] * 32 for _ in range(chs)]
            if nssc > 1:
                for k in range(chs):
                    for n in range(nvq[k]):
                        if abits[k][n]:
                            tmode[k][n] = r.randrange(nssc) if c['tmode'] else 0
                            self.code(h, 'ABCD'[thuff[k]] + '4', tmode[k][n])
            # Scale factors, low enough to stay far from clipping
            for k in range(chs):
                q = shuff[k]
                state = [0]

                def scale():
                    # below where the black box's fixed point would clip: it does at 2^23
                    top = c['level'] // 2 if q != 6 else c['level']
                    low = top // 2
                    want = r.randrange(low, top)
                    if q < 5:
                        d = max(-64, min(64, want - state[0]))
                        state[0] += d
                        self.code(h, 'S' + 'ABCDE'[q] + '129', d)
                    else:
                        state[0] = want
                        h.put(want, 6 if q == 5 else 7)
                for n in range(nvq[k]):
                    if abits[k][n]:
                        scale()
                        if tmode[k][n]:
                            scale()
                for n in range(nvq[k], nsubs[k]):
                    scale()
            for k in range(chs):
                if join[k]:
                    self.jq = getattr(self, 'jq', {})
                    self.jq[k] = r.randrange(5)
                    h.put(self.jq[k], 3)
            for k in range(chs):
                if join[k]:
                    for n in range(nsubs[k], nsubs[join[k] - 1]):
                        self.code(h, 'S' + 'ABCDE'[self.jq[k]] + '129', r.randrange(-24, 12))
            if dynf:
                h.put(r.randrange(256), 8)
            if cpf:
                h.put(r.randrange(65536), 16)
            # VQ
            for k in range(chs):
                for n in range(nvq[k], nsubs[k]):
                    h.put(r.randrange(1024), 10)
            # LFE
            if lff:
                for _ in range(2 * lff * nssc):
                    h.put(r.randrange(-100, 100), 8)
                h.put(r.randrange(30, 70), 8)
            # Subsubframes
            for s in range(nssc):
                for k in range(chs):
                    for n in range(nvq[k]):
                        a = abits[k][n]
                        if not a:
                            continue
                        se = sel[k][a - 1] if a <= 10 else 0
                        if a > 10 or se == LAST_SEL[a]:
                            if a <= 7:
                                lv = LEVELS[a]
                                for _ in range(2):
                                    code = 0
                                    for m in range(4):
                                        code += r.randrange(lv) * lv ** m
                                    h.put(code, BLOCK_BITS[a])
                            else:
                                bits = a - 3
                                top = min(1 << (bits - 1), 1 << 11)
                                for _ in range(8):
                                    h.put(r.randrange(-top + 1, top), bits)
                        else:
                            book = 'ABCDEFG'[se] + str(LEVELS[a])
                            rows = self.huff[book]
                            for _ in range(8):
                                v, ln, cd = r.choice(rows)
                                h.put(cd, ln)
                if s == nssc - 1 or aspf:
                    h.put(0xffff, 16)
        size = max(len(h.tobytes()), 96)
        h.parts[at] = (size - 1, 14)
        return h.tobytes().ljust(size, bytes(1))


def main():
    args = sys.argv[1:]
    spec, avlib, work = args[0], args[1], args[2]
    seeds = int(args[args.index('--seeds') + 1]) if '--seeds' in args else 4
    first = int(args[args.index('--first') + 1]) if '--first' in args else 1
    names = [args[args.index('--config') + 1]] if '--config' in args else list(CONFIGS)
    os.makedirs(work, exist_ok=True)
    t = spectables.load(spec)
    t['huff']['D65'] = sorted(t['huff']['D65'] + [(-32, 15, 28848), (32, 15, 28849), (-31, 15, 28850), (31, 15, 28851)], key=lambda x: abs(x[0]))
    # ADPCM vectors that don't run away (from the header the tables went to)
    src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'src', 'dts_tables.h')).read()
    a = src[src.index('dts_adpcm_vq[4096][4]'):]
    vals = re.findall(r'\{ (-?\d+), (-?\d+), (-?\d+), (-?\d+) \}', a[:a.index('};')])
    book = np.array(vals, dtype=np.int64)
    stable = [i for i, v in enumerate(book) if np.abs(v).sum() / 8192 < 0.95]
    decode = L.oracle(avlib)
    total_bad = 0
    for name in names:
        worst, sn = 0.0, 999.0
        for seed in range(first, first + seeds):
            g = Gen(t, seed * 1009 + hash_name(name), CONFIGS[name])
            g.mode = g.r.choice(g.c['modes'])
            g.lff = g.r.choice(g.c['lff'])
            frames = [g.frame(stable) for _ in range(6)]
            path = os.path.join(work, 'f.mka')
            C.write_mka(path, frames)
            prefix = path + '.x'
            if os.path.exists(prefix + '.ours.f32'):
                os.remove(prefix + '.ours.f32')
            log = subprocess.run([GVG, '--compare', '--audio', path, '--dump', prefix, '--frames', '60'], capture_output=True, text=True, errors='replace').stderr
            try:
                ref = decode(frames)
            except Exception as e:
                print('%-10s seed %d: the black box refuses it (%s)' % (name, seed, str(e)[:70]))
                total_bad += 1
                continue
            if not os.path.exists(prefix + '.ours.f32'):
                print('%-10s seed %d: ours gave nothing: %s' % (name, seed, log[-120:].replace('\n', ' | ')))
                total_bad += 1
                continue
            ch = ref.shape[0]
            ours = np.fromfile(prefix + '.ours.f32', dtype=np.float32)
            damaged = 'damaged' in log
            if len(ours) % ch:
                print('%-10s seed %d: ours has another channel count (%d samples, %d channels)' % (name, seed, len(ours), ch))
                total_bad += 1
                continue
            ours = ours.reshape(-1, ch).T
            n = min(ours.shape[1], ref.shape[1])
            d = np.abs(ours[:, :n] - ref[:, :n]).max(axis=1) * 2 ** 23
            s = (ref[:, :n] ** 2).sum(axis=1)
            e = ((ours[:, :n] - ref[:, :n]) ** 2).sum(axis=1)
            snr = float(np.min(10 * np.log10((s + 1e-30) / (e + 1e-30))))
            worst, sn = max(worst, float(d.max())), min(sn, snr)
            if d.max() > 256 or ours.shape[1] != ref.shape[1] or damaged:
                print('%-10s seed %d: mode %d lff %d: %d vs %d samples, off by %.0f (%s), SNR %.1f%s' % (
                    name, seed, g.mode, g.lff, ours.shape[1], ref.shape[1], d.max(), ' '.join('%.0f' % x for x in d), snr, ' DAMAGED by ours' if damaged else ''), flush=True)
                total_bad += 1
        print('%-10s %d seeds: off by at most %.0f / 2^23, SNR at least %.1f dB' % (name, seeds, worst, sn), flush=True)
    print(total_bad, 'bad')


def hash_name(s):
    return sum(ord(c) * 31 ** i for i, c in enumerate(s)) % 100003


if __name__ == '__main__':
    main()
