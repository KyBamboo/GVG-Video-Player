# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The rules src/sbr.c and src/ps.c follow where the standard leaves room or Windows' decoder has its own way, each
checked against Windows: GVG's output on a probe stream against Windows', in dB (100 and more: the same).

  python rules.py

  low band     the core through the QMF banks alone (the analysis modulation's phase)
  noise        the noise floor over a silent core, at levels below and above the gain cap (cap, noise table)
  quiet core   a core 70 dB down patched up (Windows' 4 of 4 + E_curr, which aaclib sets for the probes: GVG itself
               keeps to the standard's 1, as ISO's reference decoder does)
  sinusoids    a sinusoid in a band (QMF window, sinusoid phases)
  patching     a predictable core patched up, every inverse filtering mode, in steady state
  ps identity  parametric stereo with no parameters (the hybrid filters' split and sum)
  ps iid       IID steps across all parameter bands (band 0 turned by pi/4)
  ps clamp     IID values beyond range (clamped, the next delta from the clamped value)
  ps phase     random IPD/OPD data (skipped)
"""
import numpy as np
import aaclib as A
import sbrlib as S
import ps_codes as P
import sbr_codes as C

RATE = 22050
CFG = A.asc(RATE, 1, sbr=True, signal='explicit')
H1 = S.Header(amp_res=1, start=3, stop=14, xover=4, freq_scale=0, alter=1, noise_bands=0)

def snr(a, b, skip=2):
    n = min(len(a), len(b))
    a, b = a[skip * 2048:n].astype(float), b[skip * 2048:n].astype(float)
    e = ((a - b) ** 2).sum()
    return 200.0 if e == 0 else 10 * np.log10((a ** 2).sum() / e)

def frame(E, Q, harm=None, invf=0):
    return dict(cls=0, env=1, res=[0], df_env=[0], df_noise=[0], invf=[invf], env_bits=[A.ub(E, 7)],
                noise_bits=[A.ub(Q, 5)], harm=harm)

def both(cfg, units, ch=1):
    m, mr = A.mf_decode(cfg, RATE, ch, units)
    o, orate, dmg = A.ours(cfg, units)
    return m, o

def sbr_case(core, fr, h=H1, skip=2):
    units = [A.access_unit([q], A.RATES.index(RATE), S.extension(h, S.sce(fr))) for q in core]
    m, o = both(CFG, units)
    return snr(m[:, 0], o[:, 0], skip)

def main():
    rng = np.random.default_rng(1)
    silent = [(np.zeros(1024, dtype=int), 0)] * 12
    tone = A.spectra(4000 * np.sin(2 * np.pi * 1000 * np.arange(RATE) / RATE))
    print('low band     %.1f dB' % sbr_case(tone, frame(0, 30)))
    for E, Q in ((40, 0), (60, 10), (65, 20)):
        print('noise E%d Q%d %.1f dB' % (E, Q, sbr_case(silent, frame(E, Q))))
    quiet = A.spectra(rng.standard_normal(RATE) * 1.0)
    print('quiet core   %.1f dB' % sbr_case(quiet, frame(40, 30)))
    print('sinusoids    %.1f dB' % sbr_case(tone, frame(60, 30, harm=[1, 0])))
    w = 2 * np.pi * 4650 / RATE
    x = rng.standard_normal(RATE * 2) * 300
    y = np.zeros_like(x)
    for n in range(2, len(x)):
        y[n] = x[n] + 2 * 0.995 * np.cos(w) * y[n - 1] - 0.995 ** 2 * y[n - 2]
    coloured = A.spectra(y / np.abs(y).max() * 8000)
    print('patching     %s' % ' '.join('invf %d: %.1f dB' % (m, sbr_case(coloured, frame(40, 30, invf=m), skip=4))
                                      for m in range(4)))
    # parametric stereo
    for t in ('iid_df', 'icc_df'):
        P.install(t, P.load().get(t, {'0': 0}))
    def ps_case(ps):
        us = P.units_for(ps)
        return snr(P.windows(us), P.gvg(us))
    print('ps identity  %.1f dB' % ps_case(P.ps_data()))
    code = {v: c for c, v in P.load()['iid_df'].items()}
    steps = ''.join(code[1] if b < 7 else code[-1] for b in range(10))
    print('ps iid       %.1f dB' % ps_case(P.aligned(iid_mode=0, iid=[(0, steps)])))
    print('ps clamp     %.1f dB' % ps_case(P.aligned(iid_mode=0, iid=[(0, code[1] * 8 + code[-1] * 2)])))
    base = P.units_for(P.ps_data(iid_mode=0, iid=[(0, '0' * 10)]))
    w0 = P.windows(base)
    worst = 200.0
    for trial in range(4):
        bits = ''.join(rng.choice(['0', '1']) for _ in range(40))
        s = '1' + '1' + '000' + '0' + '1' + '0' + '01' + '0' + '0' * 10
        body = '00' + '1' + bits + '0'
        cnt = (len(body) + 7) // 8
        us = P.units_for(s + A.ub(cnt, 4) + body + '0' * (cnt * 8 - len(body)))
        worst = min(worst, snr(w0, P.windows(us)), snr(w0, P.gvg(us)))
    print('ps phase     %.1f dB (Windows and GVG against no phase data)' % worst)

if __name__ == '__main__':
    main()
