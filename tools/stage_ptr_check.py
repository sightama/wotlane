#!/usr/bin/env python3
# ABOUTME: Checks that a stage image can load away from 0xA00000 (a super map's stage, native/wotm_bigmap.hpp relocateStage): its
# ABOUTME: header roots and every word its .PTR's first list names hold a pointer into the image, and nothing else in it does.
"""Check the stages' .PTR pointer lists against their images.

A stage image (lvl/<STAGE>.NGP, inflated) is linked for 0xA00000 and the game never moves it. A super map's stage loads above the
64 MB layout instead, and relocateStage adds (load address - 0xA00000) to the image's header roots (words 1..N, N = word 0) and to
the words the .PTR's first list names. That is right only if (1) each of those words is a pointer into the image, (2) the list never
names offset 0 (the root count) or a word twice, and (3) no other word of the image is a pointer the list leaves out. (3) can only
be estimated: a word that falls inside the image's address range, aligned, outside the list is reported as a suspect (a float or a
packed value can land there by chance). --tree walks the node tree from the header roots through every node's child slots (the
layouts of native/wotm_stagemap.cpp slots(), which dbsTraverse follows) and counts, per node type, the child slots the list leaves
out: relocateTree moves those (on the disc's stages, every INTERACTIVE_STATE's +0xC).

Usage:
  python3 tools/stage_ptr_check.py [--disc DIR] [--folder MON] [STAGE ...]     every stage in <disc>/LVL by default
  --folder MON checks the monsters' images instead: the game relocates those with the same lists (dbsRelocateViaPtrListFile), so
  their suspect counts show how many suspects an image that works away from 0xA00000 has.
  --disc: the extracted disc (default: disc/, else runtime/discroot/.. as setup_runtime.sh leaves it). --suspects N: list up to N
  suspect words per stage (default 5). Exit status 1 when (1) or (2) fail for any stage.
"""
import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import ngp  # noqa: E402

BASE = 0xA00000


def ptr_lists(data):
    """The .PTR's three lists (count, then that many words each)"""
    words = struct.unpack('<%dI' % (len(data) // 4), data[:len(data) // 4 * 4])
    out, i = [], 0
    for _ in range(3):
        n = words[i]
        out.append(list(words[i + 1:i + 1 + n]))
        i += 1 + n
    return out


def check(image, lists):
    """(errors, moved words, suspects) of one stage"""
    size = len(image)
    word = lambda off: struct.unpack_from('<I', image, off)[0]
    inside = lambda v: BASE <= v < BASE + size
    errors = []
    roots = word(0)
    moved = set(4 * k for k in range(1, roots + 1))
    for off in moved:
        if not inside(word(off)):
            errors.append('root at +0x%X holds 0x%X, not a pointer into the image' % (off, word(off)))
    for off in lists[0]:
        if off == 0:
            errors.append('the first list names offset 0 (the root count)')
        elif off % 4 or off + 4 > size:
            errors.append('the first list names +0x%X, not a word of the image' % off)
        elif off in moved:
            errors.append('the first list names +0x%X twice (or a root)' % off)
        elif not inside(word(off)):
            errors.append('+0x%X holds 0x%X, not a pointer into the image' % (off, word(off)))
        moved.add(off)
    suspects = [off for off in range(4, size - 3, 4) if off not in moved and inside(word(off)) and word(off) % 4 == 0]
    return errors, len(moved), suspects


def slots(image, n):
    """Byte offsets of node n's child slots (native/wotm_stagemap.cpp slots(): the node types and layouts dbsTraverse follows)"""
    u32 = lambda o: struct.unpack_from('<I', image, o)[0]
    arr = lambda a, k, stride=4, off=0: [a + stride * i + off for i in range(min(k, 4096))]
    op = u32(n) & 63
    if op == 1:
        return arr(n + 0x20, struct.unpack_from('<H', image, n + 8)[0])
    if op in (3, 4, 30):
        return arr(n + {3: 0x1C, 4: 0x50, 30: 0x2C}[op], u32(n + 8))
    if op == 6:
        return arr(n + 0xC, image[n + 0xB])
    if op == 2:
        k = u32(n + 4)
        return arr(n + 0x20, k, 16, 8) if 0 < k < 16 else []
    if op == 8:
        return [n + 4, n + 8]
    if op == 23:
        return [n + 4]
    if op == 39:
        return [n + 0xC]
    if op == 31:
        return arr(n + 0xC, struct.unpack_from('<H', image, n + 0xA)[0], 12)
    if op == 25:
        return arr(n + 0x2C, u32(n + 0x28))
    if op == 17:
        return arr(n + 0xCC, u32(n + 4))
    if op == 35:
        return arr(n + 0xC, u32(n + 4))
    if op == 38:
        return arr(n + 0x60, u32(n + 4))
    return []


def tree_missing(image, lists):
    """{node type: [offsets of its child slots holding a pointer into the image that the list leaves out]}"""
    size = len(image)
    u32 = lambda o: struct.unpack_from('<I', image, o)[0]
    listed = set(lists[0])
    todo = [u32(4 * k) for k in range(1, u32(0) + 1)]
    seen, out = set(), {}
    while todo:
        v = todo.pop()
        if not BASE <= v < BASE + size or v in seen:
            continue
        seen.add(v)
        n = v - BASE
        for s in slots(image, n):
            if s + 4 > size:
                continue
            c = u32(s)
            if BASE <= c < BASE + size:
                if s not in listed:
                    out.setdefault(u32(n) & 63, []).append(s)
                todo.append(c)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('stages', nargs='*')
    ap.add_argument('--disc')
    ap.add_argument('--suspects', type=int, default=5)
    ap.add_argument('--folder', default='LVL')
    ap.add_argument('--tree', action='store_true')
    a = ap.parse_args()
    repo = os.path.dirname(HERE)
    disc = a.disc or next((d for d in (os.path.join(repo, 'disc'),) if os.path.isdir(os.path.join(d, 'LVL'))), None)
    if not disc:
        print('stage_ptr_check: no extracted disc with LVL/ (pass --disc)')
        return 1
    lvl = os.path.join(disc, a.folder)
    stages = a.stages or sorted(f[:-4] for f in os.listdir(lvl) if f.endswith('.NGP') and os.path.exists(os.path.join(lvl, f[:-4] + '.PTR')))
    bad = 0
    for s in stages:
        image = ngp.inflate_ngp(os.path.join(lvl, s + '.NGP'))
        lists = ptr_lists(open(os.path.join(lvl, s + '.PTR'), 'rb').read())
        errors, moved, suspects = check(image, lists)
        bad += bool(errors)
        print('%-10s %8d bytes  %5d words move  %d suspects%s' % (s, len(image), moved, len(suspects), '  FAIL' if errors else ''))
        for e in errors[:10]:
            print('    ' + e)
        if a.tree:
            for op, offs in sorted(tree_missing(image, lists).items()):
                print('    child slot of op %d left out of the list: %d (first +0x%X)' % (op, len(offs), offs[0]))
        for off in suspects[:a.suspects]:
            print('    suspect +0x%X = 0x%X' % (off, struct.unpack_from('<I', image, off)[0]))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
