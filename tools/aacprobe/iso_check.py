# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's decoding of ISO/IEC 14496-26's HE-AAC conformance streams against ISO's reference decodings and Windows'.

  python iso_check.py DIR [NAME ...]

DIR holds streams\\al_sbr_*.mp4 and refs\\*.wav (al_sbr_hq_X.wav for al_sbr_X, or one file a channel for the
multichannel ones, al_sbr_hq_X_f00.wav ... and _l00.wav for the LFE; al_sbr_ps_NN_bl.wav for the PS streams), as
fetched from ISO's site: they are not part of GVG. NAME picks the streams whose names contain it.
Each stream goes through build\\gvg.exe --compare --audio (GVG against Windows, aligned to the sample), its output
dumped to DIR\\out\\ (with ISO's files, not GVG's), then against ISO's reference at the best lag. Prints a line per stream: the worst
channel's SNR against Windows, against ISO, and Windows' against ISO."""
import os, re, struct, subprocess, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')

def read_wav(path):
    b = open(path, 'rb').read()
    pos, fmt, data = 12, None, None
    while pos + 8 <= len(b):
        cid, n = b[pos:pos + 4], struct.unpack('<I', b[pos + 4:pos + 8])[0]
        if cid == b'fmt ':
            fmt = struct.unpack('<HHIIHH', b[pos + 8:pos + 24])
        elif cid == b'data':
            data = b[pos + 8:pos + 8 + n]
        pos += 8 + n + (n & 1)
    ch, bits = fmt[1], fmt[5]
    if bits == 24:
        a = np.frombuffer(data, dtype=np.uint8).reshape(-1, 3).astype(np.int32)
        v = a[:, 0] | a[:, 1] << 8 | a[:, 2] << 16
        v = np.where(v >= 1 << 23, v - (1 << 24), v) / float(1 << 23)
    else:
        v = np.frombuffer(data, dtype='<i2') / 32768.0
    return v.reshape(-1, ch)

def snr(a, b):
    e = ((a - b) ** 2).sum()
    return 200.0 if e == 0 else 10 * np.log10((a ** 2).sum() / e)

def best_lag(ref, x, span=4096):
    """L with ref[n] ~ x[n + L]: 0 where that matches (periodic test signals fool correlation), else the lag
    within +-span that matches best on the first channel."""
    n = min(len(ref), len(x))
    def at(L):
        lo, hi = span, n - span
        a, b = ref[lo:hi, 0], x[lo + L:hi + L, 0]
        return snr(a, b) if len(a) == len(b) and len(a) else -200
    if n < 4 * span or at(0) > 40:
        return 0
    m = 1 << int(np.ceil(np.log2(2 * n)))
    c = np.fft.irfft(np.fft.rfft(x[:n, 0], m) * np.conj(np.fft.rfft(ref[:n, 0], m)), m)
    cands = [int(L) for L in np.argsort(-np.abs(np.concatenate([c[:span + 1], c[-span:]])))[:8]]
    return max([L if L <= span else L - (2 * span + 1) for L in cands] + [0], key=at)

def against(ref, x):
    """Per channel SNR of x against ref at the best lag."""
    L = best_lag(ref, x)
    a, b = (ref[:len(x) - L], x[L:L + len(ref)]) if L >= 0 else (ref[-L:], x[:len(ref) + L])
    n = min(len(a), len(b))
    return [snr(a[:n, c], b[:n, c]) for c in range(ref.shape[1])]

def refs_for(name, refs):
    """ISO's reference decoding of a stream, as fetched: one file, or one a channel (X_f00.wav ..., X_l00.wav for
    an LFE); none if not fetched. A PS stream's X_new has X's."""
    r = name.replace('_new', '') + '_bl' if '_ps_' in name else name.replace('al_sbr_', 'al_sbr_hq_')
    p = os.path.join(refs, r + '.wav')
    if os.path.exists(p):
        return [p]
    return [os.path.join(refs, f) for f in sorted(os.listdir(refs)) if re.fullmatch(re.escape(r) + r'_[fl]\d\d\.wav', f)]

def match(refs, x):
    """x against ISO's reference: a whole file channel by channel, or each one-channel file against the channel of x
    it fits best. [(label, channel of x, SNR)], or None where the channels don't fit. x is clipped as the reference
    is (24 or 16 bits, at full scale)."""
    x = np.clip(x, -1.0, 1.0 - 2.0 ** -23)
    if len(refs) == 1:
        ref = read_wav(refs[0])
        if ref.shape[1] == 1 and x.shape[1] == 2 and np.array_equal(x[:, 0], x[:, 1]):
            x = x[:, :1]  # (mono HE-AAC comes out in stereo, the same twice)
        if ref.shape[1] != x.shape[1]:
            return None
        return [('ch%d' % c, c, v) for c, v in enumerate(against(ref, x))]
    out = []
    for p in refs:
        ref = read_wav(p)
        v, c = max((against(ref, x[:, [c]])[0], c) for c in range(x.shape[1]))
        out.append((os.path.basename(p)[-7:-4], c, v))
    return out

def main(top, wanted):
    out = os.path.join(top, 'out')
    os.makedirs(out, exist_ok=True)
    streams, refs = os.path.join(top, 'streams'), os.path.join(top, 'refs')
    for f in sorted(os.listdir(streams)):
        name = f[:-4]
        if wanted and not any(w in name for w in wanted):
            continue
        prefix = os.path.join(out, name)
        r = subprocess.run([GVG, '--compare', os.path.join(streams, f), '--audio', '--dump', prefix],
                           capture_output=True, text=True, timeout=600)
        log = r.stdout + r.stderr
        win = [float(v) for v in re.findall(r'channel \d+: .*?SNR (-?[\d.]+) dB', log)]
        aac = re.search(r'aac: (.*)', log)
        m = re.search(r'track: .*?(\d+) Hz, (\d+) channels', log)
        got = wgot = None
        rs = refs_for(name, refs)
        if m and rs and os.path.exists(prefix + '.ours.f32'):
            ch = int(m.group(2))
            got = match(rs, np.fromfile(prefix + '.ours.f32', dtype=np.float32).reshape(-1, ch))
            try:
                wgot = match(rs, np.fromfile(prefix + '.ref.f32', dtype=np.float32).reshape(-1, ch))
            except (OSError, ValueError):
                pass
        f1 = lambda v: '%6.1f' % v if v is not None else '     -'
        worst = lambda g: min(v for _, _, v in g) if g else None
        print('%-30s Windows %s  ISO %s  Windows-ISO %s  %s' % (
            name, f1(min(win) if win else None), f1(worst(got)), f1(worst(wgot)),
            aac.group(1) if aac else (log.strip().splitlines() or ['?'])[-1]), flush=True)
        if len(rs) > 1:  # per channel: ISO's file, our channel it fits, dB (and Windows')
            for who, g in (('ours', got), ('Windows', wgot)):
                if g:
                    print('    %-8s %s' % (who, ', '.join('%s->ch%d %.1f' % e for e in g)), flush=True)

if __name__ == '__main__':
    if len(sys.argv) < 2 or not os.path.isdir(os.path.join(sys.argv[1], 'streams')):
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2:])
