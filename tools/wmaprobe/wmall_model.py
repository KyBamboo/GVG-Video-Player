# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA Lossless as the probes measured it, in Python (tools/wmaprobe): a decoder written from the measurements before
src/wmall.c was, the reference the probes compare Windows against. Decoder(fmt).decode(packets) gives the PCM.
Every rule here is one of src/wmall.c's (its opening comment states them); log(text), if given, hears each frame
and subframe.
"""
import numpy as np

def w32(x):
    """32-bit arithmetic that wraps, as Windows'."""
    return ((x + (1 << 31)) & 0xffffffff) - (1 << 31)

def log2(x):
    return x.bit_length() - 1

def ceil_log2(x):
    return (x - 1).bit_length()

def sign(x):
    return (x > 0) - (x < 0)

def shifted(v, k):
    return v << k if k >= 0 else v >> -k

class Bits:
    def __init__(self, s):
        self.s, self.pos = s, 0

    def get(self, n):
        if n == 0:
            return 0
        if self.pos + n > len(self.s):
            raise EOFError
        v = int(self.s[self.pos:self.pos + n], 2)
        self.pos += n
        return v

    def sget(self, n):
        v = self.get(n)
        return v - (1 << n) if n and v >> (n - 1) else v

class Lms:
    def __init__(self, order, scaling):
        self.order, self.scaling = order, scaling
        self.coefs = [0] * order
        self.prev = [0] * (2 * order)
        self.upd = [0] * (2 * order)
        self.recent = order
        self.speed = 0

class Unsupported(Exception):
    """What Windows doesn't decode either."""

class Damaged(Exception):
    """Settings Windows refuses: the frame is lost."""

class Decoder:
    def __init__(self, rate, channels, bits, codec_data, block_align, log=None):
        self.rate, self.nch, self.bits = rate, channels, bits
        d = codec_data
        flags = d[14] | d[15] << 8
        if flags & 0x40:
            raise Unsupported('frame lengths (encode options 0x%04x)' % flags)
        self.drc = bool(flags & 0x80)
        self.lpc_bit = bool(flags & 0x100)
        self.max_sub = 1 << ((flags & 0x38) >> 3)
        F = 512 if rate <= 16000 else 1024 if rate <= 22050 else 2048 if rate <= 48000 else 4096 if rate <= 96000 \
            else 8192
        F = {0: F, 2: F * 2, 4: F // 2, 6: F // 4}[flags & 6]
        self.F = F
        self.min_sub = F // self.max_sub
        self.block_align = block_align
        self.L = log2(block_align) + 4
        self.log = log
        self.small = bits <= 16                        # 16-bit coefficients and history
        self.range = 1 << (15 if self.small else 23)   # the history's clip
        self.lms = [[] for _ in range(channels)]
        self.ac_prev = [[0] * 16 for _ in range(channels)]
        self.lpc_hist = [[0] * 32 for _ in range(channels)]
        self.ave_sum = [0] * channels
        self.counter = [0] * channels
        self.out = [[] for _ in range(channels)]

    # -- frames --
    def tiles(self, b):
        """The subframe lengths, which every channel must share."""
        F = self.F
        if self.max_sub == 1:
            return [F]
        fixed = b.get(1)
        out, at = [], 0
        while at < F:
            if not fixed and self.nch > 1 and at != F - self.min_sub:
                if not all(b.get(1) for _ in range(self.nch)):
                    raise Unsupported('subframe layouts that differ between channels')
            n = self.min_sub if at == F - self.min_sub else self.min_sub * (b.get(log2(self.max_sub - 1) + 1) + 1)
            out.append(n)
            at += n
        return out

    def frame(self, b):
        start = b.pos
        subs = self.tiles(b)
        if self.drc:
            b.get(8)
        end_skip = 0
        if b.get(1):
            if b.get(1):
                b.get(log2(2 * self.F))  # a start skip: Windows ignores it
            if b.get(1):
                end_skip = b.get(log2(2 * self.F))
        self.work = [[0] * self.F for _ in range(self.nch)]  # the frame's samples as LPC sees them
        buf = [[0] * self.F for _ in range(self.nch)]        # and as each subframe finished them
        off = 0
        for n in subs:
            self.subframe(b, n, off)
            for c in range(self.nch):
                buf[c][off:off + n] = self.work[c][off:off + n]
            off += n
        more = b.get(1)
        hi = (1 << (self.bits - 1)) - 1
        for c in range(self.nch):
            self.out[c].extend(max(-hi - 1, min(hi, v)) for v in buf[c][:self.F - end_skip])
        if self.log:
            self.log('frame %d bits, subframes %s, end skip %d, more %d' % (b.pos - start, subs, end_skip, more))
        return more

    # -- subframes --
    def settings(self, b):
        nch = self.nch
        if b.get(1):
            raise Unsupported('arithmetic coding')
        self.do_ac, self.do_inter, self.do_mclms = b.get(1), b.get(1), b.get(1)
        if self.do_ac:
            self.ac_order = b.get(4) + 1
            self.ac_scaling = b.get(4)
            self.ac_coefs = [b.get(self.ac_scaling) + 1 for _ in range(self.ac_order)]
            if self.ac_order > 4 or self.ac_scaling > 12:
                raise Damaged('a fixed filter past what Windows takes')
        if self.do_mclms:
            o = self.mc_order = (b.get(4) + 1) * 2
            sc = self.mc_scaling = b.get(4)
            self.mc_coefs = [0] * (o * nch * nch)
            self.mc_cur = [0] * (nch * nch)
            if b.get(1):
                nb = b.get(ceil_log2(sc + 1)) + 2
                for i in range(len(self.mc_coefs)):
                    self.mc_coefs[i] = shifted(b.sget(nb), sc + 2 - nb)
                for i in range(nch):
                    for c in range(i):
                        self.mc_cur[i * nch + c] = shifted(b.sget(nb), sc + 2 - nb)
            self.mc_prev = [0] * (2 * o * nch)
            self.mc_upd = [0] * (2 * o * nch)
            self.mc_recent = o * nch
        send = b.get(1)
        for c in range(nch):
            ttl = b.get(3) + 1
            orders = [(b.get(7) + 1) * 8 for _ in range(ttl)]
            scalings = [b.get(4) for _ in range(ttl)]
            self.lms[c] = [Lms(o, s) for o, s in zip(orders, scalings)]
            if ttl > 4 or max(orders) > 256 or max(scalings) > 12:
                raise Damaged('LMS filters past what Windows takes')
            if send:
                for f in self.lms[c]:
                    count = b.get(ceil_log2(f.order)) + 1
                    nb = b.get(ceil_log2(f.scaling + 1)) + 2
                    for j in range(count):
                        v = shifted(b.sget(nb), f.scaling + 2 - nb)
                        if j < f.order:
                            f.coefs[j] = v
        self.movave = b.get(3)
        self.quant = b.get(8) + 1
        if self.quant > 128:
            raise Damaged('a quantiser step past what Windows takes')
        self.ac_prev = [[0] * 16 for _ in range(nch)]
        self.lpc_hist = [[0] * 32 for _ in range(nch)]
        self.ave_sum = [0] * nch

    def subframe(self, b, n, off):
        nch = self.nch
        seekable = b.get(1)
        if seekable:
            self.settings(b)
            self.counter = [0] * nch  # every transient counter cleared: a coded channel's filters set it to n
        raw = b.get(1)
        coded = [1] * nch
        lpc = 0
        if not raw:
            coded = [b.get(1) for _ in range(nch)]
            if self.lpc_bit:
                lpc = b.get(1)
                if lpc:
                    self.lpc_order = b.get(5) + 1
                    self.lpc_scaling = b.get(4)
                    if self.lpc_scaling > 14:
                        raise Damaged('an LPC scaling past what Windows takes')
                    cb = self.lpc_scaling + b.get(3) + 1
                    self.lpc_coefs = [[b.sget(cb) for _ in range(self.lpc_order)] for c in range(nch)]
        shift = b.get(5) if b.get(1) else 0
        res = [[0] * n for _ in range(nch)]
        if raw:
            res = [[b.sget(self.bits - shift) for _ in range(n)] for c in range(nch)]
        else:
            for c in range(nch):
                if coded[c]:
                    res[c], tr, pos = self.residues(b, c, n, seekable)
                    self.cascade(c, res[c], seekable, tr, pos)
            if self.do_mclms:
                self.mclms(res, n, coded)
            if self.do_inter and nch == 2 and (coded[0] or coded[1]):
                for i in range(n):
                    res[0][i] = w32(res[0][i] - (res[1][i] >> 1))
                    res[1][i] = w32(res[1][i] + res[0][i])
            if self.do_ac:
                for c in range(nch):
                    self.fixed_filter(c, res[c])
            if self.quant != 1:
                res = [[w32(v * self.quant) for v in r] for r in res]
        for c in range(nch):
            self.work[c][off:off + n] = res[c]
        if not raw and lpc:  # Windows runs it over the frame's samples [0, n), in place, whatever the subframe's place
            for c in range(nch):
                self.lpc(c, self.work[c], n, seekable)
        for c in range(nch):
            self.work[c][off:off + n] = [w32(v << shift) for v in self.work[c][off:off + n]]
        self.count_down(n, raw, coded)
        if self.log:
            self.log('  subframe %d at %d seekable %d raw %d coded %s lpc %d shift %d' % (n, off, seekable, raw, coded,
                                                                                         lpc, shift))

    def count_down(self, n, raw, coded):
        """After a subframe: the transient counters of the channels whose LMS filters didn't run stand still."""

    def residues(self, b, c, n, seekable):
        out = [0] * n
        tr = b.get(1)
        pos = b.get(log2(n)) if tr else 0
        m, i = self.movave, 0
        if seekable:
            self.ave_sum[c] = b.get(self.bits) << 6
            out[0] = b.sget(self.bits + (1 if self.do_inter else 0))
            i = 1
        for i in range(i, n):
            q = 0
            while b.get(1):
                q += 1
            if q >= 32:
                q += b.get(b.get(5) + 1)
            mean = (self.ave_sum[c] + (1 << m)) >> (m + 1)
            if mean <= 1:
                r = q
            else:
                rb = ceil_log2(mean)
                r = (q << rb) + b.get(rb)
            self.ave_sum[c] = r + self.ave_sum[c] - (self.ave_sum[c] >> m)
            out[i] = (r >> 1) ^ -(r & 1)
        return out, tr, pos

    def cascade(self, c, r, seekable, tr, pos):
        """The LMS filters, the last first, at speed 16 while the transient counter runs, else 8."""
        n = len(r)
        cnt = n if seekable else self.counter[c]
        speeds = []
        for i in range(n):
            if tr and i == pos:
                cnt = max(cnt, n // 2)
            speeds.append(16 if cnt > 0 else 8)
            if cnt > 0:
                cnt -= 1
        self.counter[c] = cnt
        for f in reversed(self.lms[c]):
            self.lms_run(f, r, speeds)

    def lms_run(self, f, r, speeds):
        o, rng = f.order, self.range
        for i in range(len(r)):
            if f.speed != speeds[i]:  # the window's update values doubled or halved (without 0x100, the first ones)
                base = f.recent if self.lpc_bit else 0
                for k in range(o):
                    u = f.upd[base + k]
                    f.upd[base + k] = u * 2 if speeds[i] > f.speed else int(u / 2)
                f.speed = speeds[i]
            resid = r[i]
            s = sign(resid)
            rc = f.recent
            acc = w32(1 << ((f.scaling - 1) & 31))  # 2^(scaling - 1), the shift count mod 32
            for k in range(o):
                acc += f.coefs[k] * f.prev[rc + k]
                f.coefs[k] += s * f.upd[rc + k]
                if self.small:
                    f.coefs[k] = ((f.coefs[k] + 32768) & 0xffff) - 32768
            inp = w32(resid + (w32(acc) >> f.scaling))
            if f.recent:
                f.recent -= 1
            else:
                f.prev[o:] = f.prev[:o]
                f.upd[o:] = f.upd[:o]
                f.recent = o - 1
            rc = f.recent
            f.prev[rc] = max(-rng, min(rng - 1, inp))
            f.upd[rc] = sign(inp) * f.speed
            f.upd[rc + (o >> 4)] >>= 2
            f.upd[rc + (o >> 3)] >>= 1
            r[i] = inp

    def mclms(self, res, n, coded):
        nch, o, sc, rng = self.nch, self.mc_order, self.mc_scaling, self.range
        w = o * nch
        for i in range(n):
            resid = [res[c][i] for c in range(nch)]
            for c in range(nch):
                if not coded[c]:
                    continue
                p = sum(self.mc_prev[k + self.mc_recent] * self.mc_coefs[k + w * c] for k in range(w))
                p += sum(res[k][i] * self.mc_cur[k + nch * c] for k in range(c))
                res[c][i] = w32(res[c][i] + (w32(p + ((1 << sc) >> 1)) >> sc))
            for c in range(nch):
                if coded[c] and resid[c]:
                    s = sign(resid[c])
                    for k in range(w):
                        self.mc_coefs[k + c * w] += s * self.mc_upd[self.mc_recent + k]
                    for j in range(c):
                        self.mc_cur[c * nch + j] += s * sign(res[j][i])
            for c in range(nch - 1, -1, -1):
                self.mc_recent -= 1
                self.mc_prev[self.mc_recent] = max(-rng, min(rng - 1, res[c][i]))
                self.mc_upd[self.mc_recent] = sign(res[c][i])
            if self.mc_recent == 0:
                self.mc_prev[w:] = self.mc_prev[:w]
                self.mc_upd[w:] = self.mc_upd[:w]
                self.mc_recent = w

    def fixed_filter(self, c, r):
        o, sc, co, prev = self.ac_order, self.ac_scaling, self.ac_coefs, self.ac_prev[c]
        n = len(r)
        for i in range(n):
            p = 0
            for j in range(o):
                k = i - j - 1
                p = w32(p + co[j] * (r[k] if k >= 0 else prev[-k - 1]))
            r[i] = w32(r[i] + (p >> sc))
        old = list(prev)
        for j in range(o):
            prev[j] = r[n - 1 - j] if n - 1 - j >= 0 else old[j - n]

    def lpc(self, c, r, n, seekable):
        """x -= (sum c x[-1-j]) >> scaling over r[0:n]; a seekable subframe starts with fixed predictors (none,
        x[-1], 2 x[-1] - x[-2]) until it has order samples; otherwise the history is where LPC last stopped."""
        o, sc, co, h = self.lpc_order, self.lpc_scaling, self.lpc_coefs[c], self.lpc_hist[c]
        for i in range(n):
            if seekable and i < o:
                p = 0 if i == 0 else h[0] if i == 1 else w32(2 * h[0] - h[1])
            else:
                acc = 0
                for j in range(o):
                    acc = w32(acc + co[j] * h[j])
                p = -(acc >> sc)
            r[i] = w32(r[i] + p)
            h.insert(0, r[i])
            h.pop()

    # -- packets --
    def decode(self, data):
        """Whole packets: frames follow on across packets; a frame whose last bit says no other frame begins in the
        packet it began in sends the next to the new frames of the packet it ended in (or the next one). Returns
        (samples, frames)."""
        A = self.block_align
        hdr = 6 + self.L
        npk = len(data) // A
        bits = ''.join(format(x, '08b') for x in data[:npk * A])
        P = A * 8 - hdr
        cat = ''.join(bits[k * A * 8 + hdr:(k + 1) * A * 8] for k in range(npk))
        counts = [int(bits[k * A * 8 + 6:k * A * 8 + hdr], 2) for k in range(npk)]
        b = Bits(cat)
        b.pos = counts[0] if npk else 0
        frames = 0
        while npk and b.pos < len(cat):
            pk = b.pos // P
            if counts[pk] >= P and b.pos == pk * P + counts[pk]:
                break
            try:
                more = self.frame(b)
            except (EOFError, Damaged):
                break
            frames += 1
            if not more:
                end = (b.pos - 1) // P
                nxt = end if end > pk else pk + 1
                if nxt >= npk or counts[nxt] >= P:
                    break
                b.pos = nxt * P + counts[nxt]
        return np.array(self.out, dtype=np.int64).T.reshape(-1, self.nch), frames
