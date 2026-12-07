# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (0x20c6): the extended header's syntax as worked out with lbr12.py, as a writer
and a reader, for checking against Windows' decoder.

The stereo part, after a 6-bit field:
  modes   level: 0 time-differential, 10 across frequency, 11 absolute
          decorrelation (0..9): 0 time-differential, 1 across frequency
          phase: 0 time-differential, 10 across frequency, 11 absolute
  20 bands, each level, decorrelation, phase (codes below), then 3 more bits (0 so far)
The high band (1024..1984 in 8 bands): a 10-bit header, the first band's level (8 bits, 1 dB: the band's mean square
is level - 278.5 dB in coefs_at's scale), 7 level changes (HB_LEVEL, 1 dB), then per band a sign, a power (0, 10 1,
11 2) and a 7-bit source.
"""
import json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I

BANDS = 20
DECOR_N = 10  # values 0..10 (10: no coherence, and then no phase is sent)


def level_diff(v):
    """Level change (2 dB steps): 0 -> 0, else 1 0^(k) 1 s for |v| = k + 1 <= 7, then escapes."""
    if v == 0:
        return '0'
    s = '1' if v > 0 else '0'
    m = abs(v)
    if m <= 7:
        return '1' + '0' * (m - 1) + '1' + s
    if m <= 12:
        return '1' + '0' * 7 + '1' * (m - 8) + '0' + s
    assert m - 13 < 64
    return '1' + '0' * 7 + '11111' + format(m - 13, '06b') + s


# the absolute level's codes past five 1s (measured 2026-11-12 on hand-made key frames, scratchpad stz7.py: the next
# band's level shows whether a code's length is right): |v| 6..11, then 010111 and 5 bits for 12 + v
LEVEL_ESC = {6: '1', 7: '00', 8: '0100', 9: '011', 10: '01010', 11: '010110'}


def level_abs(v):
    """Absolute level: 0 -> 1, else 0 1^(k) 0 s for |v| = k + 1 <= 5, or 0 11111, a code for |v| (LEVEL_ESC; 12 and up:
    010111 and 5 bits |v| - 12) and s."""
    if v == 0:
        return '1'
    s = '1' if v > 0 else '0'
    if abs(v) <= 5:
        return '0' + '1' * (abs(v) - 1) + '0' + s
    assert abs(v) <= 42
    return '0' + '11111' + (LEVEL_ESC.get(abs(v)) or '010111' + format(abs(v) - 12, '05b')) + s


def decor_most(cur):
    """The largest step size codable from cur."""
    return max(cur, DECOR_N - cur)


def decor_signed(cur, m, across):
    """Whether a sign follows a step of size m: where it could go either way."""
    return 1 <= m <= cur and cur + m <= DECOR_N


def decor_step(cur, m, sign):
    """The value after a step of size m (sign: 0 up, 1 down; None where no sign is sent: up when down is not
    possible, else down)."""
    if sign is None:
        return cur + m if m > cur else cur - m
    return cur - m if sign else cur + m


def bounded(cur, new, across):
    """The decorrelation code: unary step size (no end mark at the largest codable), then the sign where both
    directions are possible (0 up, 1 down)."""
    m = abs(new - cur)
    most = decor_most(cur)
    assert m <= most and 0 <= new <= DECOR_N
    out = '1' * m + ('0' if m < most else '')
    if decor_signed(cur, m, across):
        out += '0' if new > cur else '1'
    assert decor_step(cur, m, int(out[-1]) if decor_signed(cur, m, across) else None) == new, (cur, new, across)
    return out


PHASE = {0: '0', 1: '100', -1: '1010', 2: '1011', -2: '1100', 3: '1101', -3: '1110', 4: '1111'}


def stereo(modes, level, decor, phase, prev=None):
    """modes: (level 't'/'f'/'a', decor 't'/'f', phase 't'/'f'/'a'); values per band; prev: the previous frame's
    values (for the time-differential ones)."""
    code = {'t': '0', 'f': '10', 'a': '11'}
    out = code[modes[0]] + {'t': '0', 'f': '1'}[modes[1]] + code[modes[2]]
    for j in range(BANDS):
        if modes[0] == 't':
            out += level_diff(level[j] - prev[0][j])
        elif modes[0] == 'f':
            out += level_diff(level[j] - (level[j - 1] if j else 0))
        else:
            out += level_abs(level[j])
        if modes[1] == 't':
            out += bounded(prev[1][j], decor[j], False)
        else:
            out += bounded(decor[j - 1] if j else 0, decor[j], True)
        if decor[j] == DECOR_N:  # no coherence: no phase
            continue
        if modes[2] == 't':
            out += PHASE[(phase[j] - prev[2][j] + 3) % 8 - 3]
        elif modes[2] == 'f':
            out += PHASE[(phase[j] - (phase[j - 1] if j else 0) + 3) % 8 - 3]
        else:
            out += PHASE[(phase[j] + 3) % 8 - 3]
    return out


# The high band's level changes (1 dB), walked with lbr12 (t13: every band keeps its shape, bands from j on scale)
HB_LEVEL = json.loads('''{"1111111011100": -31, "1111111011101": -32, "111111101111": -30, "110101110101": -29, "110101110100": -28, "11111110110": -27, "11100110101": -26, "11100110100": -25, "11010111011": -24, "00111101101": -23, "1111111010": -22, "0111100101": -21, "0011110111": -20, "0011011010": -19, "111001111": -18, "011110001": -17, "001101100": -16, "11100011": -15, "01010110": -14, "00110000": -13, "1101100": -12, "0011111": -11, "111110": -10, "110100": -9, "001110": -8, "11110": -7, "01110": -6, "00101": -5, "1100": -4, "0100": -3, "0000": -2, "100": -1, "101": 0, "0001": 1, "0110": 2, "00100": 3, "01011": 4, "11101": 5, "010100": 6, "110111": 7, "0011010": 8, "0111101": 9, "1110010": 10, "00110011": 11, "01111111": 12, "11100000": 13, "001100101": 14, "001101110": 15, "001101111": 16, "001111000": 17, "001111001": 18, "001111010": 19, "010101000": 20, "010101001": 21, "010101010": 22, "010101011": 23, "010101110": 24, "010101111": 25, "011110000": 26, "011110011": 27, "011111000": 28, "011111001": 29, "011111010": 30, "011111011": 31, "011111100": 32, "011111101": 33, "110101000": 34, "110101001": 35, "110101010": 36, "110101011": 37, "110101100": 38, "110101101": 39, "110101111": 40, "110110100": 41, "110110101": 42, "110110110": 43, "110110111": 44, "111000010": 45, "111000011": 46, "111000100": 47, "111000101": 48, "111001100": 49, "111001110": 50, "111111000": 51, "111111001": 52, "111111010": 53, "111111011": 54, "111111100": 55, "111111110": 56, "111111111": 57, "0011001000": 58, "0011001001": 59, "0011011011": 60, "0111100100": 61, "1101011100": 62, "1110011011": 63, "00111101100": 64}''')
HB_ESCAPE = '00110001'  # then m in 5-bit chunks (another while a chunk is 31) and a sign: 1 -(33 + m), 0 65 + m
HB_EDGES = [1024, 1067, 1111, 1198, 1285, 1460, 1634, 1809, 1984]


class Bits:
    def __init__(self, s, p=0):
        self.s, self.p = s, p

    def get(self, n=1):
        if self.p + n > len(self.s):
            raise EOFError('past the end at %d' % self.p)
        v = self.s[self.p:self.p + n]
        self.p += n
        return v

    def num(self, n):
        return int(self.get(n), 2) if n else 0


def read_level_diff(b):
    if b.get() == '0':
        return 0
    k = 0
    while k < 7 and b.get() == '0':
        k += 1
    if k < 7:
        m = k + 1
    else:
        j = 0
        while j < 5 and b.get() == '1':
            j += 1
        m = 8 + j if j < 5 else 13 + b.num(6)
    return m if b.get() == '1' else -m


def read_level_abs(b):
    if b.get() == '1':
        return 0
    k = 0
    while k < 5 and b.get() == '1':
        k += 1
    if k < 5:
        m = k + 1
    else:  # after five 1s: 1 6, 00 7, 0100 8, 011 9, 01010 10, 010110 11, 010111 and 5 bits 12 + v
        c = ''
        inv = {w: m for m, w in LEVEL_ESC.items()}
        while c not in inv and c != '010111':
            c += b.get()
        m = inv[c] if c in inv else 12 + b.num(5)
    return m if b.get() == '1' else -m


def read_decor(b, cur, across):
    most = decor_most(cur)
    m = 0
    while m < most and b.get() == '1':
        m += 1
    sign = int(b.get()) if decor_signed(cur, m, across) else None
    v = decor_step(cur, m, sign) if m else cur
    if not 0 <= v <= DECOR_N:
        raise ValueError('decorrelation %d' % v)
    return v


PHASE_OF = {c: v for v, c in PHASE.items()}


def read_phase(b):
    c = ''
    while c not in PHASE_OF:
        c += b.get()
    return PHASE_OF[c]


def wrap8(v):
    return (v + 3) % 8 - 3


def read_stereo(b, prev):
    """The modes and 20 bands; prev: the previous set's (level, decor, phase) or None. Returns (modes, values)."""
    m1 = 't' if b.get() == '0' else ('f' if b.get() == '0' else 'a')
    m2 = 't' if b.get() == '0' else 'f'
    m3 = 't' if b.get() == '0' else ('f' if b.get() == '0' else 'a')
    if prev is None and 't' in (m1, m2, m3):
        raise ValueError('time-differential with nothing before')
    lv, dc, ph = [], [], []
    for j in range(BANDS):
        if m1 == 't':
            lv.append(prev[0][j] + read_level_diff(b))
        elif m1 == 'f':
            lv.append((lv[-1] if j else 0) + read_level_diff(b))
        else:
            lv.append(read_level_abs(b))
        if m2 == 't':
            dc.append(read_decor(b, prev[1][j], False))
        else:
            dc.append(read_decor(b, dc[-1] if j else 0, True))
        if dc[-1] == DECOR_N:  # no phase sent: it is 0 (whatever the mode)
            ph.append(0)
            continue
        d = read_phase(b)
        if m3 == 't':
            ph.append(wrap8(prev[2][j] + d))
        elif m3 == 'f':
            ph.append(wrap8((ph[-1] if j else 0) + d))
        else:
            ph.append(d)
    tail = b.get(3)
    return (m1, m2, m3), (lv, dc, ph), tail


HB_LEVEL_OF = HB_LEVEL


def read_hb_level(b):
    c = ''
    while True:
        c += b.get()
        if c in HB_LEVEL_OF:
            return HB_LEVEL_OF[c]
        if c == HB_ESCAPE:
            # 5-bit chunks summed while a chunk is 31 (like WMA Pro's quantiser step), then a sign
            m = 0
            while True:
                s5 = b.num(5)
                m += s5
                if s5 != 31:
                    break
            return -(33 + m) if b.get() == '1' else 65 + m
        if len(c) > 14:
            raise ValueError('no high band level code ' + c)


def read_hb(b):
    head = b.get(10)
    levels = [b.num(8)]
    for j in range(7):
        levels.append(levels[-1] + read_hb_level(b))
    recs = []
    for j in range(8):
        sign = int(b.get())
        power = 0 if b.get() == '0' else (1 if b.get() == '0' else 2)
        recs.append((sign, power, b.num(7)))
    return head, levels, recs


def read_set(e, p, prev):
    """A parameter set from e[p:] (after its prefix: the 6-bit field first)."""
    b = Bits(e, p)
    field = b.get(6)
    modes, values, tail = read_stereo(b, prev)
    hb = read_hb(b)
    return {'field': field, 'modes': modes, 'values': values, 'tail': tail, 'hb': hb, 'end': b.p}


def set_start(e):
    """Where a whole-frame header's parameter set starts (its 6-bit field), or None: after 01, or after the
    settings block of a key frame (lengths 87, 89, 91 seen) and its 1."""
    if e.startswith('01'):
        return 2
    if e.startswith('1010000000011'):
        for L in (87, 89, 91):
            if e[L:L + 7] == '1000011':
                return L + 1
    return None


def stereo_chain(exts):
    """Whole-frame headers in order: per frame (values, where the high band starts) or None once unparsable."""
    out, prev = [], None
    for e in exts:
        p = set_start(e) if e else None
        if p is None:
            out.append(None)
            prev = None
            continue
        b = Bits(e, p + 6)
        try:
            modes, vals, tail = read_stereo(b, prev)
        except (ValueError, EOFError):
            out.append(None)
            prev = None
            continue
        out.append((vals, b.p))
        prev = vals
    return out
