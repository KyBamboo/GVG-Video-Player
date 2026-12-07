# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""A plain HE-AAC encoder for test clips: the signal halved in rate for an AAC-LC core (aaclib's quantiser), and SBR
data measured from the band above it: two envelopes per frame at high frequency resolution, their energies from the
signal's spectrum over the time each covers, a fixed noise floor and inverse filtering. With ps, a stereo signal goes
as HE-AAC v2: a mono core and SBR of the two channels' mean, and parametric stereo (20 bands, one envelope a frame)
measured from the left and right spectra. Not a good encoder, but real streams of every part coded the common way.

  encode(x, rate, ps=False) -> (access units, AudioSpecificConfig for implicit signalling, core rate)
  x: (samples, channels) at the output rate (16-bit scale)
"""
import json, os
import numpy as np
import aaclib as A
import sbrlib as S

CODES = json.load(open(os.path.join(A.HERE, 'data', 'sbr_codes.json')))
PS_CODES = json.load(open(os.path.join(A.HERE, 'data', 'ps_codes.json'))) \
    if os.path.exists(os.path.join(A.HERE, 'data', 'ps_codes.json')) else {}
# The 20 parameter bands in QMF bands of the output (Windows' split of band 0: its lower half, then quarters)
PS_EDGES = [0, 0.5, 0.75, 1.0, 1.0, 1.5, 2.0, 2.5, 3, 4, 5, 6, 7, 8, 9, 11, 14, 18, 23, 35, 64]
IID_DB = [-25, -18, -14, -10, -7, -4, -2, 0, 2, 4, 7, 10, 14, 18, 25]
ICC_RHO = [1, 0.937, 0.84118, 0.60092, 0.36764, 0, -0.589, -1]

def ps_code(table, value):
    lo = -14 if table.startswith('iid') else -7
    return PS_CODES[table]['codes'][value - lo]

def ps_frame(seg_l, seg_r, fs):
    """ps_data() of one frame: IID and ICC per parameter band, from the two channels' spectra."""
    n = len(seg_l)
    L, R = np.fft.rfft(seg_l * np.hanning(n)), np.fft.rfft(seg_r * np.hanning(n))
    f = np.fft.rfftfreq(n, 1 / fs) / (fs / 128)
    iid, icc = [], []
    for a, b in zip(PS_EDGES[:-1], PS_EDGES[1:]):
        band = (f >= a) & (f < b)
        el, er = (abs(L[band]) ** 2).sum() + 1e-9, (abs(R[band]) ** 2).sum() + 1e-9
        db = 10 * np.log10(el / er)
        iid.append(int(np.argmin([abs(db - q) for q in IID_DB])) - 7)
        rho = (L[band] * np.conj(R[band])).real.sum() / np.sqrt(el * er)
        icc.append(int(np.argmin([abs(rho - q) for q in ICC_RHO])))
    bits = '1' + '1' + A.ub(1, 3) + '1' + A.ub(1, 3) + '0'  # header: IID and ICC in 20 bands, no extension
    bits += '0' + A.ub(1, 2)  # one envelope
    prev = 0
    bits += '0'
    for v in iid:
        bits += ps_code('iid_df', v - prev)
        prev = v
    prev = 0
    bits += '0'
    for v in icc:
        bits += ps_code('icc_df', v - prev)
        prev = v
    return bits

def code(table, value):
    c = CODES[table]
    if not -c['lav'] <= value <= c['lav']:
        raise ValueError('%d is out of %s' % (value, table))
    return c['codes'][value + c['lav']]

def halve(x):
    """To half the rate: everything above the new Nyquist rate dropped (in the frequency domain)."""
    n = len(x) - len(x) % 2
    X = np.fft.rfft(x[:n])
    keep = n // 4
    return np.fft.irfft(X[:keep + 1], n // 2) / 2

def envelope(seg, fs, table, amp_res):
    """Quantised energies of the bands of a table for one stretch of the signal (output rate, 16-bit scale)."""
    n = len(seg)
    X = np.fft.rfft(seg * np.hanning(n)) / np.sqrt((np.hanning(n) ** 2).mean())
    f = np.fft.rfftfreq(n, 1 / fs)
    sub = fs / 128
    vals = []
    for a, b in zip(table[:-1], table[1:]):
        band = (f >= a * sub) & (f < b * sub)
        power = 2 * (np.abs(X[band]) ** 2).sum() / n ** 2 / (b - a)  # per subband, per sample
        e = 4096 * max(power, 1e-9)  # E_orig of a subband carrying that power
        q = np.log2(e / 64) * (2 if amp_res == 0 else 1)
        vals.append(int(np.clip(round(q), 0, 70 if amp_res == 0 else 35)))
    return vals

def encode(x, rate, header=None, noise=14, invf=2, ps=False):
    x = np.atleast_2d(np.asarray(x, dtype=float).T).T
    stereo = x
    if ps:
        x = x.mean(axis=1, keepdims=True)
    channels = x.shape[1]
    core_rate = rate // 2
    h = header or S.Header(amp_res=1, start=5, stop=9, xover=0)
    t = S.Tables(h, rate)
    cores = [A.spectra(halve(x[:, c])) for c in range(channels)]
    frames = len(cores[0])
    units = []
    for i in range(frames):
        chans = []
        for c in range(channels):
            # FIXFIX, two envelopes (one would force 1.5 dB steps); each over half the frame's SBR time, which
            # is 6 QMF slots behind the core and about 7 more behind through the filter banks
            start = 2048 * i - 1024 - 384 - 450
            bits = []
            for e in range(2):
                a = start + e * 1024
                seg = np.zeros(1024)
                lo, hi = max(a, 0), min(a + 1024, len(x))
                if hi > lo:
                    seg[lo - a:hi - a] = x[lo:hi, c]
                vals = envelope(seg, rate, t.high, h.amp_res)
                b = A.ub(vals[0], 6 if h.amp_res else 7)
                tab = 'f_env_3_0dB' if h.amp_res else 'f_env_1_5dB'
                lav = CODES[tab]['lav']
                for k in range(1, len(vals)):
                    d = int(np.clip(vals[k] - vals[k - 1], -lav, lav))
                    vals[k] = vals[k - 1] + d
                    b += code(tab, d)
                bits.append(b)
            nb = A.ub(noise, 5) + code('f_env_3_0dB', 0) * (t.n_noise - 1)
            chans.append(dict(cls=0, env=2, res=[1, 1], df_env=[0, 0], df_noise=[0, 0], invf=[invf] * t.n_noise,
                              env_bits=bits, noise_bits=[nb, nb], harm=None))
        if ps:  # over the frame's QMF time (6 slots behind the core, as the envelopes)
            a = 2048 * i - 1024 - 384 - 450
            segs = []
            for c in range(2):
                seg = np.zeros(2048)
                lo, hi = max(a, 0), min(a + 2048, len(stereo))
                if hi > lo:
                    seg[lo - a:hi - a] = stereo[lo:hi, c]
                segs.append(seg)
            chans[0]['ext'] = [(2, ps_frame(segs[0], segs[1], rate))]
        data = S.sce(chans[0]) if channels == 1 else S.cpe(chans[0], chans[1], coupling=False)
        units.append(A.access_unit([cores[c][i] for c in range(channels)], A.RATES.index(core_rate),
                                   S.extension(h if i % 4 == 0 else None, data)))
    return units, A.asc(core_rate, channels), core_rate
