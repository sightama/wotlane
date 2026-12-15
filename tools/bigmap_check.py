#!/usr/bin/env python3
# ABOUTME: Checks two RAM dumps of one fight run with the big-map gate on (WOTM_BIGMAP=1, WOTM_STATEDUMP=<early>,<late> on the 128 MB
# ABOUTME: server copy): the game used only the moved tables (native/wotm_bigmap.hpp), never the retail ones.
"""Usage: python3 tools/bigmap_check.py EARLY.bin LATE.bin

Both dumps are the whole runtime RAM (128 MB) of the same fight, the gate on since its stage load. The checks:
- the marker BIGM is at 0x7E00000 and the five net pointers (the PathTools', Ai::s_pathNet, AiNavigator::s_net) hold the moved nets;
- NGP file 0 (the stage image) is at 0xA00000, where it is linked (the gate does not move it);
- every retail table region is byte for byte the same in both dumps: a remap site that missed would write the retail table during the
  fight (Interactives, texInfo residency and PedGroups change every frame or two of a fight);
- the moved tables changed between the dumps, and the moved Interactives hold a pointer in each slot below s_numInteractives.
Exit status 1 when a check fails.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bigmap_sites  # noqa: E402

MARKER, BASE = 0x4D474942, 0x7E00000
POINTERS = [(0x25C4F0 + 0x4050, 'monsternet'), (0x2AAC00 + 0x4050, 'foddernet'), (0x705BF0 + 0x4050, 'pednet'),
            (0x6F7918, 'monsternet'), (0x6F7A14, 'monsternet')]
FILESTATUS_NGP0 = 0x445390 + 0x3C
NUM_INTERACTIVES = 0x6F8DF8
STAGE = 0xA00000


def u32(ram, a):
    return struct.unpack_from('<I', ram, a)[0]


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    early, late = (open(p, 'rb').read() for p in sys.argv[1:])
    tables = {t.name: t for t in bigmap_sites.read_tables() if not t.lui_functions}
    bad = 0

    def check(ok, what):
        nonlocal bad
        bad += not ok
        print('%s  %s' % ('ok  ' if ok else 'FAIL', what))

    for name, ram in (('early', early), ('late', late)):
        check(len(ram) >= 0x8000000, '%s dump is the 128 MB RAM (%d bytes)' % (name, len(ram)))
        check(u32(ram, BASE) == MARKER, '%s: marker BIGM at 0x%X' % (name, BASE))
        for at, net in POINTERS:
            check(u32(ram, at) == tables[net].moved, '%s: the word at 0x%X points at the moved %s 0x%X' % (name, at, net, tables[net].moved))
        check(u32(ram, FILESTATUS_NGP0) == STAGE, '%s: the stage image (NGP file 0) is at 0x%X (fileStatus says 0x%X)' %
              (name, STAGE, u32(ram, FILESTATUS_NGP0)))
    for t in tables.values():
        same = early[t.stock:t.stock + t.stock_bytes] == late[t.stock:t.stock + t.stock_bytes]
        check(same, 'retail %s 0x%X..0x%X untouched during the fight' % (t.name, t.stock, t.stock + t.stock_bytes))
        changed = early[t.moved:t.moved + t.moved_bytes] != late[t.moved:t.moved + t.moved_bytes]
        print('      moved %s 0x%X: %s between the dumps' % (t.name, t.moved, 'changed' if changed else 'the same'))
    n = u32(late, NUM_INTERACTIVES)
    t = tables['interactives']
    filled = sum(1 for i in range(1, min(n, t.moved_bytes // 4)) if u32(late, t.moved + 4 * i))
    check(1 <= n <= t.moved_bytes // 4 and filled == n - 1,
          's_numInteractives %d, moved slots 1..%d hold a pointer: %d' % (n, n - 1, filled))
    tex = tables['texinfo']
    used = sum(1 for i in range(tex.moved_bytes // 16) if u32(late, tex.moved + 16 * i))
    check(used > 0, 'moved texInfo: %d entries with an upload packet' % used)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
