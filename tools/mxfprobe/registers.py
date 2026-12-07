# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The MXF sets src/mxf.c reads, from SMPTE's metadata registers (build/specs/mxf/registers: Groups.xml, ST 395;
Elements.xml, ST 335; Labels.xml, ST 400): each set's key and every item it has, its own and its parents', with
the item's UL, static local tag, type and length. Downloaded from registry.smpte-ra.org (published 2025-03).

    py -3.11 -I registers.py [SYMBOL ...]          sets (default: the ones mxf.c reads)
    py -3.11 -I registers.py --labels TEXT         labels whose symbol or name has TEXT in it"""
import os, sys
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
REG = os.path.join(HERE, '..', '..', 'build', 'specs', 'mxf', 'registers')
NS = {'g': 'http://www.smpte-ra.org/ns/395/2016', 'e': 'http://www.smpte-ra.org/schemas/335/2012',
      'l': 'http://www.smpte-ra.org/schemas/400/2012'}
SETS = ['Preface', 'ContentStorage', 'EssenceData', 'MaterialPackage', 'SourcePackage', 'TimelineTrack', 'Sequence',
        'SourceClip', 'MultipleDescriptor', 'CDCIDescriptor', 'RGBADescriptor', 'SoundDescriptor', 'WAVEPCMDescriptor',
        'AES3PCMDescriptor', 'MPEGVideoDescriptor', 'AVCSubDescriptor', 'IndexTableSegment']


def ul(s):
    return s.replace('urn:smpte:ul:', '').replace('.', '')


def nover(u):
    """A UL without its version byte (byte 8), which readers ignore."""
    return u[:14] + '..' + u[16:]


def load(name, ns):
    root = ET.parse(os.path.join(REG, name)).getroot()
    return root.findall('.//%s:Entry' % ns, NS)


def main():
    if '--labels' in sys.argv:
        text = sys.argv[sys.argv.index('--labels') + 1].lower()
        for e in load('Labels.xml', 'l'):
            sym, name = e.findtext('l:Symbol', '', NS), e.findtext('l:Name', '', NS)
            if text in sym.lower() or text in name.lower():
                print('%s  %-50s %s' % (ul(e.findtext('l:UL', '', NS)), sym, name))
        return
    elements = {}
    for e in load('Elements.xml', 'e'):
        elements[nover(ul(e.findtext('e:UL', '', NS)))] = (e.findtext('e:Symbol', '', NS), e.findtext('e:Type', '', NS),
                                                        e.findtext('e:ValueLength', '', NS))
    groups, by_ul = {}, {}
    for e in load('Groups.xml', 'g'):
        sym = e.findtext('g:Symbol', '', NS)
        recs = [(ul(r.findtext('g:UL', '', NS)), r.findtext('g:LocalTag', '', NS)) for r in e.findall('.//g:Record', NS)]
        g = (sym, ul(e.findtext('g:UL', '', NS)), ul(e.findtext('g:Parent', '', NS)), recs,
             e.findtext('g:DefiningDocument', '', NS))
        groups.setdefault(sym, g)
        by_ul[g[1]] = g
    for sym in sys.argv[1:] or SETS:
        g = groups.get(sym)
        if not g:
            print('%s: not in the register' % sym)
            continue
        chain, cur = [], g
        while cur:
            chain.append(cur)
            cur = by_ul.get(cur[2])
        print('%s  key %s  (%s; parents %s)' % (sym, g[1], g[4], ' < '.join(c[0] for c in chain[1:])))
        for c in reversed(chain):
            for u, tag in c[3]:
                s, t, n = elements.get(nover(u), ('?', '', ''))
                print('    %-5s %s  %-32s %s %s' % (tag, u, s, ul(t)[-16:] if t else '', n))


if __name__ == '__main__':
    main()
