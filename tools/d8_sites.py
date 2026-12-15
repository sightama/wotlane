#!/usr/bin/env python3
# ABOUTME: Finds the instructions of the translated game (recomp/retail) that turn a monster slot index into an address in TheGame: the
# ABOUTME: remap sites of D8 (docs/investigacoes/2026-12-06/past-16/README.md, section 8). Writes or checks config/d8_sites.csv.
"""Find D8's remap sites in the translated game.

TheGame (0x2B35A0) holds 16 Monster slots inline (stride 0x11190 from +0xB80), then m_monsters[16] (+0x120380) and
m_slotInteractive[16] (+0x1203FC), each followed at once by live fields. A slot index past 15 needs its address rebased onto a native
table; these are the instructions where that index becomes an address:

  S  value site: the instruction whose result first combines a pointer with the slot stride (this + i * 0x11190 + k). The remap goes on
     that register right after it; k is recorded (its range is this + k + 16 * stride up to + (16 + kExtraSlotCount) * stride).
  M  address site: a load or store into m_monsters through an index or a stepped pointer (a fixed entry such as m_monsters[3] is none).
  I  address site: the same into m_slotInteractive.

The scan reads only the instruction comments of the translated files (and the case lists the translator writes after a jr through a
register). Each register and each stack slot holds an abstract value: a pointer base, a stride term, an index term and a constant. The
values flow over the function's control flow (branches with their delay slots, likely branches, jump tables, calls that clobber the
caller-saved registers) and meet where paths join, until nothing changes. A missed site corrupts memory past 16 monsters; an extra value
site can too, since its window (this + k + 16 * stride onward) covers TheGame's own fields after the slots. So the list is reviewed by
hand (docs/investigacoes/2026-12-06/past-16/README.md) and kept in the repo; --check fails when the scan and the list differ.

Usage:
  python3 tools/d8_sites.py --write          scan recomp/retail and write config/d8_sites.csv
  python3 tools/d8_sites.py --check          scan and compare with config/d8_sites.csv (exit 1 on any difference)
  python3 tools/d8_sites.py --summary        counts per kind and the functions of the reach list with no site
  python3 tools/d8_sites.py --toml <out>     the list's [[remap]] entries for PS2Recomp's config (tools/setup_runtime.sh runs it; the
                                             windows come from kExtraSlots, kExtraMonsters, kExtraInteractives, kExtraSlotCount in native/wotm_bigfight.hpp)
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
INSN = re.compile(r'// (0x[0-9a-f]+): 0x[0-9a-f]+[ \t]+(\w+(?:\.\w+)?)[ \t]*(.*?)[ \t]*(?:\(Delay Slot\))?$', re.M)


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


def stride_step(k):
    """k, read as a signed 32-bit constant, is a nonzero multiple of the stride: a step up or down the slots"""
    k = k - (1 << 32) if k & 0x80000000 else k
    return k != 0 and k % STRIDE == 0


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


def jump_tables(text):
    """{address of a jr through a register: [its case targets]}, from the switch the translator writes after it"""
    tables = {}
    for m in re.finditer(r'// (0x[0-9a-f]+): 0x[0-9a-f]+\s+jr\s+\$(?!ra\b)\w+[^\n]*\n((?:(?!// 0x)[^\n]*\n){0,60})', text):
        tables[int(m.group(1), 16)] = [int(t, 16) for t in re.findall(r'case (0x[0-9A-Fa-f]+)u: goto', m.group(2))]
    return tables


def unresolved_jumps(text):
    """The jr through a register with no case list: the scan follows nothing past them, so code reached only that way goes unscanned"""
    return sorted(a for a, targets in jump_tables(text).items() if not targets)


def scan_text(text):
    return scan_function(parse_text(text), jump_tables(text))


LINK_BRANCHES = {'bal', 'bgezal', 'bltzal', 'bgezall', 'bltzall'}
CALLER_SAVED = ['at', 'v1', 'a0', 'a1', 'a2', 'a3', 'lo'] + [f't{i}' for i in range(10)]
LO_WRITERS = {'div', 'divu', 'madd', 'maddu', 'msub', 'msubu', 'mtlo'}
TARGET = re.compile(r'\. \+ 4 \+ \((-?0x[0-9A-Fa-f]+) << 2\)')


def same(a, b):
    return (a.ptr, a.stride, a.idx, a.k) == (b.ptr, b.stride, b.idx, b.k)


def target_of(addr, op, ops):
    """Where a branch (. + 4 + (n << 2)) or a j (func_<address>) goes; None for anything else"""
    if not ops:
        return None
    m = TARGET.search(ops[-1])
    if m:
        return addr + 4 + (int(m.group(1), 16) << 2)
    m = re.fullmatch(r'func_([0-9A-Fa-f]+)', ops[-1]) if op == 'j' else None
    return int(m.group(1), 16) if m else None


def join(old, new):
    """The value of a register where two paths meet. Two constants that differ become an index (a loop counter), or a stride term when
    they differ by a multiple of the stride (an offset stepped over the slots); once widened, the old constant stays, so loops converge.
    Between the offsets of a slot walk, one it may not start from wins, whichever path came first, so stepped() still sees it"""
    if same(old, new):
        return old
    ptr, stride, idx = old.ptr or new.ptr, old.stride or new.stride, old.idx or new.idx
    if old.k is None or new.k is None:
        return V(ptr, stride, idx, None)
    walk = ptr and (old.stride or new.stride or stride_step((new.k - old.k) & 0xFFFFFFFF))
    k = new.k if walk and walk_start_ok(old.k) and not walk_start_ok(new.k) else old.k
    if old.idx or old.stride or old.k == new.k:
        return V(ptr, stride, idx, k)
    if stride_step((new.k - old.k) & 0xFFFFFFFF):
        return V(ptr, True, idx, k)   # the walk's start: stepped() reduces it at the site, after checking it
    return V(ptr, stride, True, k)


def join_state(old, new):
    out = {}
    for r in old.keys() | new.keys():
        out[r] = join(old.get(r, unknown()), new.get(r, unknown()))
    return out


def scan_function(insns, tables=None):
    """The sites of one function: [(address, kind, k)]. A dataflow over its control flow: blocks start at the entry, at branch targets
    (jump table cases included) and after calls; register values meet at block starts (join) until nothing changes, then one pass over
    the blocks records the sites"""
    tables = tables or {}
    seen, code = set(), []
    for insn in sorted(insns, key=lambda x: x[0]):
        if insn[0] not in seen:   # the translator writes a delay slot twice
            seen.add(insn[0])
            code.append(insn)
    at = {insn[0]: i for i, insn in enumerate(code)}

    def slot(i):
        """The branch at i has a delay slot written out (the translator leaves out a nop one)"""
        return i + 1 < len(code) and code[i + 1][0] == code[i][0] + 4

    def next_of(i):
        return i + 2 if slot(i) else i + 1

    def exits(i, regs, sites):
        """Run the branch at i and its delay slot; [(index, state)] where control goes next"""
        addr, op, ops = code[i]
        before = dict(regs)
        after = dict(regs)
        if slot(i):
            step(after, code[i + 1], sites)
        if op in ('jal', 'jalr') or op in LINK_BRANCHES:
            for r in CALLER_SAVED:
                after.pop(r, None)
            after['v0'] = V(ptr=True)   # a call's result may be a pointer
            return [(next_of(i), after)]
        if op == 'jr':
            return [(at[t], after) for t in tables.get(addr, []) if t in at]
        t = target_of(addr, op, ops)
        out = [(at[t], after)] if t in at else []
        if op in ('b', 'j'):
            return out   # a j out of the function is a tail call: nothing follows here
        likely = op.endswith('l') and op not in LINK_BRANCHES
        return out + [(next_of(i), before if likely else after)]

    def is_branch(op):
        return op.startswith(('b', 'j')) and op not in ('break',)

    leaders = {0}
    for i, (addr, op, ops) in enumerate(code):
        if is_branch(op):
            leaders.add(next_of(i))
            if target_of(addr, op, ops) in at:
                leaders.add(at[target_of(addr, op, ops)])
            leaders.update(at[t] for t in tables.get(addr, []) if t in at)

    def run(start, regs, sites):
        """Run the block at start; [(index, state)] at its end"""
        i = start
        while i < len(code):
            if is_branch(code[i][1]):
                return exits(i, regs, sites)
            step(regs, code[i], sites)
            i += 1
            if i in leaders:
                return [(i, regs)]
        return []

    state = {0: {'a0': V(ptr=True)}}   # a method's `this`; any other pointer comes from a load
    work, visits = [0], {}
    while work:
        start = work.pop()
        visits[start] = visits.get(start, 0) + 1
        if visits[start] > 1000:
            raise RuntimeError(f'd8_sites: no fixpoint at 0x{code[start][0]:X}')
        for nxt, regs in run(start, dict(state[start]), None):
            if nxt >= len(code):
                continue
            merged = regs if nxt not in state else join_state(state[nxt], regs)
            if nxt not in state or any(not same(merged[r], state[nxt].get(r, unknown())) for r in merged):
                state[nxt] = merged
                work.append(nxt)
    sites = set()
    for start in state:
        run(start, dict(state[start]), sites)
    addrs = [s[0] for s in sites]
    for a in {a for a in addrs if addrs.count(a) > 1}:
        # one remap has one window: a site reached as two different fields cannot be listed
        raise ValueError(f'd8_sites: the site at 0x{a:X} is reached as {sorted((s[1], hex(s[2])) for s in sites if s[0] == a)}')
    return sorted(sites)


def step(regs, insn, sites):
    """Apply one non-branch instruction to the register values; with sites (a set), record the sites it is"""
    addr, op, ops = insn

    def get(r):
        return V() if r == 'zero' else regs.get(r, unknown())

    def site(kind, k):
        if sites is not None:
            sites.add((addr, kind, k))

    if op in LOADS | STORES and len(ops) == 2:
        m = re.match(r'(-?0x[0-9A-Fa-f]+|-?\d+)\((\$\w+)\)', ops[1])
        if not m:
            return
        base_reg, off_imm = reg(m.group(2)), imm(m.group(1))
        if base_reg == 'sp':   # a spill or a reload: the stack slot keeps the value
            if op in STORES:
                regs[f'sp{off_imm:+#x}'] = get(reg(ops[0]))
            else:
                regs[reg(ops[0])] = regs.get(f'sp{off_imm:+#x}', V(ptr=True))
            return
        base = get(base_reg)
        off = (base.k or 0) + off_imm
        if base.ptr and base.k is not None and (base.idx or base.stride):
            if MONSTERS[0] <= off < MONSTERS[1]:
                site('M', 0)
            elif INTERACTIVES[0] <= off < INTERACTIVES[1]:
                site('I', 0)
        if op in LOADS:
            regs[reg(ops[0])] = V(ptr=True)   # a loaded value may be a pointer (a TheGame pointer field, a Monster)
        return
    if op in ('mult', 'multu') and len(ops) == 2:
        regs['lo'] = product(get(reg(ops[0])), get(reg(ops[1])))   # the two-operand form writes only LO (mflo reads it)
        return
    if op in LO_WRITERS:
        regs['lo'] = V(idx=True)   # a divide, a multiply-add or a move to LO: what mflo reads next is no stride term
    rd = reg(ops[0]) if ops else None
    if rd is None or rd == 'zero' or op.startswith(('mt', 'c.', 'teq', 'tne', 'sync', 'syscall', 'cache')):
        return   # moves to other units and the like write no general register
    if op in ('add', 'dadd'):
        op = 'addu'   # the trapping forms compute the same value
    elif op in ('addi', 'daddi'):
        op = 'addiu'
    if op == 'move' and len(ops) == 2:
        regs[rd] = get(reg(ops[1]))
        return
    if op in ('or', 'por') and len(ops) == 3 and 'zero' in (reg(ops[1]), reg(ops[2])):
        regs[rd] = get(reg(ops[2]) if reg(ops[1]) == 'zero' else reg(ops[1]))
        return
    if op in ('movz', 'movn') and len(ops) == 3:
        old, new = get(rd), get(reg(ops[1]))
        regs[rd] = new if same(old, unknown()) else join(old, new)   # a conditional move: either value
        return
    v = unknown()
    if op == 'lui' and len(ops) == 2:
        v = V(k=(imm(ops[1]) << 16) & 0xFFFFFFFF)
    elif op in ('ori', 'addiu', 'daddiu') and len(ops) == 3:
        a, i = get(reg(ops[1])), imm(ops[2])
        if a.k is not None and i is not None:
            v = V(a.ptr, a.stride, a.idx, (a.k | i) if op == 'ori' else a.k + s16(i & 0xFFFF))
    elif op in ('subu', 'dsubu') and len(ops) == 3 and get(reg(ops[1])).ptr and get(reg(ops[2])).const() \
            and stride_step(get(reg(ops[2])).k) and get(reg(ops[1])).k is not None:
        # a pointer walking the slots down by subtracting the stride
        k = stepped(get(reg(ops[1])).k, -signed(get(reg(ops[2])).k), sites is not None)
        site('S', k)
        v = V(ptr=True, stride=True, k=k)
    elif op in ('addu', 'daddu') and len(ops) == 3:
        a, b = get(reg(ops[1])), get(reg(ops[2]))
        p, c = (a, b) if a.ptr else (b, a)
        if p.ptr and c.const() and stride_step(c.k) and p.k is not None:
            # a pointer walking the slots: the stride (or a multiple) added to it, up or down
            k = stepped(p.k, signed(c.k), sites is not None)
            site('S', k)
            regs[rd] = V(ptr=True, stride=True, k=k)
            return
        if a.ptr and b.ptr:
            # a pointer plus a loaded value: the value may be an index already scaled (an index spilled and reloaded from a field)
            v = V(True, a.stride or b.stride, True, None if a.k is None or b.k is None else a.k + b.k)
        else:
            v = V(a.ptr or b.ptr, a.stride or b.stride, a.idx or b.idx, None if a.k is None or b.k is None else a.k + b.k)
            if not a.ptr and not b.ptr and a.k is None and b.k is None:
                v = V(idx=True, k=None)
        v = game_address(v)
        if v.ptr and v.stride and not (a.ptr and a.stride) and not (b.ptr and b.stride) and v.k is not None:
            site('S', field(v.k, sites is not None))
    elif op in ('mult', 'multu') and len(ops) == 3:
        v = product(get(reg(ops[1])), get(reg(ops[2])))
        regs['lo'] = v
    elif op in ('sll', 'dsll') and len(ops) == 3:
        a = get(reg(ops[1]))
        v = V(k=(a.k << imm(ops[2])) & 0xFFFFFFFF) if a.const() else V(idx=True)
    elif op == 'mflo' and len(ops) == 1:
        v = regs.get('lo', V(idx=True))
    elif op in ('subu', 'dsubu', 'and', 'andi', 'or', 'xor', 'xori', 'srl', 'sra', 'dsrl', 'dsra', 'mfhi', 'slt', 'sltu',
                'slti', 'sltiu', 'div', 'divu'):
        v = V(idx=True)
    v = game_address(v)
    if v.ptr and v.k is not None:
        v.k = signed(v.k & 0xFFFFFFFF)   # a pointer's offset from its base, which may be below it
    regs[rd] = v


def signed(k):
    return k - (1 << 32) if k & 0x80000000 else k


def field(k, check=True):
    """A value site's field: this + i * stride + k with k inside one slot. A k past it (this + 0x11D10 is slot i + 1's field 0xB80 or
    slot i's 0x11D10) would put the window a slot off depending on which, so the scan stops for a review by hand. Checked only when the
    sites are recorded: a state the fixpoint passes through may not be the final one"""
    if check and not 0 <= k < STRIDE:
        raise ValueError(f'd8_sites: a value site with field 0x{k & 0xFFFFFFFF:X}, outside one slot: review it by hand')
    return k


def walk_start_ok(k):
    """A slot walk may start at offset k from TheGame: inside one stride of it, or a slot before slot 0 at a field inside a Monster"""
    return 0 <= k < STRIDE or (k < 0 and k % STRIDE >= 0xB80)


def stepped(k, step, check=True):
    """The field of a slot pointer stepped by `step` bytes. A walk from TheGame (0 <= k < stride) keeps it; one that starts a slot
    before slot 0 (a negative k) is that field of the next slot, which must be inside a Monster (0xB80 or more). A start at a stride or
    more (slot 0's tail, or slot 1 before its start) is ambiguous and stops the scan. Down, only one slot at a time: the window back from
    the table catches one step (the RAM under it is the spilled files')"""
    if check and step < 0 and step != -STRIDE:
        raise ValueError(f'd8_sites: a slot pointer stepped down {-step // STRIDE} slots at once: the table window catches one step')
    if check and not walk_start_ok(k):
        raise ValueError(f'd8_sites: a slot pointer walked from field 0x{k & 0xFFFFFFFF:X}, outside one slot: review it by hand')
    return k % STRIDE


def product(a, b):
    """The value of a multiply: the stride times an index is a stride term"""
    if (a.const() and a.k == STRIDE) or (b.const() and b.k == STRIDE):
        return V(stride=True)
    if a.const() and b.const():
        return V(k=(a.k * b.k) & 0xFFFFFFFF)
    return V(idx=True)


def game_address(v):
    """A constant inside TheGame (lui with addiu, ori or addu) is TheGame as a pointer base plus that offset"""
    if v.const() and GAME <= v.k < GAME + GAME_SIZE:
        return V(ptr=True, k=v.k - GAME)
    return v


# What the recompiler's remap can move (tools/runtime_patch, CodeGenerator::withRemap): any other site would fail the translation
MOVABLE = {'S': {'addu'}, 'M': {'lw', 'sw'}, 'I': {'lw', 'sw'}}


def scan(recomp):
    found = []
    for path in sorted(glob.glob(os.path.join(recomp, '*_0x*.cpp'))):
        name = os.path.basename(path).rsplit('_0x', 1)[0]
        text = open(path, errors='replace').read()
        ops = {a: op for a, op, _ in parse_text(text)}
        for addr, kind, k in scan_text(text):
            if ops[addr] not in MOVABLE[kind]:
                raise ValueError(f'd8_sites: {name} 0x{addr:X} is a {kind} site on {ops[addr]}, which the recompiler cannot move')
            found.append((name, addr, kind, k))
    return sorted(set(found), key=lambda s: s[1])


def in_arrays(off):
    return MONSTERS[0] <= off < MONSTERS[1] or INTERACTIVES[0] <= off < INTERACTIVES[1]


def reaching(recomp, arrays_only=False):
    """The functions that form an offset in this + 0x120380..0x12043F or that address in TheGame (a lui and a low half, the low half in
    an addiu, an ori or a load or store), or the slot stride up or down. arrays_only leaves out the ones that form only the scalar fields
    between and after the two arrays (m_gameMode, m_numMonsters...)"""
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
                c = ((lui[base] << 16) | (low & 0xFFFF)) if op == 'ori' else ((lui[base] << 16) + s16(low & 0xFFFF))
                c &= 0xFFFFFFFF
                off = c - GAME if GAME <= c < GAME + GAME_SIZE else c
                field = MONSTERS[0] <= off < INTERACTIVES[1] + 4
                if field and arrays_only:
                    field = in_arrays(off)
                step = c - (1 << 32) if c & 0x80000000 else c
                if field or (stride_step(c) and abs(step) <= 24 * STRIDE):   # a global's address can be a multiple too
                    names.add(os.path.basename(path).rsplit('_0x', 1)[0])
    return names


SLOT0 = GAME + 0xB80
HEADER = os.path.join(REPO, 'native', 'wotm_bigfight.hpp')


class Table:
    """Where slots 16 and up live: kExtraSlots, kExtraMonsters, kExtraInteractives and kExtraSlotCount in native/wotm_bigfight.hpp"""

    def __init__(self, slots, monsters, interactives, count):
        self.slots, self.monsters, self.interactives, self.count = slots, monsters, interactives, count


def read_table(header=HEADER):
    text = open(header).read()

    def const(name):
        m = re.search(rf'constexpr uint32_t {name} = (0x[0-9A-Fa-f]+|\d+)u;', text)
        if not m:
            raise ValueError(f'd8_sites: no literal {name} in {header}')
        return int(m.group(1), 0)

    return Table(const('kExtraSlots'), const('kExtraMonsters'), const('kExtraInteractives'), const('kExtraSlotCount'))


def windows(kind, k, table):
    """The remap windows [(lo, span, delta)] of a site (32-bit words). S: a slot 16 to 16 + count pointer with field k onto the table
    (slot 16 + count is the end pointer of a loop over every slot: it lands just past the table, so the loop's compare still meets it),
    and a step down from the table's first slot back onto slot 15. M and I: entries 16 to 15 + count of m_monsters or m_slotInteractive"""
    if kind == 'S':
        delta = (table.slots - (SLOT0 + 16 * STRIDE)) & 0xFFFFFFFF
        back = (table.slots + k - 0xB80 - STRIDE) & 0xFFFFFFFF
        return [((GAME + k + 16 * STRIDE) & 0xFFFFFFFF, (table.count + 1) * STRIDE, delta), (back, STRIDE, (-delta) & 0xFFFFFFFF)]
    lo, to = (GAME + MONSTERS[1], table.monsters) if kind == 'M' else (GAME + INTERACTIVES[1], table.interactives)
    return [(lo, 4 * table.count, (to - lo) & 0xFFFFFFFF)]


def remap_toml(sites, table):
    """The [[remap]] entries PS2Recomp reads (tools/runtime_patch: config_manager)"""
    out = ['# Generated by tools/d8_sites.py --toml from config/d8_sites.csv and native/wotm_bigfight.hpp: do not edit\n']
    for name, addr, kind, k in sites:
        ws = ', '.join(f'[0x{lo:X}, 0x{span:X}, 0x{d:X}]' for lo, span, d in windows(kind, k, table))
        out.append(f'[[remap]]  # {name} {kind}\naddress = 0x{addr:06X}\nwindows = [{ws}]\n')
    return '\n'.join(out)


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
    g.add_argument('--toml', metavar='OUT')
    a = ap.parse_args()
    if a.toml:
        with open(a.toml, 'w') as f:
            f.write(remap_toml(read_list(a.list), read_table()))
        return 0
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
        jumps = []
        for path in sorted(glob.glob(os.path.join(a.recomp, '*_0x*.cpp'))):
            jumps += [(os.path.basename(path).rsplit('_0x', 1)[0], j) for j in unresolved_jumps(open(path, errors='replace').read())]
        print(f'{len(jumps)} jumps through a register with no case list (the scan stops there; check what follows by hand):')
        for name, j in jumps:
            print(f'  {name} 0x{j:X}')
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
