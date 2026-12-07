# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Clips for tests\\run_tests.ps1 and tests\\mpeg4_check.py: real pictures in MPEG-4 Part 2, and the files around them.

A small encoder on top of the model encoders (enc, penc, benc: each writes a frame's bits and works out the
picture a decoder following the measured rules gives): motion search, mode choice and quantisation pick what to
write, the models write it. Pictures come from a video GVG decodes (its first frames, a quarter of the size).

Two streams: 'asp' (H.263 quantisation, half samples, two B frames between anchors, four-vector and intra
macroblocks in P frames, quant changes) and 'qpel' (quarter samples, MPEG quantisation with a loaded inter matrix,
one B frame). They go into AVI (in decode order as Xvid writes it, and packed as DivX does), MP4 and Matroska,
and 'asp' into MPEG-TS (tests\\mp42ts.py) and, as the packed AVI's video, into Matroska the way AVI's goes there
(V_MS/VFW/FOURCC, times in decode order).
expected.json has each clip's frames (MD5 of each I420 picture, display order) as the models say. The streams are
also checked here: GVG's decoder (build\\mp4vtest.dll) must give the models' pictures exactly, Windows' within
its IDCT's 1.

Usage: clips.py DIR SOURCE_VIDEO [--frames N] [--size WxH] [--only asp,qpel]
  (other sizes, for timing the decoder: multiples of 16, the source's size divided by a whole number, cropped)
"""
import hashlib, json, os, struct, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)  # also under python -I
sys.path.insert(0, os.path.join(HERE, '..', '..', 'tests'))
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view
import benc, enc, gmc, ifr, mc, penc
from mp4vlib import Bits, Vol, vos_vo_vol, vop_header, ours, decode
import mp42mkv as M

GVG = os.path.join(HERE, '..', '..', 'build', 'gvg.exe')
DEF = json.load(open(os.path.join(HERE, 'data', 'default_matrices.json')))
ZIGZAG = np.array(ifr.ZIGZAG)
_c = np.array([[np.sqrt(0.5) if u == 0 else 1.0 for u in range(8)]])
KDCT = np.cos(np.outer(2 * np.arange(8) + 1, np.arange(8)) * np.pi / 16) * _c  # [x, u], as ifr.idct_float
FPS = 30
W, H = 320, 176
MARGIN = 8  # vectors may reach this far past the picture's edges (Windows' right edge goes wrong further out)


def fdct(x):
    return KDCT.T @ x @ KDCT / 4


# ---------------------------------------------------------------------------------------------- source pictures
def source_frames(path, n, work):
    """The first n frames, a quarter of the size (box filter), cropped to W x H: [(y, u, v)] of ints."""
    tmp = os.path.join(work, 'source.yuv')
    subprocess.run([GVG, '--compare', path, '--software', '--yuv', tmp, '--frames', str(n)], capture_output=True,
                   timeout=600)
    d = open(tmp, 'rb').read()
    for _ in range(40):  # a file this new may still be held (being scanned)
        try:
            os.remove(tmp)
            break
        except PermissionError:
            time.sleep(0.5)
    out, at = [], 0
    while at + 12 <= len(d) and len(out) < n:
        w, h, bps = struct.unpack('<3I', d[at:at + 12])
        at += 12
        cw, ch = (w + 1) // 2, (h + 1) // 2
        size = w * h + 2 * cw * ch
        f = np.frombuffer(d[at:at + size], np.uint8)
        at += size
        planes = [f[:w * h].reshape(h, w), f[w * h:w * h + cw * ch].reshape(ch, cw), f[w * h + cw * ch:].reshape(ch, cw)]
        res = []
        for i, p in enumerate(planes):
            tw, th = (W, H) if i == 0 else (W // 2, H // 2)
            s = p.shape[1] // tw
            q = p[:p.shape[0] // s * s, :tw * s].astype(float).reshape(p.shape[0] // s, s, tw, s).mean(axis=(1, 3))
            top = (q.shape[0] - th) // 2
            res.append(np.floor(q[top:top + th] + 0.5).astype(int))
        out.append(res)
    if len(out) < n:
        raise SystemExit('only %d frames from %s' % (len(out), path))
    return out


# ---------------------------------------------------------------------------------------------- quantisation
def intra_levels(blk, qp, chroma, mpeg):
    F = fdct(blk.astype(float)).flatten()
    L = np.zeros(64, int)
    L[0] = int(np.clip(np.floor(F[0] / enc.dc_scaler(qp, chroma) + 0.5), 1, 254))
    if mpeg is None:
        a = np.floor(np.abs(F[1:]) / (2 * qp))
    else:
        a = np.floor(8 * np.abs(F[1:]) / (np.array(mpeg[0][1:]) * qp) + 0.5)
    L[1:] = (np.sign(F[1:]) * np.clip(a, 0, 200)).astype(int)
    return L


def inter_coefs(res, qp, mpeg, scan=None):
    """(scan position, level) pairs; scan: the order (zigzag, or the alternate vertical scan)."""
    order = ZIGZAG if scan is None else np.array(scan)
    F = fdct(res.astype(float)).flatten()
    if mpeg is None:
        a = np.floor((np.abs(F) - qp / 2) / (2 * qp))
    else:
        a = np.floor((16 * np.abs(F) / (np.array(mpeg[1]) * qp) - 1) / 2)
    a = (np.sign(F) * np.clip(a, 0, 200)).astype(int)
    return [(pos, int(a[order[pos]])) for pos in range(64) if a[order[pos]]]


def blocks_of(planes, mx, my):
    y0, x0 = 16 * my, 16 * mx
    out = [planes[0][y0 + 8 * (k // 2):y0 + 8 * (k // 2) + 8, x0 + 8 * (k % 2):x0 + 8 * (k % 2) + 8] for k in range(4)]
    out += [planes[i][y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8] for i in (1, 2)]
    return out


def mb_coefs(cur, pred, mx, my, qp, mpeg, scan=None):
    """Residual coefficients of a macroblock: cur and pred as six 8x8 blocks."""
    return [inter_coefs(c.astype(int) - p.astype(int), qp, mpeg, scan) for c, p in zip(cur, pred)]


def field_blocks(planes, mx, my):
    """The macroblock's six blocks with field DCT: luma 0/1 the top field's rows, 2/3 the bottom's."""
    y0, x0 = 16 * my, 16 * mx
    y = planes[0][y0:y0 + 16, x0:x0 + 16]
    out = [y[k // 2::2, 8 * (k % 2):8 * (k % 2) + 8] for k in range(4)]
    return out + [planes[i][y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8] for i in (1, 2)]


def field_split(y16):
    """Field DCT's luma blocks of a 16x16 area."""
    return [y16[k // 2::2, 8 * (k % 2):8 * (k % 2) + 8] for k in range(4)]


def wants_field(y16, mx=0, my=0, t=0):
    """Field DCT when the rows of each field are more alike than neighbouring rows, and on a third of the macroblocks
    anyway (the source is progressive: the clips are there to test the tools)."""
    y = y16.astype(int)
    frame = np.abs(np.diff(y, axis=0)).sum()
    field = np.abs(np.diff(y[0::2], axis=0)).sum() + np.abs(np.diff(y[1::2], axis=0)).sum()
    return field * 1.2 < frame or (mx + 2 * my + t) % 3 == 0


def split(pred):
    """[y 16x16, u 8x8, v 8x8] to six 8x8 blocks."""
    y = pred[0]
    return [y[8 * (k // 2):8 * (k // 2) + 8, 8 * (k % 2):8 * (k % 2) + 8] for k in range(4)] + [pred[1], pred[2]]


# ---------------------------------------------------------------------------------------------- motion search
class Ref:
    """A reference picture: padded luma for the whole-sample search."""
    P = 48

    def __init__(self, planes):
        self.planes = planes
        self.pad = np.pad(planes[0], self.P, mode='edge').astype(np.int32)


def full_search(cur, ref, x0, y0, n, R):
    """The best whole-sample vector (pixels) within R, the block staying within MARGIN of the picture."""
    P = ref.P
    region = ref.pad[P + y0 - R:P + y0 + R + n, P + x0 - R:P + x0 + R + n]
    sad = np.abs(sliding_window_view(region, (n, n)) - cur.astype(np.int32)).sum(axis=(2, 3))
    d = np.arange(-R, R + 1)
    okx = (x0 + d >= -MARGIN) & (x0 + d + n <= W + MARGIN)
    oky = (y0 + d >= -MARGIN) & (y0 + d + n <= H + MARGIN)
    sad = np.where(oky[:, None] & okx[None, :], sad, 1 << 30)
    sad = sad + 2 * (np.abs(d)[:, None] + np.abs(d)[None, :])  # a little toward short vectors
    iy, ix = np.unravel_index(int(np.argmin(sad)), sad.shape)
    return int(d[ix]), int(d[iy])


def within(x0, y0, n, mvx, mvy, unit):
    """The block moved by the vector (in 1/unit samples, rounded out) stays within MARGIN."""
    lx, ly = x0 + mvx // unit, y0 + mvy // unit
    return lx >= -MARGIN and ly >= -MARGIN and lx + n + 1 <= W + MARGIN and ly + n + 1 <= H + MARGIN


def half_search(cur, ref, x0, y0, n, R, rounding=0):
    """The best vector in half samples (mc.predict, the model's half-sample prediction)."""
    fx, fy = full_search(cur, ref, x0, y0, n, R)
    best, bv = None, None
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            vx, vy = 2 * fx + dx, 2 * fy + dy
            if not within(x0, y0, n, vx, vy, 2):
                continue
            p = mc.predict(ref.planes[0], x0, y0, n, n, vx, vy, rounding)
            s = int(np.abs(p - cur).sum())
            if best is None or s < best:
                best, bv = s, (vx, vy)
    return bv, best


def quarter_refine(cur, ref, x0, y0, n, hv, rnd=0):
    """From a half-sample vector to quarter samples: the best of a few around it (exact quarter prediction)."""
    import qpel
    best, bv = None, None
    for dx, dy in ((0, 0), (1, 0), (-1, 0), (0, 1), (0, -1), (1, 1)):
        vx, vy = 2 * hv[0] + dx, 2 * hv[1] + dy
        if not within(x0, y0, n, vx, vy, 4):
            continue
        p = qpel.predict(ref.planes[0], x0, y0, n, vx, vy, rnd)
        s = int(np.abs(p - cur).sum())
        if best is None or s < best:
            best, bv = s, (vx, vy)
    return bv, best


# ---------------------------------------------------------------------------------------------- the encoder
class Stream:
    def __init__(self, vol, qp, nb, gop, mpeg=None, quarter=False, fcode=2, packets_every=0, gmc_points=0):
        self.v, self.qp, self.nb, self.gop, self.mpeg, self.quarter, self.fcode = vol, qp, nb, gop, mpeg, quarter, fcode
        self.packets_every = packets_every  # a video packet every this many macroblocks (0: none)
        self.gmc_points = gmc_points        # P frames as S VOPs with this many warping points (0: none)
        self.alt = 1 if vol.interlaced else 0  # interlaced streams in the alternate vertical scan
        self.units = []  # decode order: (display index, type, bytes, key)
        self.pictures = {}  # display index -> model planes

    def time_arg(self, t, base_t):
        """vop_header's time: whole seconds since base_t's second, then t's increment."""
        r = self.v.resolution
        return (t // r - base_t // r) * r + t % r

    def encode(self, frames):
        n = len(frames)
        anchors = list(range(0, n, self.nb + 1))
        prev = None  # (display index, picture, frame object)
        last_anchor_t = 0
        for j, a in enumerate(anchors):
            key = a % self.gop == 0
            if key:
                fr = self.iframe(frames[a], a, first=j == 0, base=last_anchor_t)
            else:
                fr = self.pframe(frames[a], a, prev, base=last_anchor_t, rounding=j % 2)
            self.pictures[a] = fr.picture
            self.units.append((a, 'IP'[not key], fr.unit, key))
            if prev is not None:
                for bidx in range(prev[0] + 1, a):
                    bf = self.bframe(frames[bidx], bidx, prev, (a, fr.picture, fr), base=prev[0])
                    self.pictures[bidx] = bf.picture
                    self.units.append((bidx, 'B', bf.unit, False))
            prev = (a, fr.picture, fr)
            last_anchor_t = a

    def packets(self):
        n = (W // 16) * (H // 16)
        return {i: False for i in range(self.packets_every, n, self.packets_every)} if self.packets_every else {}

    def config(self):
        """The stream's headers (VOS to VOL): the first unit up to its VOP."""
        u = self.units[0][2]
        return u[:u.index(b'\x00\x00\x01\xb6')]

    # I frames
    def iframe(self, pic, t, first, base):
        v = self.v
        mbs = []
        for my in range(H // 16):
            row = []
            for mx in range(W // 16):
                qp = self.qp + (0, 1, 0, -1)[(mx + 3 * my) % 4]
                field = v.interlaced and wants_field(pic[0][16 * my:16 * my + 16, 16 * mx:16 * mx + 16], mx, my, t)
                blks = field_blocks(pic, mx, my) if field else blocks_of(pic, mx, my)
                row.append(dict(qp=qp, ac_pred=(mx + my) % 2 == 1, field=field,
                                blocks=[intra_levels(b, qp, k >= 4, self.mpeg) for k, b in enumerate(blks)]))
            mbs.append(row)
        fr = enc.IFrame(v, mbs, self.qp)
        fr.time = self.time_arg(t, base)
        fr.mpeg = self.mpeg
        fr.packets = self.packets()
        fr.alt_scan, fr.top_first = self.alt, 1
        fr.unit = fr.encode(vos_vo_vol(v) if first else Bits())
        return fr

    # P frames
    def p_predict(self, ref, x0, y0, mvs, nv, rounding):
        """As penc.PFrame.encode predicts: [y 16x16, u, v]."""
        y = np.zeros((16, 16), int)
        if self.quarter:
            import qpel
            if nv == 1:
                y = qpel.predict(ref[0], x0, y0, 16, *mvs[0], rounding, 'sep')
            else:
                for k in range(4):
                    y[8 * (k // 2):8 * (k // 2) + 8, 8 * (k % 2):8 * (k % 2) + 8] = qpel.predict(
                        ref[0], x0 + 8 * (k % 2), y0 + 8 * (k // 2), 8, *mvs[k], rounding, 'sep')
            cx, cy = penc.qpel_chroma(mvs if nv == 4 else [mvs[0]] * 4, nv)
        else:
            for k in range(4):
                y[8 * (k // 2):8 * (k // 2) + 8, 8 * (k % 2):8 * (k % 2) + 8] = mc.predict(
                    ref[0], x0 + 8 * (k % 2), y0 + 8 * (k // 2), 8, 8, *mvs[k if nv == 4 else 0], rounding)
            if nv == 1:
                cx, cy = mc.chroma_mv(mvs[0][0]), mc.chroma_mv(mvs[0][1])
            else:
                cx, cy = penc.chroma4(sum(x for x, _ in mvs)), penc.chroma4(sum(q for _, q in mvs))
        u = mc.predict(ref[1], x0 // 2, y0 // 2, 8, 8, cx, cy, rounding)
        w = mc.predict(ref[2], x0 // 2, y0 // 2, 8, 8, cx, cy, rounding)
        return [y, u, w]

    def vector(self, cur, ref, x0, y0, n, R, rounding):
        hv, s = half_search(cur, ref, x0, y0, n, R, rounding)
        if self.quarter:
            return quarter_refine(cur, ref, x0, y0, n, hv, rounding)
        return hv, s

    def pframe(self, pic, t, prev, base, rounding):
        v = self.v
        ref = Ref(prev[1])
        mbs = []
        qp = self.qp
        scan = enc.SCANS['from_left'] if self.alt else None
        sprite, warped = None, None
        if self.gmc_points:  # an S VOP: the warp at the median vector of the macroblocks (and the others unmoved)
            vs = [self.vector(pic[0][16 * my:16 * my + 16, 16 * mx:16 * mx + 16], ref, 16 * mx, 16 * my, 16, 6, rounding)[0]
                  for my in range(H // 16) for mx in range(W // 16)]
            unit = 2 if self.quarter else 1  # the points are in half samples
            med = (int(np.median([x for x, _ in vs])) // unit, int(np.median([y for _, y in vs])) // unit)
            sprite = [med] + [(0, 0)] * (self.gmc_points - 1)
            warped = gmc.predict(prev[1], v, sprite, rounding)
        lim = 16 * (1 << (self.fcode - 1)) // (2 if self.quarter else 1) - 2  # whole samples the vectors may reach
        R = min(10, lim)
        for my in range(H // 16):
            row = []
            for mx in range(W // 16):
                x0, y0 = 16 * mx, 16 * my
                cur = blocks_of(pic, mx, my)
                cy16 = pic[0][y0:y0 + 16, x0:x0 + 16]
                mv, sad16 = self.vector(cy16, ref, x0, y0, 16, R, rounding)
                # four vectors: each 8x8 block on its own
                mv4, sad4 = [], 0
                for k in range(4):
                    bx, by = x0 + 8 * (k % 2), y0 + 8 * (k // 2)
                    b, s = self.vector(cy16[8 * (k // 2):8 * (k // 2) + 8, 8 * (k % 2):8 * (k % 2) + 8], ref, bx, by, 8, R, rounding)
                    mv4.append(b)
                    sad4 += s
                intra_cost = int(np.abs(cy16 - cy16.mean()).sum())
                target = self.qp + (0, 1, 0, -1, 2, 0)[(mx + 2 * my) % 6]
                field = v.interlaced and wants_field(cy16, mx, my, t)
                cur_f = field_blocks(pic, mx, my) if field else cur
                gpred = None
                if warped is not None:
                    gpred = [warped[0][y0:y0 + 16, x0:x0 + 16], warped[1][y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8],
                             warped[2][y0 // 2:y0 // 2 + 8, x0 // 2:x0 // 2 + 8]]
                    gsad = int(np.abs(gpred[0] - cy16).sum())
                if intra_cost + 600 < min(sad16, sad4):
                    dq = int(np.clip(target - qp, -2, 2))
                    qp += dq
                    m = dict(kind='intra', dq=dq, ac_pred=(mx + my) % 2 == 0, field=field,
                             levels=[intra_levels(b, qp, k >= 4, self.mpeg) for k, b in enumerate(cur_f)])
                elif gpred is not None and gsad <= min(sad16, sad4) + 64:  # the warped reference
                    pr = (field_split(gpred[0]) if field else split(gpred)[:4]) + [gpred[1], gpred[2]]
                    coefs = mb_coefs(cur_f, pr, mx, my, qp, self.mpeg, scan)
                    m = dict(kind='skip') if not any(coefs) else dict(kind='gmc', dq=0, coefs=coefs, field=field)
                elif sad4 + 250 < sad16:
                    pred = self.p_predict(prev[1], x0, y0, mv4, 4, rounding)
                    pr = (field_split(pred[0]) + [pred[1], pred[2]]) if field else split(pred)
                    m = dict(kind='inter4', dq=0, mvs=mv4, coefs=mb_coefs(cur_f, pr, mx, my, qp, self.mpeg, scan), field=field)
                else:
                    fp = None
                    pred = self.p_predict(prev[1], x0, y0, [mv] * 4, 1, rounding)
                    if v.interlaced and not self.quarter:  # field prediction, each field from its own, if it predicts better
                        fv = (mv[0], int(mv[1] / 2))
                        if within(x0, y0, 16, fv[0], 2 * fv[1], 2):
                            fy = np.zeros((16, 16), int)
                            for f in (0, 1):
                                fy[f::2] = mc.predict_field(prev[1][0], x0, y0 // 2, 16, 8, fv[0], fv[1], f, rounding)
                            if np.abs(fy - cy16).sum() + 32 < np.abs(pred[0] - cy16).sum() or (mx + my + t) % 4 == 1:
                                fp = dict(sel=(0, 1), mvs=[fv, fv])  # (a quarter of them anyway, as above)
                                cx, cy_ = mc.chroma_mv(fv[0]), mc.chroma_mv(fv[1])
                                pu, pv = np.zeros((8, 8), int), np.zeros((8, 8), int)
                                for f in (0, 1):
                                    pu[f::2] = mc.predict_field(prev[1][1], x0 // 2, y0 // 4, 8, 4, cx, cy_, f, rounding)
                                    pv[f::2] = mc.predict_field(prev[1][2], x0 // 2, y0 // 4, 8, 4, cx, cy_, f, rounding)
                                pred = [fy, pu, pv]
                    pr = (field_split(pred[0]) + [pred[1], pred[2]]) if field else split(pred)
                    dq = int(np.clip(target - qp, -2, 2))
                    coefs = mb_coefs(cur_f, pr, mx, my, qp + dq, self.mpeg, scan) if dq else None
                    if not dq or not any(coefs):
                        dq = 0
                        coefs = mb_coefs(cur_f, pr, mx, my, qp, self.mpeg, scan)
                    qp += dq
                    if mv == (0, 0) and not dq and not any(coefs) and warped is None and not fp:
                        m = dict(kind='skip')
                    else:
                        m = dict(kind='inter', dq=dq, mvs=[mv] * 4, coefs=coefs, field=field and any(coefs), fpred=fp)
                row.append(m)
            mbs.append(row)
        pf = penc.PFrame(v, mbs, self.qp, fcode=self.fcode, rounding=rounding, time=self.time_arg(t, base))
        pf.mpeg = self.mpeg
        pf.qpel = self.quarter
        pf.packets = self.packets()
        pf.alt_scan, pf.top_first = self.alt, 1
        pf.sprite = sprite
        pf.unit = pf.encode(prev[1])
        return pf

    # B frames
    def bframe(self, pic, t, past, future, base):
        v = self.v
        fut_obj = future[2]
        if isinstance(fut_obj, enc.IFrame):  # an I frame's macroblocks are all intra: no skips, no vectors
            class Stand:
                mbs = [[dict(kind='intra', mvs=[(0, 0)] * 4) for _ in range(W // 16)] for _ in range(H // 16)]
            fut_obj = Stand()
        trd, trb = future[0] - past[0], t - past[0]
        qp0 = min(31, self.qp + 2)
        bf = benc.BFrame(v, [], qp0, fut_obj, trb, trd, self.time_arg(t, base), self.fcode, self.fcode)
        bf.qpel = self.quarter
        bf.mpeg = self.mpeg
        bf.alt_scan, bf.top_first = self.alt, 1
        scan = enc.SCANS['from_left'] if self.alt else None
        rp, rf = Ref(past[1]), Ref(future[1])
        lim = 16 * (1 << (self.fcode - 1)) // (2 if self.quarter else 1) - 2
        R = min(10, lim)
        qp = qp0
        for my in range(H // 16):
            row = []
            for mx in range(W // 16):
                x0, y0 = 16 * mx, 16 * my
                col, colkind = bf.colocated(my, mx)
                if colkind == 'skip':
                    row.append(dict(kind='direct'))  # skipped by the rule: nothing written
                    continue
                cur = blocks_of(pic, mx, my)
                cy16 = pic[0][y0:y0 + 16, x0:x0 + 16]
                fmv, _ = self.vector(cy16, rp, x0, y0, 16, R, 0)
                bmv, _ = self.vector(cy16, rf, x0, y0, 16, R, 0)
                cands = {}
                cands['fwd'] = bf.predict4(past[1], x0, y0, [fmv] * 4, one=True)
                cands['back'] = bf.predict4(future[1], x0, y0, [bmv] * 4, one=True)
                cands['interp'] = [(a + c + 1) >> 1 for a, c in zip(cands['fwd'], cands['back'])]
                fv, bv = [], []
                for (cx, cyv) in col:
                    fx, fy = benc.tdiv(trb * cx, trd), benc.tdiv(trb * cyv, trd)
                    fv.append((fx, fy))
                    bv.append((benc.tdiv((trb - trd) * cx, trd), benc.tdiv((trb - trd) * cyv, trd)))
                if all(within(x0 + 8 * (k % 2), y0 + 8 * (k // 2), 8, *fv[k], 4 if self.quarter else 2) and
                       within(x0 + 8 * (k % 2), y0 + 8 * (k // 2), 8, *bv[k], 4 if self.quarter else 2) for k in range(4)):
                    pf_ = bf.predict4(past[1], x0, y0, fv)
                    pb_ = bf.predict4(future[1], x0, y0, bv)
                    cands['direct'] = [(a + c + 1) >> 1 for a, c in zip(pf_, pb_)]
                cost = {k: int(np.abs(p[0] - cy16).sum()) - (300 if k == 'direct' else 0) for k, p in cands.items()}
                kind = min(cost, key=cost.get)
                field = v.interlaced and wants_field(cy16, mx, my, t)
                pred = (field_split(cands[kind][0]) + [cands[kind][1], cands[kind][2]]) if field else split(cands[kind])
                if field:
                    cur = field_blocks(pic, mx, my)
                m = dict(kind=kind, fmv=fmv, bmv=bmv, delta=(0, 0), field=field)
                dq = 0
                if kind != 'direct':
                    dq = (0, 2, 0, -2)[(mx + my) % 4]
                    if not 1 <= qp + dq <= 31:
                        dq = 0
                coefs = mb_coefs(cur, pred, mx, my, qp + dq, self.mpeg, scan)
                if dq and not any(coefs):
                    dq = 0
                    coefs = mb_coefs(cur, pred, mx, my, qp, self.mpeg, scan)
                m['coefs'] = coefs
                m['dq'] = dq
                if any(coefs) and kind != 'direct':
                    qp += dq
                row.append(m)
            bf.mbs.append(row)
        bf.unit = bf.encode(past[1], future[1])
        return bf


def nvop(v, t):
    """DivX's placeholder: a P VOP with nothing coded."""
    b = vop_header(v, 'P', t % v.resolution, 1, coded=False)
    return b.bytes()


# ---------------------------------------------------------------------------------------------- containers
def avi(path, chunks, fourcc, fps=FPS):
    """chunks: [(bytes, key)], one per frame time."""
    cc = fourcc.encode()
    n = len(chunks)
    big = max(len(c) for c, _ in chunks)

    def ck(i, d):
        return i + struct.pack('<I', len(d)) + d + (b'\0' if len(d) & 1 else b'')

    def lst(kind, *parts):
        body = kind + b''.join(parts)
        return b'LIST' + struct.pack('<I', len(body)) + body
    avih = struct.pack('<10I4I', 1000000 // fps, 0, 0, 0x10, n, 0, 1, big, W, H, 0, 0, 0, 0)
    strh = b'vids' + cc + struct.pack('<IHHIIIIIIiI4h', 0, 0, 0, 0, 1, fps, 0, n, big, -1, 0, 0, 0, W, H)
    strf = struct.pack('<IiiHH4sIiiII', 40, W, H, 1, 24, cc, W * H * 3, 0, 0, 0, 0)
    hdrl = lst(b'hdrl', ck(b'avih', avih), lst(b'strl', ck(b'strh', strh), ck(b'strf', strf)))
    movi_body, idx = b'', b''
    for data, key in chunks:
        off = 4 + len(movi_body)  # from the 'movi' fourcc
        idx += b'00dc' + struct.pack('<III', 0x10 if key else 0, off, len(data))
        movi_body += ck(b'00dc', data)
    body = b'AVI ' + hdrl + lst(b'movi', movi_body) + ck(b'idx1', idx)
    open(path, 'wb').write(b'RIFF' + struct.pack('<I', len(body)) + body)


def mp4(path, s):
    """Samples in decode order, composition offsets for the display order (and an edit list taking out the delay)."""
    def box(t, *parts):
        body = b''.join(parts)
        return struct.pack('>I', 8 + len(body)) + t + body

    def full(t, ver, flags, *parts):
        return box(t, struct.pack('>I', ver << 24 | flags), *parts)

    def desc(tag, body):
        k = len(body)
        return bytes([tag, 0x80 | (k >> 21) & 0x7f, 0x80 | (k >> 14) & 0x7f, 0x80 | (k >> 7) & 0x7f, k & 0x7f]) + body
    units = s.units
    n = len(units)
    cfg = s.config()
    samples = [u[2][len(cfg):] if i == 0 else u[2] for i, u in enumerate(units)]
    delay = max(i - u[0] for i, u in enumerate(units)) if units else 0
    delay = max(delay, 1)
    dur = n
    esds = full(b'esds', 0, 0, desc(3, struct.pack('>HB', 1, 0) + desc(4, struct.pack('>BB3sII', 0x20, 0x11, b'\0\x10\0', 0, 0) +
                                                                        desc(5, cfg)) + desc(6, b'\x02')))
    entry = box(b'mp4v', b'\0' * 6 + struct.pack('>H', 1) + b'\0' * 16 + struct.pack('>HHIIIH', W, H, 0x480000, 0x480000, 0, 1) +
                b'\0' * 32 + struct.pack('>Hh', 24, -1), esds)
    stsd = full(b'stsd', 0, 0, struct.pack('>I', 1), entry)
    stts = full(b'stts', 0, 0, struct.pack('>III', 1, n, 1))
    ctts = full(b'ctts', 0, 0, struct.pack('>I', n), b''.join(struct.pack('>II', 1, u[0] + delay - i) for i, u in enumerate(units)))
    keys = [i + 1 for i, u in enumerate(units) if u[3]]
    stss = full(b'stss', 0, 0, struct.pack('>I', len(keys)), b''.join(struct.pack('>I', k) for k in keys))
    stsc = full(b'stsc', 0, 0, struct.pack('>IIII', 1, 1, n, 1))
    stsz = full(b'stsz', 0, 0, struct.pack('>II', 0, n), b''.join(struct.pack('>I', len(x)) for x in samples))

    def moov(mdat_at):
        stco = full(b'stco', 0, 0, struct.pack('>II', 1, mdat_at))
        stbl = box(b'stbl', stsd, stts, ctts, stss, stsc, stsz, stco)
        dinf = box(b'dinf', full(b'dref', 0, 0, struct.pack('>I', 1), full(b'url ', 0, 1)))
        minf = box(b'minf', full(b'vmhd', 0, 1, b'\0' * 8), dinf, stbl)
        mdhd = full(b'mdhd', 0, 0, struct.pack('>IIIIHH', 0, 0, FPS, dur, 0x55c4, 0))
        hdlr = full(b'hdlr', 0, 0, b'\0' * 4 + b'vide' + b'\0' * 12 + b'VideoHandler\0')
        mdia = box(b'mdia', mdhd, hdlr, minf)
        matrix = struct.pack('>9I', 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000)
        tkhd = full(b'tkhd', 0, 3, struct.pack('>IIIII', 0, 0, 1, 0, dur * 1000 // FPS) + b'\0' * 8 +
                    struct.pack('>hhhH', 0, 0, 0, 0) + matrix + struct.pack('>II', W << 16, H << 16))
        elst = full(b'elst', 0, 0, struct.pack('>IIiI', 1, dur * 1000 // FPS, delay, 0x10000))
        trak = box(b'trak', tkhd, box(b'edts', elst), mdia)
        mvhd = full(b'mvhd', 0, 0, struct.pack('>IIII', 0, 0, 1000, dur * 1000 // FPS) + struct.pack('>IH', 0x10000, 0x100) +
                    b'\0' * 10 + matrix + b'\0' * 24 + struct.pack('>I', 2))
        return box(b'moov', mvhd, trak)
    ftyp = box(b'ftyp', b'isom', struct.pack('>I', 0x200), b'isom', b'mp41')
    m = moov(0)
    mdat_at = len(ftyp) + len(m) + 8
    open(path, 'wb').write(ftyp + moov(mdat_at) + box(b'mdat', b''.join(samples)))


def mkv(path, s, vfw=None):
    """Matroska's own way (V_MPEG4/ISO/ASP): the headers as CodecPrivate, blocks in decode order with display
    times, a cluster from each I frame, cues for them. Or with vfw = (chunks, fourcc), as AVI's video goes into
    Matroska unchanged (V_MS/VFW/FOURCC): a BITMAPINFOHEADER as CodecPrivate, AVI's chunks as blocks at their
    chunks' times, which are in decode order."""
    units = s.units
    cfg = s.config()
    ms = lambda i: (i * 1000 + FPS // 2) // FPS
    info = M.el(0x1549A966, M.uint(0x2AD7B1, 1000000) + M.flt(0x4489, float(ms(len(units)))) +
                M.string(0x4D80, 'GVG clips.py') + M.string(0x5741, 'GVG clips.py'))
    video = M.el(0xE0, M.uint(0xB0, W) + M.uint(0xBA, H))
    if vfw:
        bih = struct.pack('<IiiHH4sIiiII', 40, W, H, 1, 24, vfw[1].encode(), W * H * 3, 0, 0, 0, 0)
        codec = M.string(0x86, 'V_MS/VFW/FOURCC') + M.el(0x63A2, bih)
        blocks = [(i, data, key) for i, (data, key) in enumerate(vfw[0])]
    else:
        codec = M.string(0x86, 'V_MPEG4/ISO/ASP') + M.el(0x63A2, cfg)
        blocks = [(disp, data[len(cfg):] if i == 0 else data, key) for i, (disp, typ, data, key) in enumerate(units)]
    entry = M.el(0xAE, M.uint(0xD7, 1) + M.uint(0x73C5, 1) + M.uint(0x83, 1) + codec +
                 M.uint(0x23E383, 1000000000 // FPS) + video)
    tracks = M.el(0x1654AE6B, entry)
    clusters, cues, at = [], [], len(info) + len(tracks)
    group = []

    def flush():
        nonlocal at
        if not group:
            return
        tc = ms(group[0][0])
        body = M.uint(0xE7, tc)
        for disp, data, key in group:
            body += M.el(0xA3, b'\x81' + struct.pack('>hB', ms(disp) - tc, 0x80 if key else 0) + data)
        c = M.el(0x1F43B675, body)
        cues.append(M.el(0xBB, M.uint(0xB3, tc) + M.el(0xB7, M.uint(0xF7, 1) + M.uint(0xF1, at))))
        clusters.append(c)
        at += len(c)
        group.clear()
    for t, data, key in blocks:
        if key:
            flush()
        group.append((t, data, key))
    flush()
    seg = info + tracks + b''.join(clusters) + M.el(0x1C53BB6B, b''.join(cues))
    head = M.el(0x1A45DFA3, M.uint(0x4286, 1) + M.uint(0x42F7, 1) + M.uint(0x42F2, 4) + M.uint(0x42F3, 8) +
                M.string(0x4282, 'matroska') + M.uint(0x4287, 4) + M.uint(0x4285, 2))
    open(path, 'wb').write(head + M.el(0x18538067, seg))


def packed_chunks(s, user=b'DivX503b1393p'):
    """DivX's packed bitstream: an anchor goes with the first B frame shown before it, the other B frames follow,
    then an empty VOP in the anchor's own slot: one chunk per frame time. DivX's user data after the headers
    says so ('p')."""
    out = []
    units = s.units
    i = 0
    while i < len(units):
        disp, typ, data, key = units[i]
        bs = []
        j = i + 1
        while j < len(units) and units[j][1] == 'B':
            bs.append(units[j])
            j += 1
        if not bs:
            out.append((data, key))
        else:
            out.append((data + bs[0][2], key))
            out += [(b[2], False) for b in bs[1:]]
            out.append((nvop(s.v, disp), False))
        i = j
    cfg = s.config()
    out[0] = (cfg + bytes([0, 0, 1, 0xb2]) + user + out[0][0][len(cfg):], out[0][1])
    return out


def md5s(s):
    out = []
    for k in sorted(s.pictures):
        p = s.pictures[k]
        out.append(hashlib.md5(b''.join(np.asarray(x, np.uint8).tobytes() for x in p)).hexdigest())
    return out


def check(name, s):
    """GVG's decoder (mp4vtest.dll) against the model, exactly; Windows' within 1."""
    units = [u[2] for u in s.units]
    model = [s.pictures[k] for k in sorted(s.pictures)]
    got, damaged, size = ours(units)
    bad = sum(1 for g, m in zip(got, model) if any(not (g[i].astype(int) == m[i]).all() for i in range(3)))
    print('%s: ours %d frames, %d damaged, %d differ from the model' % (name, len(got), damaged, bad + abs(len(got) - len(model))))
    win, *_ = decode(units, W, H)
    if len(win) == len(model):
        worst = max(int(np.abs(a[i].astype(int) - m[i]).max()) for a, m in zip(win, model) for i in range(3))
        print('%s: Windows %d frames, worst difference from the model %d' % (name, len(win), worst))
    else:
        print('%s: Windows gave %d frames of %d' % (name, len(win), len(model)))
    return bad == 0 and len(got) == len(model)


def main():
    global W, H
    opt = lambda name, default: sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default
    out, src = sys.argv[1], sys.argv[2]
    n = int(opt('--frames', 97))
    W, H = (int(x) for x in opt('--size', '%dx%d' % (W, H)).split('x'))  # multiples of 16, at most the source's
    only = opt('--only', 'asp,qpel,dp,interlaced,gmc').split(',')
    os.makedirs(out, exist_ok=True)
    frames = source_frames(src, n, out)
    streams = {}
    if 'asp' in only:
        v = Vol(W, H, resolution=FPS, fixed_rate=1, vot=17, profile=0xF5, low_delay=False)
        a = Stream(v, 6, 2, 12)
        a.encode(frames)
        streams['asp'] = a
    if 'qpel' in only:
        zi = [16] * 64  # a loaded inter matrix: flat
        vq = Vol(W, H, resolution=FPS, fixed_rate=1, verid=2, quarter=True, vot=17, profile=0xF5, quant_type=1, inter_matrix=zi)
        m = n // 2 // 2 * 2 + 1
        q = Stream(vq, 5, 1, 10, mpeg=(DEF['intra'], [16] * 64), quarter=True)
        q.encode(frames[:m])
        streams['qpel'] = q
    half = n // 2 // 2 * 2 + 1
    if 'dp' in only:  # as phones and cameras write it: I and P frames, video packets, partitioned, reversible
        vd = Vol(W, H, resolution=FPS, fixed_rate=1, vot=1, profile=0x03, data_partitioned=True, reversible=True,
                 resync_disable=False)
        d = Stream(vd, 7, 0, 15, fcode=1, packets_every=2 * (W // 16))
        d.encode(frames[:half])
        streams['dp'] = d
    if 'interlaced' in only:
        vi = Vol(W, H, resolution=FPS, fixed_rate=1, vot=17, profile=0xF5, interlaced=True, low_delay=False)
        il = Stream(vi, 6, 1, 12, fcode=1)
        il.encode(frames[:half])
        streams['interlaced'] = il
    if 'gmc' in only:
        vg = Vol(W, H, resolution=FPS, fixed_rate=1, verid=2, vot=17, profile=0xF5, sprite=2, warp_points=2, warp_accuracy=3)
        g = Stream(vg, 6, 1, 12, fcode=1, gmc_points=2)
        g.encode(frames[:half])
        streams['gmc'] = g
    ok = all(check(k, s) for k, s in streams.items())
    expected = {}
    for k, s in streams.items():
        sums = md5s(s)
        kinds = (('%s.avi' % k, lambda p: avi(p, [(u[2], u[3]) for u in s.units], 'XVID')),
                 ('%s.mp4' % k, lambda p: mp4(p, s)),
                 ('%s.mkv' % k, lambda p: mkv(p, s)))
        if k in ('dp', 'interlaced', 'gmc'):  # the tools themselves: AVI and Matroska
            kinds = kinds[0::2]
        for clip, write in kinds:
            write(os.path.join(out, clip))
            expected[clip] = dict(width=W, height=H, frames=sums)
        if k == 'asp':  # packed, as DivX: the user data says so
            avi(os.path.join(out, 'packed.avi'), packed_chunks(s), 'DX50')
            expected['packed.avi'] = dict(width=W, height=H, frames=sums)
            mkv(os.path.join(out, 'vfw.mkv'), s, (packed_chunks(s), 'DX50'))  # that AVI's video in Matroska
            expected['vfw.mkv'] = dict(width=W, height=H, frames=sums)
            # and in a transport stream (stream type 0x10), from the MP4
            r = subprocess.run([sys.executable, '-I', os.path.join(HERE, '..', '..', 'tests', 'mp42ts.py'),
                                os.path.join(out, 'asp.mp4'), os.path.join(out, 'asp.ts')], capture_output=True)
            if r.returncode == 0:
                expected['asp.ts'] = dict(width=W, height=H, frames=sums)
            else:
                print('mp42ts failed: %s' % r.stderr.decode(errors='replace')[-300:])
                ok = False
    json.dump(expected, open(os.path.join(out, 'expected.json'), 'w'), indent=1)
    print('%d clips in %s' % (len(expected), out))
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
