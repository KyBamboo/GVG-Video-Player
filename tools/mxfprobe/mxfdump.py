# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What an MXF file holds, KLV by KLV (SMPTE ST 377-1): its partitions, the header metadata's sets with their
items named from the registers (registers.py) through the primer pack, index table segments, and the essence
elements by key with their count and sizes. For checking what src/mxf.c makes of a file.

    py -3.11 -I mxfdump.py FILE [--items] [--all]
      --items  every set's items (else only the sets' names and a few items that matter)
      --all    every KLV, not runs of essence elements summed up"""
import os, struct, sys
from collections import OrderedDict
import xml.etree.ElementTree as ET
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # (run with -I: this folder only)
import registers as R

KEEP = {'InstanceID', 'PackageID', 'TrackID', 'TrackNumber', 'EditRate', 'Origin', 'DataDefinition', 'ComponentLength',
        'StartPosition', 'SourcePackageID', 'SourceTrackID', 'SampleRate', 'ContainerDuration', 'EssenceContainer',
        'LinkedTrackID', 'PictureCompression', 'StoredHeight', 'StoredWidth', 'FrameLayout', 'AudioSampleRate',
        'ChannelCount', 'QuantizationBits', 'SoundCompression', 'BlockAlign', 'IndexEditRate', 'IndexStartPosition',
        'IndexDuration', 'EditUnitByteCount', 'IndexStreamID', 'EssenceStreamID', 'BodySID', 'IndexSID',
        'LinkedPackageID', 'FileDescriptors', 'Descriptor', 'PackageTracks', 'ComponentObjects', 'ComponentDataDefinition',
        'StructuralComponents', 'SliceCount', 'PositionTableCount', 'OperationalPattern', 'EssenceContainers',
        'DisplayHeight', 'DisplayWidth', 'ComponentDepth', 'HorizontalSubsampling', 'VerticalSubsampling',
        'VideoLineMap', 'AspectRatio', 'SubDescriptors', 'ContentStorageObject', 'Packages', 'EssenceDataObjects'}


def names():
    elements, groups, labels = {}, {}, {}
    for e in R.load('Elements.xml', 'e'):
        elements[R.nover(R.ul(e.findtext('e:UL', '', R.NS)))] = e.findtext('e:Symbol', '', R.NS)
    for e in R.load('Groups.xml', 'g'):
        u = R.ul(e.findtext('g:UL', '', R.NS))
        groups[u[:10] + u[12:]] = e.findtext('g:Symbol', '', R.NS)  # (byte 6, the length coding, ignored too)
    for e in R.load('Labels.xml', 'l'):
        labels[R.nover(R.ul(e.findtext('l:UL', '', R.NS)))] = e.findtext('l:Symbol', '', R.NS)
    return elements, groups, labels


def ber(d, p):
    b = d[p]
    if b < 0x80:
        return b, p + 1
    n = b & 0x7F
    return int.from_bytes(d[p + 1:p + 1 + n], 'big'), p + 1 + n


def main():
    path = sys.argv[1]
    items, every = '--items' in sys.argv, '--all' in sys.argv
    elements, groups, labels = names()
    d = open(path, 'rb').read()
    p = d.find(bytes.fromhex('060e2b34020501'), 0, 65536 + 16)
    if p < 0:
        sys.exit('no partition pack in the first 64 KiB')
    if p:
        print('run-in: %d bytes' % p)
    primer = {}
    run = None  # (key, count, sizes)

    def flush():
        nonlocal run
        if run:
            k, n, sizes, at = run
            print('  @%d essence %s x%d, %s' % (at, k.hex(), n, 'size %d' % sizes[0] if len(set(sizes)) == 1 else
                                                  'sizes %s...' % sizes[:6]))
            run = None

    while p + 17 <= len(d):
        key = d[p:p + 16]
        n, v = ber(d, p + 16)
        end = v + n
        k = key.hex()
        trunc = end > len(d)
        if key[:4] != b'\x06\x0e\x2b\x34':  # (a private key: Avid's dark metadata has them)
            flush()
            print('@%d private KLV %s (%d bytes)' % (p, k, n))
            p = end
            continue
        if k.startswith('060e2b34010101') and key[8:12] == b'\x03\x01\x02\x10':  # fill
            p = end
            continue
        if key[4] == 0x01 and key[8:12] == b'\x0d\x01\x03\x01':  # essence (GC element)
            if not every:
                if run and run[0] == key:
                    run[1] += 1
                    run[2].append(n)
                else:
                    flush()
                    run = [key, 1, [n], p]
                p = end
                continue
        flush()
        g = groups.get(k[:10] + k[12:]) or groups.get(k[:10] + '53' + k[12:]) or ''
        if key[4] == 0x02 and key[5] == 0x05 and key[13] in (2, 3, 4) and key[12] == 1 and key[8:12] == b'\x0d\x01\x02\x01':
            f = struct.unpack('>HHIQQQQQIQI', d[v:v + 64])
            op = d[v + 64:v + 80].hex()
            cnt, sz = struct.unpack('>II', d[v + 80:v + 88])
            ecs = [labels.get(R.nover(d[v + 88 + 16 * i:v + 104 + 16 * i].hex()), d[v + 88 + 16 * i:v + 104 + 16 * i].hex())
                   for i in range(cnt)]
            print('@%d %s partition (status %d): KAG %d this %d prev %d footer %d header %d index %d IndexSID %d '
                  'BodyOffset %d BodySID %d\n    OP %s %s\n    containers %s' % (
                      p, {2: 'header', 3: 'body', 4: 'footer'}[key[13]], key[14], f[2], f[3], f[4], f[5], f[6], f[7],
                      f[8], f[9], f[10], op, labels.get(R.nover(op), ''), ecs))
        elif key[4] == 0x02 and key[5] == 0x05 and key[13] == 5 and key[14] == 1:
            cnt, sz = struct.unpack('>II', d[v:v + 8])
            for i in range(cnt):
                e = d[v + 8 + i * sz:v + 8 + (i + 1) * sz]
                primer[e[:2]] = e[2:18].hex()
            print('@%d primer: %d tags' % (p, cnt))
        elif key[4] == 0x02 and key[5] == 0x05 and key[13] == 0x11:
            print('@%d random index pack (%d bytes)' % (p, n))
        elif key[4] == 0x02 and key[5] in (0x53, 0x13):
            print('@%d %s (%d bytes)%s' % (p, g or k, n, ' TRUNCATED' if trunc else ''))
            q = v
            while q + 4 <= min(end, len(d)):
                tag = d[q:q + 2]
                ln = struct.unpack('>H', d[q + 2:q + 4])[0]
                val = d[q + 4:q + 4 + ln]
                u = primer.get(tag, '')
                sym = elements.get(R.nover(u), u or tag.hex())
                if items or sym in KEEP:
                    if ln == 16 and labels.get(R.nover(val.hex())):
                        txt = labels[R.nover(val.hex())]
                    elif ln in (1, 2, 4, 8) and sym not in ('EditRate', 'SampleRate', 'AudioSampleRate', 'IndexEditRate', 'AspectRatio'):
                        txt = str(int.from_bytes(val, 'big', signed=ln == 8))
                    elif ln == 8:
                        a, b = struct.unpack('>ii', val)
                        txt = '%d/%d' % (a, b)
                    elif ln >= 8 and struct.unpack('>I', val[4:8])[0] and 8 + struct.unpack('>II', val[:8])[0] * struct.unpack('>II', val[:8])[1] == ln:
                        cnt, sz = struct.unpack('>II', val[:8])
                        txt = 'batch %d x %d: %s' % (cnt, sz, ' '.join(
                            labels.get(R.nover(val[8 + i * sz:8 + (i + 1) * sz].hex()), val[8 + i * sz:8 + (i + 1) * sz].hex())
                            for i in range(min(cnt, 8))))
                    else:
                        txt = val.hex() if ln <= 40 else val[:40].hex() + '...'
                    print('      %s %-28s %s' % (tag.hex(), sym, txt))
                q += 4 + ln
        else:
            print('@%d KLV %s (%d bytes)%s' % (p, k, n, ' TRUNCATED' if trunc else ''))
        p = end
    flush()


if __name__ == '__main__':
    main()
