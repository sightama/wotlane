#!/usr/bin/env python3
# ABOUTME: Finds the instructions of the translated game (recomp/retail) that turn a monster slot index into an address in TheGame: the
# ABOUTME: remap sites of D8 (docs/investigacoes/2026-12-06/past-16/README.md, section 8). Writes or checks config/d8_sites.csv.
"""Find D8's remap sites in the translated game.

TheGame (0x2B35A0) holds 16 Monster slots inline (stride 0x11190 from +0xB80), then m_monsters[16] (+0x120380) and
m_slotInteractive[16] (+0x1203FC), each followed at once by live fields. A slot index past 15 needs its address rebased onto a native
table; these are the instructions where that index becomes an address:

  S  value site: the instruction whose result first combines a pointer with the slot stride (this + i * 0x11190 + k). The remap goes on
     that register right after it; k is recorded (its range is this + k + 16 * stride up to + 24 * stride).
  M  address site: a load or store into m_monsters through an index or a walking pointer.
  I  address site: the same into m_slotInteractive.

The scan reads only the instruction comments of the translated files: per function, in address order, each register holds an abstract
value (a pointer base, a stride term, an index term and a constant). It is an approximation (no control-flow joins), so the list is
reviewed by hand and kept in the repo; --check fails when the scan and the list differ. It errs toward listing too much: a register
stepped by any loop in the function counts as walking everywhere in it, so a fixed entry such as m_monsters[0] can be listed. That is
harmless, since a remap compares the runtime address with entries 16 to 23, which a fixed entry below 16 never reaches.

Usage:
  python3 tools/d8_sites.py --write          scan recomp/retail and write config/d8_sites.csv
  python3 tools/d8_sites.py --check          scan and compare with config/d8_sites.csv (exit 1 on any difference)
  python3 tools/d8_sites.py --summary        counts per kind and the functions of the reach list with no site
Options: --recomp <dir> (default recomp/retail), --list <csv> (default config/d8_sites.csv).
The translated game is not in the repo (game code): without it --check says so and exits 0.
"""
import argparse
import csv
import glob
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GAME, GAME_SIZE = 0x2B35A0, 0x122800
STRIDE = 0x11190
MONSTERS = (0x120380, 0x1203C0)        # m_monsters[16]
INTERACTIVES = (0x1203FC, 0x12043C)    # m_slotInteractive[16]
LOADS = {'lb', 'lbu', 'lh', 'lhu', 'lw', 'lwu', 'ld', 'lq', 'lwc1', 'ldc1', 'lqc2'}
STORES = {'sb', 'sh', 'sw', 'sd', 'sq', 'swc1', 'sdc1', 'sqc2'}
INSN = re.compile(r'// (0x[0-9a-f]+): 0x[0-9a-f]+\s+(\w+(?:\.\w+)?)\s*(.*?)\s*(?:\(Delay Slot\))?$', re.M)


class V:
    """An abstract register value: ptr (a pointer base: 'this', a loaded pointer or TheGame), stride (an index times the slot stride),
    idx (another index term), k (the known constant part, None when unknown)"""
    __slots__ = ('ptr', 'stride', 'idx', 'k')

    def __init__(self, ptr=False, stride=False, idx=False, k=0):
        self.ptr, self.stride, self.idx, self.k = ptr, stride, idx, k

    def const(self):
        return not self.ptr and not self.stride and not self.idx and self.k is not None


def unknown():
    return V(k=None)


def s16(x):
    return x - 0x10000 if x & 0x8000 else x


def parse(path):
    return parse_text(open(path, errors='replace').read())


def parse_text(text):
    out = []
    for m in INSN.finditer(text):
        ops = [o.strip() for o in m.group(3).split(',')] if m.group(3) else []
        out.append((int(m.group(1), 16), m.group(2), ops))
    return out


def reg(o):
    return o[1:] if o.startswith('$') else None


def imm(o):
    try:
        return int(o, 0)
    except ValueError:
        return None


def scan_function(insns):
    """The sites of one function: [(address, kind, k)]. Two passes: the first finds the registers a loop steps by the stride (an
    integer offset i * 0x11190 + k kept apart from the pointer it is added to), the second treats every value they hold as carrying it"""
    _, walkers = scan_pass(insns, frozenset())
    return scan_pass(insns, walkers)[0]


def scan_pass(insns, stride_walkers):
    regs = {'a0': V(ptr=True)}   # a method's `this`; any other pointer comes from a load
    walking = {r for _, op, ops in insns if op in ('addiu', 'daddiu') and len(ops) == 3 and ops[0] == ops[1] for r in [reg(ops[0])]}
    counters = {reg(ops[0]) for _, op, ops in insns
                if op in ('addiu', 'daddiu') and len(ops) == 3 and ops[0] == ops[1] and 0 < abs(s16(imm(ops[2]) & 0xFFFF)) <= 0x10}
    sites, walkers = [], set()

    def get(r):
        if r == 'zero':
            return V()
        v = regs.get(r, unknown())
        if r in counters and v.const() and 0 <= v.k < 0x100:
            return V(idx=True)   # a loop counter: its first small constant is only the start
        return v

    for addr, op, ops in insns:
        if op in LOADS | STORES and len(ops) == 2:
            m = re.match(r'(-?0x[0-9A-Fa-f]+|-?\d+)\((\$\w+)\)', ops[1])
            if m:
                base = get(reg(m.group(2)))
                off = (base.k or 0) + imm(m.group(1))
                indexed = base.idx or base.stride or reg(m.group(2)) in walking
                if base.ptr and base.k is not None and indexed:
                    if MONSTERS[0] <= off < MONSTERS[1]:
                        sites.append((addr, 'M', 0))
                    elif INTERACTIVES[0] <= off < INTERACTIVES[1]:
                        sites.append((addr, 'I', 0))
            if op in LOADS:
                regs[reg(ops[0])] = V(ptr=True)   # a loaded value may be a pointer (a TheGame pointer field, a Monster)
            continue
        if op.startswith(('b', 'j', 'mt', 'c.', 'teq', 'tne', 'sync', 'syscall', 'cache')) and op != 'jalr':
            continue   # branches, jumps and moves to other units write no general register (jal's $ra is never an address here)
        rd = reg(ops[0]) if ops else None
        if rd is None or rd == 'zero':
            continue
        v = unknown()
        if op == 'lui' and len(ops) == 2:
            v = V(k=(imm(ops[1]) << 16) & 0xFFFFFFFF)
        elif op in ('ori', 'addiu', 'daddiu') and len(ops) == 3:
            a, i = get(reg(ops[1])), imm(ops[2])
            if a.k is not None and i is not None:
                v = V(a.ptr, a.stride, a.idx, (a.k | i) if op == 'ori' else a.k + s16(i & 0xFFFF))
        elif op in ('addu', 'daddu') and len(ops) == 3:
            a, b = get(reg(ops[1])), get(reg(ops[2]))
            p, c = (a, b) if a.ptr else (b, a)
            if not a.ptr and not b.ptr and rd in (reg(ops[1]), reg(ops[2])):
                o = b if rd == reg(ops[1]) else a   # the other operand: a stride step makes rd a walker
                if o.const() and o.k and o.k % STRIDE == 0:
                    walkers.add(rd)
            if p.ptr and c.const() and c.k and c.k % STRIDE == 0 and p.k is not None:
                # a pointer walking the slots: the stride (or a multiple) added to it. The remap goes on the result, so a walk past slot 15
                # continues on the native table, which is contiguous
                k = p.k % STRIDE
                sites.append((addr, 'S', k))
                regs[rd] = V(ptr=True, stride=True, k=k)
                continue
            if a.ptr and b.ptr:
                v = unknown()
            else:
                v = V(a.ptr or b.ptr, a.stride or b.stride, a.idx or b.idx, None if a.k is None or b.k is None else a.k + b.k)
                if not a.ptr and not b.ptr and a.k is None and b.k is None:
                    v = V(idx=True, k=None)
            if v.ptr is False and v.k is not None and GAME <= v.k < GAME + GAME_SIZE and not v.stride and not v.idx:
                v = V(ptr=True, k=v.k - GAME)   # TheGame by its address
            if v.ptr and v.stride and not (a.ptr and a.stride) and not (b.ptr and b.stride) and v.k is not None:
                sites.append((addr, 'S', v.k))
        elif op in ('mult', 'multu') and len(ops) == 3:
            a, b = get(reg(ops[1])), get(reg(ops[2]))
            if (a.const() and a.k == STRIDE) or (b.const() and b.k == STRIDE):
                v = V(stride=True)
            elif a.const() and b.const():
                v = V(k=(a.k * b.k) & 0xFFFFFFFF)
            else:
                v = V(idx=True)
        elif op in ('sll', 'dsll') and len(ops) == 3:
            a = get(reg(ops[1]))
            v = V(k=(a.k << imm(ops[2])) & 0xFFFFFFFF) if a.const() else V(idx=True)
        elif op in ('subu', 'dsubu', 'and', 'andi', 'or', 'xor', 'xori', 'srl', 'sra', 'dsrl', 'dsra', 'mflo', 'mfhi', 'slt', 'sltu',
                    'slti', 'sltiu', 'div', 'divu'):
            v = V(idx=True)
        if rd in stride_walkers and v.k is not None and not v.ptr:
            v = V(stride=True, idx=v.idx, k=v.k % STRIDE)
        regs[rd] = v
    return sites, walkers


def scan(recomp):
    found = []
    for path in sorted(glob.glob(os.path.join(recomp, '*_0x*.cpp'))):
        name = os.path.basename(path).rsplit('_0x', 1)[0]
        for addr, kind, k in scan_function(parse(path)):
            found.append((name, addr, kind, k))
    return sorted(set(found), key=lambda s: s[1])


def in_arrays(off):
    return MONSTERS[0] <= off < MONSTERS[1] or INTERACTIVES[0] <= off < INTERACTIVES[1]


def reaching(recomp, arrays_only=False):
    """The functions that form this + 0x1203xx (lui 0x12 with a low half in 0x380..0x43F) or the slot stride (lui 1 with 0x1190).
    arrays_only leaves out the ones that form only the scalar fields between and after the two arrays (m_gameMode, m_numMonsters...)"""
    names = set()
    for path in glob.glob(os.path.join(recomp, '*_0x*.cpp')):
        lui = {}
        for _, op, ops in parse(path):
            if op == 'lui' and len(ops) == 2:
                lui[ops[0]] = imm(ops[1])
                continue
            if len(ops) >= 2:
                m = re.match(r'(-?0x[0-9A-Fa-f]+)\((\$\w+)\)', ops[-1])
                base, low = (m.group(2), imm(m.group(1))) if m else (ops[1] if len(ops) == 3 else None, imm(ops[-1]))
                if base not in lui or low is None:
                    continue
                field = lui[base] == 0x12 and 0x380 <= (low & 0xFFFF) < 0x440
                if field and arrays_only:
                    field = in_arrays(0x120000 + (low & 0xFFFF))
                if field or (lui[base] == 1 and low == 0x1190):
                    names.add(os.path.basename(path).rsplit('_0x', 1)[0])
    return names


def read_list(path):
    with open(path, newline='') as f:
        return sorted(((r['function'], int(r['address'], 16), r['kind'], int(r['k'], 16)) for r in csv.DictReader(f)), key=lambda s: s[1])


def write_list(path, sites):
    with open(path, 'w', newline='') as f:
        w = csv.writer(f, lineterminator='\n')
        w.writerow(['function', 'address', 'kind', 'k'])
        for name, addr, kind, k in sites:
            w.writerow([name, f'0x{addr:06X}', kind, f'0x{k:X}'])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--recomp', default=os.path.join(REPO, 'recomp', 'retail'))
    ap.add_argument('--list', default=os.path.join(REPO, 'config', 'd8_sites.csv'))
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument('--write', action='store_true')
    g.add_argument('--check', action='store_true')
    g.add_argument('--summary', action='store_true')
    a = ap.parse_args()
    if not os.path.isfile(os.path.join(a.recomp, 'register_functions.cpp')):
        print(f'd8_sites: no translated game in {a.recomp} (run sh tools/setup_runtime.sh); nothing to scan')
        return 0
    sites = scan(a.recomp)
    if a.write:
        write_list(a.list, sites)
        print(f'd8_sites: {len(sites)} sites in {len({s[0] for s in sites})} functions -> {a.list}')
        return 0
    if a.summary:
        for kind in 'SMI':
            print(f'{kind}: {sum(1 for s in sites if s[2] == kind)} sites in {len({s[0] for s in sites if s[2] == kind})} functions')
        with_site = {s[0] for s in sites}
        reach, arrays = reaching(a.recomp), reaching(a.recomp, arrays_only=True)
        print(f'{len(reach)} functions reach the slots, {len(reach & with_site)} with a site')
        print(f'{len(reach - arrays - with_site)} with no site form only the scalar fields after the arrays (no remap needed)')
        quiet = sorted(arrays - with_site)
        print(f'{len(quiet)} form an array offset or the stride with no site found (review them by hand):')
        for name in quiet:
            print(f'  {name}')
        return 0
    listed = read_list(a.list)
    gone = sorted(set(listed) - set(sites), key=lambda s: s[1])
    new = sorted(set(sites) - set(listed), key=lambda s: s[1])
    for s in gone:
        print(f'listed but not found: {s[0]} 0x{s[1]:06X} {s[2]} 0x{s[3]:X}')
    for s in new:
        print(f'found but not listed: {s[0]} 0x{s[1]:06X} {s[2]} 0x{s[3]:X}')
    print(f'd8_sites: {len(sites)} found, {len(listed)} listed, {len(gone)} gone, {len(new)} new')
    return 1 if gone or new else 0


if __name__ == '__main__':
    sys.exit(main())
