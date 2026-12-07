# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""SBR for the probes: the frequency band tables an SBR header gives (as src/sbr.c derives them) and a writer of
sbr_extension_data() for crafted streams.

A channel's frame is a dict:
  cls       frame class 0 FIXFIX, 1 FIXVAR, 2 VARFIX, 3 VARVAR
  env       FIXFIX: number of envelopes (1, 2, 4)
  res       frequency resolution per envelope (FIXFIX: one for all)
  var0, var1, rel0, rel1, ptr   the other classes' borders (rel* as the relative borders 2, 4, 6, 8) and pointer
  df_env, df_noise   delta coding direction per envelope / noise floor (0 frequency, 1 time)
  invf      inverse filtering mode per noise band
  env_bits  per envelope, the coded values as a bit string (start value and codewords, from the caller)
  noise_bits  likewise per noise floor
  harm      None, or a flag per high band
  ext       None, or (extension id, bit string) pairs for bs_extended_data
"""
import math
from aaclib import ub

START_OFFSET = {16000: [-8, -7, -6, -5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7],
                22050: [-5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13],
                24000: [-5, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13, 16],
                32000: [-6, -4, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13, 16],
                44100: [-4, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13, 16, 20],
                96000: [-2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13, 16, 20, 24]}

def _offsets(fs):
    if fs >= 64000 and fs not in (64000,):
        return START_OFFSET[96000]
    if fs >= 44100:
        return START_OFFSET[44100]
    return START_OFFSET[fs]

def nint(x):
    return int(math.floor(x + 0.5))

class Header:
    def __init__(self, amp_res=1, start=5, stop=9, xover=0, freq_scale=2, alter=1, noise_bands=2, lim_bands=2,
                 lim_gains=2, interpol=1, smoothing=1):
        self.amp_res, self.start, self.stop, self.xover = amp_res, start, stop, xover
        self.freq_scale, self.alter, self.noise_bands = freq_scale, alter, noise_bands
        self.lim_bands, self.lim_gains, self.interpol, self.smoothing = lim_bands, lim_gains, interpol, smoothing

    def bits(self):
        e1 = (self.freq_scale, self.alter, self.noise_bands) != (2, 1, 2)
        e2 = (self.lim_bands, self.lim_gains, self.interpol, self.smoothing) != (2, 2, 1, 1)
        s = ub(self.amp_res, 1) + ub(self.start, 4) + ub(self.stop, 4) + ub(self.xover, 3) + '00' + \
            ub(e1, 1) + ub(e2, 1)
        if e1:
            s += ub(self.freq_scale, 2) + ub(self.alter, 1) + ub(self.noise_bands, 2)
        if e2:
            s += ub(self.lim_bands, 2) + ub(self.lim_gains, 2) + ub(self.interpol, 1) + ub(self.smoothing, 1)
        return s

class Tables:
    """The frequency band tables of 4.6.18.3.2 for a header at output rate fs."""
    def __init__(self, h, fs):
        t = 3000 if fs < 32000 else 4000 if fs < 64000 else 5000
        start_min = (t * 128 + fs // 2) // fs
        stop_min = (t * 256 + fs // 2) // fs
        self.k0 = k0 = start_min + _offsets(fs)[h.start]
        if h.stop < 14:
            dk = sorted(nint(stop_min * (64 / stop_min) ** ((i + 1) / 13)) - nint(stop_min * (64 / stop_min) ** (i / 13))
                        for i in range(13))
            k2 = stop_min + sum(dk[:h.stop])
        else:
            k2 = 2 * k0 if h.stop == 14 else 3 * k0
        self.k2 = k2 = min(64, k2)
        if k2 - k0 > (48 if fs <= 32000 else 35 if fs == 44100 else 32):
            raise ValueError('k2 - k0 = %d' % (k2 - k0))  # (the standard's limit; src/sbr.c refuses it too)
        if h.freq_scale == 0:
            dk = h.alter + 1
            n = 2 * ((k2 - k0) // (dk * 2)) if dk == 1 else 2 * nint((k2 - k0) / (dk * 2))
            vdk = [dk] * n
            diff = k2 - (k0 + n * dk)
            k = 0 if diff < 0 else n - 1
            incr = 1 if diff < 0 else -1
            while diff:
                vdk[k] -= incr
                k += incr
                diff += incr
            master = [k0]
            for d in vdk:
                master.append(master[-1] + d)
        else:
            bands = [12, 10, 8][h.freq_scale - 1]
            warp = 1.3 if h.alter else 1.0
            two = k2 / k0 > 2.2449
            k1 = 2 * k0 if two else k2
            n0 = 2 * nint(bands * math.log(k1 / k0) / (2 * math.log(2)))
            vdk0 = sorted(nint(k0 * (k1 / k0) ** ((k + 1) / n0)) - nint(k0 * (k1 / k0) ** (k / n0)) for k in range(n0))
            master = [k0]
            for d in vdk0:
                master.append(master[-1] + d)
            if two:
                n1 = 2 * nint(bands * math.log(k2 / k1) / (2 * math.log(2) * warp))
                vdk1 = sorted(nint(k1 * (k2 / k1) ** ((k + 1) / n1)) - nint(k1 * (k2 / k1) ** (k / n1))
                              for k in range(n1))
                if vdk1[0] < vdk0[-1]:
                    change = min(vdk0[-1] - vdk1[0], (vdk1[-1] - vdk1[0]) // 2)
                    vdk1[0] += change
                    vdk1[-1] -= change
                    vdk1.sort()
                for d in vdk1:
                    master.append(master[-1] + d)
        if any(b <= a for a, b in zip(master[:-1], master[1:])):
            raise ValueError('a master band of no width')  # (the standard's limit; src/sbr.c refuses it too)
        self.master = master
        self.n_master = len(master) - 1
        self.high = master[h.xover:]
        nh = len(self.high) - 1
        self.n_high = nh
        self.n_low = nl = nh - nh // 2
        self.low = [self.high[0]] + [self.high[2 * k - (nh & 1)] for k in range(1, nl + 1)]
        self.kx = self.high[0]
        self.m = self.high[-1] - self.kx
        if self.kx > 32 or self.high[-1] > 64:
            raise ValueError('kx %d, top %d' % (self.kx, self.high[-1]))  # (the standard's limits; so src/sbr.c)
        self.n_noise = nq = max(1, nint(h.noise_bands * math.log(k2 / self.kx) / math.log(2))) if h.noise_bands \
            else 1
        noise = [self.low[0]]
        ik = 0
        for k in range(1, nq + 1):
            ik += (nl - ik) // (nq + 1 - k)
            noise.append(self.low[ik])
        self.noise = noise
        self.n = [nl, nh]
        self.patches = self._patches(fs)
        if not 1 <= len(self.patches) <= 5:
            raise ValueError('%d patches' % len(self.patches))  # (the standard's limit; src/sbr.c refuses more)

    def _patches(self, fs):
        """(start, length) of each patch (4.6.18.6.3)."""
        k0, master, nm = self.k0, self.master, self.n_master
        msb, usb, goal = k0, self.kx, (2048000 + fs // 2) // fs
        k = next(i for i, v in enumerate(master) if v >= goal) if goal < self.kx + self.m else nm
        patches = []
        while True:
            while True:
                j = k + 1
                while True:
                    j -= 1
                    sb = master[j]
                    odd = (sb - 2 + k0) & 1
                    if sb <= k0 - 1 + msb - odd:
                        break
                left = self.kx + self.m - sb  # (1 to 3 bands left above goalSb: taken again, as Windows does)
                if k == nm or left == 0 or left > 3:
                    break
                k = nm
            n = max(sb - usb, 0)
            if n > 0:
                patches.append((k0 - odd - n, n))
                usb = msb = sb
            else:
                msb = self.kx
            if master[k] - sb < 3:
                k = nm
            if sb == self.kx + self.m:
                break
            if len(patches) > 6:
                break
        if len(patches) > 1 and patches[-1][1] < 3:
            patches.pop()
        return patches

    def table(self, res):
        return self.high if res else self.low

def grid_bits(f):
    cls = f['cls']
    s = ub(cls, 2)
    if cls == 0:
        s += ub({1: 0, 2: 1, 4: 2, 8: 3}[f['env']], 2) + ub(f['res'][0], 1)
        return s
    if cls == 1:
        n = len(f['rel1']) + 1
        s += ub(f['var1'], 2) + ub(len(f['rel1']), 2) + ''.join(ub((r - 2) // 2, 2) for r in f['rel1'])
        s += ub(f['ptr'], math.ceil(math.log2(n + 1))) + ''.join(ub(f['res'][n - 1 - e], 1) for e in range(n))
    elif cls == 2:
        n = len(f['rel0']) + 1
        s += ub(f['var0'], 2) + ub(len(f['rel0']), 2) + ''.join(ub((r - 2) // 2, 2) for r in f['rel0'])
        s += ub(f['ptr'], math.ceil(math.log2(n + 1))) + ''.join(ub(r, 1) for r in f['res'][:n])
    else:
        n = len(f['rel0']) + len(f['rel1']) + 1
        s += ub(f['var0'], 2) + ub(f['var1'], 2) + ub(len(f['rel0']), 2) + ub(len(f['rel1']), 2)
        s += ''.join(ub((r - 2) // 2, 2) for r in f['rel0']) + ''.join(ub((r - 2) // 2, 2) for r in f['rel1'])
        s += ub(f['ptr'], math.ceil(math.log2(n + 1))) + ''.join(ub(r, 1) for r in f['res'][:n])
    return s

def num_env(f):
    if f['cls'] == 0:
        return f['env']
    return len(f.get('rel0', [])) * (f['cls'] >= 2) + len(f.get('rel1', [])) * (f['cls'] & 1) + 1

def num_noise(f):
    return 2 if num_env(f) > 1 else 1

def _ext(f):
    if not f.get('ext'):
        return '0'
    body = ''.join(ub(i, 2) + b for i, b in f['ext'])
    cnt = (len(body) + 7) // 8
    s = '1' + (ub(cnt, 4) if cnt < 15 else ub(15, 4) + ub(cnt - 15, 8))
    return s + body + '0' * (cnt * 8 - len(body))

def _dtdf_invf(f):
    return ''.join(ub(d, 1) for d in f['df_env']) + ''.join(ub(d, 1) for d in f['df_noise'])

def sce(f):
    """sbr_single_channel_element()."""
    s = '0' + grid_bits(f) + _dtdf_invf(f) + ''.join(ub(m, 2) for m in f['invf'])
    s += ''.join(f['env_bits']) + ''.join(f['noise_bits'])
    s += '0' if f.get('harm') is None else '1' + ''.join(ub(x, 1) for x in f['harm'])
    return s + _ext(f)

def cpe(f0, f1, coupling=False):
    """sbr_channel_pair_element(); with coupling f1 carries the balance data and f0's grid and invf are shared."""
    s = '0' + ub(coupling, 1)
    if coupling:
        s += grid_bits(f0) + _dtdf_invf(f0) + _dtdf_invf(f1) + ''.join(ub(m, 2) for m in f0['invf'])
        s += ''.join(f0['env_bits']) + ''.join(f0['noise_bits']) + ''.join(f1['env_bits']) + ''.join(f1['noise_bits'])
    else:
        s += grid_bits(f0) + grid_bits(f1) + _dtdf_invf(f0) + _dtdf_invf(f1)
        s += ''.join(ub(m, 2) for m in f0['invf']) + ''.join(ub(m, 2) for m in f1['invf'])
        s += ''.join(f0['env_bits']) + ''.join(f1['env_bits']) + ''.join(f0['noise_bits']) + ''.join(f1['noise_bits'])
    for f in (f0, f1):
        s += '0' if f.get('harm') is None else '1' + ''.join(ub(x, 1) for x in f['harm'])
    return s + _ext(f0)

def extension(header, data):
    """sbr_extension_data() without CRC: the header when given (else none), then the element's data."""
    return ('1' + header.bits() if header is not None else '0') + data
