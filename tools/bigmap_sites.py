#!/usr/bin/env python3
# ABOUTME: Finds the instructions of the translated game (recomp/retail) that form an address in one of the tables a super map moves
# ABOUTME: (native/wotm_bigmap.hpp): the remap sites of super map Phase 1. Writes or checks config/bigmap_sites.csv, writes their TOML.
"""Find the super map remap sites in the translated game.

The tables native/wotm_bigmap.hpp moves (Interactives::s_dbInteractive, PedGroup::s_allPedGroups, texInfo, AiPathNet::monster,
PathNet::fodder, PathNet::ped) are static, so the game addresses each one as `lui $r, hi` followed by an `addiu` (a value site, V:
the table's base, or a field of it, goes into a register) or a load or store with an offset on $r (an address site, A). The scan
follows each lui's register in address order until another instruction writes it and records every use whose address falls in a
table. A use the recompiler cannot move (anything but ADDIU, LW and SW) is recorded as kind ?, which --write and --check refuse.
The stage image (linked for 0xA00000) is a seventh table: its base is a bare lui (kind U), a site only in the two stage loaders
(LoadLevelDB, LoadLevelFiles), under its own gate g_wotmBigStage.

It is a lower bound: a table reached from a base below it (the lui of a neighbour plus a large offset) shows up only when the
address lands inside the table, and a pointer the game keeps elsewhere shows only where it was formed. That is why the list is kept
in the repo, reviewed by hand (docs/investigacoes/2026-12-10/super-map-phase1/README.md), and --check fails when the scan changes.

While the big-map gate is on (g_wotmBigMap), a value site in [table, table + retail size) moves by (moved - table), and an address
site in [table, table + moved size) does: an index past the retail table reaches the moved table's extra room.

Usage:
  python3 tools/bigmap_sites.py --write          scan recomp/retail and write config/bigmap_sites.csv
  python3 tools/bigmap_sites.py --check          scan and compare with config/bigmap_sites.csv (exit 1 on any difference)
  python3 tools/bigmap_sites.py --scan           print every hit, including kind ? (for review)
  python3 tools/bigmap_sites.py --toml <out>     the list's [[remap]] entries for PS2Recomp's config (tools/setup_runtime.sh runs it)
  python3 tools/bigmap_sites.py --data <elf>     the data words of the ELF (disc/SCUS_971.97) that hold an address inside a table
Options: --recomp <dir> (default recomp/retail), --list <csv> (default config/bigmap_sites.csv).
The translated game is not in the repo (game code): without it --check says so and exits 0.
"""
import argparse
import csv
import glob
import os
import re
import struct
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEADER = os.path.join(REPO, 'native', 'wotm_bigmap.hpp')
GATE = 'g_wotmBigMap'
STAGE_GATE = 'g_wotmBigStage'
STAGE_LOADERS = ('LoadLevelDB__5Shell', 'LoadLevelFiles__5Shell')   # zipInflateAll, fileOnlyNgpFile and dbInitDb get the stage's base
INSN = re.compile(r'// (0x[0-9a-f]+): 0x[0-9a-f]+[ \t]+(\w+(?:\.\w+)?)[ \t]*(.*?)[ \t]*(?:\(Delay Slot\))?$', re.M)
MEM = re.compile(r'(-?0x[0-9a-fA-F]+|-?\d+)\((\$\w+)\)')
CALLER_SAVED = {'$at', '$v0', '$v1', '$a0', '$a1', '$a2', '$a3', '$t0', '$t1', '$t2', '$t3', '$t4', '$t5', '$t6', '$t7', '$t8',
                '$t9', '$ra'}   # what a call may leave changed
TARGET = re.compile(r'\. \+ 4 \+ \((-?0x[0-9a-fA-F]+) << 2\)')   # a branch's target, as the translator writes it
STORES = {'sb', 'sh', 'sw', 'sd', 'sq', 'swc1', 'sdc1', 'sqc2', 'swl', 'swr', 'sdl', 'sdr'}


class Table:
    """A table the gate moves. lui_functions: the stage image, whose base is a bare `lui` (0xA00000): only those functions' luis are
    sites (the menus load their own images at the same address and stay)"""

    def __init__(self, name, stock, stock_bytes, moved, moved_bytes, gate=GATE, lui_functions=None):
        self.name, self.stock, self.stock_bytes, self.moved, self.moved_bytes = name, stock, stock_bytes, moved, moved_bytes
        self.gate, self.lui_functions = gate, lui_functions


def read_tables(header=HEADER):
    """The tables of native/wotm_bigmap.hpp, from its literal constants"""
    consts = {m.group(1): int(m.group(2), 0) for m in re.finditer(r'\b(k\w+) = (0x[0-9A-Fa-f]+|\d+)u\b', open(header).read())}

    def c(name):
        if name not in consts:
            raise ValueError(f'bigmap_sites: no literal {name} in {header}')
        return consts[name]

    return [Table('interactives', c('kStockInteractives'), 4 * c('kStockInteractiveSlots'), c('kInteractives'), 4 * c('kInteractiveSlots')),
            Table('pedgroups', c('kStockPedGroups'), 4 * c('kStockPedGroupSlots'), c('kPedGroups'), 4 * c('kPedGroupSlots')),
            Table('texinfo', c('kStockTexInfo'), c('kTexInfoStride') * c('kStockTexIds'), c('kTexInfo'), c('kTexInfoStride') * c('kTexIds')),
            Table('monsternet', c('kStockMonsterNet'), c('kMonsterNetBytes'), c('kMonsterNet'), c('kMonsterNetBig')),
            Table('foddernet', c('kStockFodderNet'), c('kStockPathNetBytes'), c('kFodderNet'), c('kPathNetBig')),
            Table('pednet', c('kStockPedNet'), c('kStockPathNetBytes'), c('kPedNet'), c('kPathNetBig')),
            Table('stage', c('kStockStage'), 1, c('kStage'), 1, gate=STAGE_GATE, lui_functions=set(STAGE_LOADERS))]


def num(s):
    return int(s, 0)


def scan_text(text, tables, function=''):
    """[(address, table, kind, target)] of one translated function's instruction comments (kind U: a lui of the stage's base)"""
    hits = []
    his = {}   # register -> hi << 16 of the lui that last wrote it
    idx = {}   # register -> that hi plus an index (an addu of the lui's register and another): an indexed table access follows
    # Branches: the registers as the delay slot leaves them also reach the branch's target (a lui in a delay slot is used there
    # while the fall-through writes the register again). At a target the branch's values join what falls through.
    pending = {}   # target address -> (his, idx) of the branches to it
    branch = None   # (target) of the branch whose delay slot comes next
    call = False    # a call's delay slot comes next: after it, the caller-saved registers hold the callee's values
    stack = {}      # $sp offset -> the lui value spilled there (a reload from it brings it back)
    last = None
    for m in INSN.finditer(text):
        addr, op, args = int(m.group(1), 16), m.group(2), [a.strip() for a in m.group(3).split(',')]
        if addr == last:   # a delay slot the translator wrote twice
            continue
        last = addr
        if addr in pending:
            h, i = pending.pop(addr)
            his.update(h)
            idx.update(i)
        if branch is not None:
            delay_target, branch = branch, None
        else:
            delay_target = None
        after_call, call = call, op in ('jal', 'jalr')
        tm = TARGET.search(m.group(3))
        if op.startswith('b') and tm:
            branch = addr + 4 + 4 * num(tm.group(1))
        if op == 'lui' and len(args) == 2:
            idx.pop(args[0], None)
            his[args[0]] = (num(args[1]) & 0xFFFF) << 16
            hits += [(addr, t.name, 'U', his[args[0]]) for t in tables if t.lui_functions and function in t.lui_functions
                     and his[args[0]] == t.stock]
            if delay_target is not None:
                pending.setdefault(delay_target, ({}, {}))
                pending[delay_target][0].update(his)
                pending[delay_target][1].update(idx)
            continue
        target, kind = None, None
        if op in ('addiu', 'ori', 'daddiu', 'addi', 'daddi') and len(args) == 3 and args[1] in his:
            imm = num(args[2])
            target = (his[args[1]] + imm if op != 'ori' else his[args[1]] | (imm & 0xFFFF)) & 0xFFFFFFFF
            kind = 'V' if op == 'addiu' else '?'
        elif len(args) == 2:
            mm = MEM.fullmatch(args[1])
            base = his.get(mm.group(2), idx.get(mm.group(2))) if mm else None
            if base is not None:
                target = (base + num(mm.group(1))) & 0xFFFFFFFF
                kind = 'A' if op in ('lw', 'sw') else '?'
        if target is not None:
            for t in tables:
                if not t.lui_functions and t.stock <= target < t.stock + t.stock_bytes:
                    hits.append((addr, t.name, kind, target))
        indexed = moved = None
        if op in ('addu', 'daddu', 'add', 'dadd', 'or') and len(args) == 3:
            a, b = args[1], args[2]
            if '$zero' in (a, b):   # a register move: the lui's value goes along
                src = b if a == '$zero' else a
                moved = (his.get(src), idx.get(src))
            elif op != 'or':
                hi = [r for r in (a, b) if r in his or r in idx]
                if len(hi) == 1:
                    indexed = his.get(hi[0], idx.get(hi[0]))
        # the first operand is the destination for everything but stores, branches and jumps
        if args and args[0].startswith('$') and op not in STORES and not op.startswith(('b', 'j')):
            his.pop(args[0], None)
            idx.pop(args[0], None)
            if indexed is not None:
                idx[args[0]] = indexed
            if moved is not None:
                if moved[0] is not None:
                    his[args[0]] = moved[0]
                if moved[1] is not None:
                    idx[args[0]] = moved[1]
        sm = MEM.fullmatch(args[1]) if len(args) == 2 else None
        if sm and sm.group(2) == '$sp':
            off = num(sm.group(1))
            if op in STORES:
                if args[0] in his:
                    stack[off] = his[args[0]]
                else:
                    stack.pop(off, None)
            elif op in ('lw', 'ld', 'lq') and off in stack:
                his[args[0]] = stack[off]
        if delay_target is not None:
            pending.setdefault(delay_target, ({}, {}))
            pending[delay_target][0].update(his)
            pending[delay_target][1].update(idx)
        if after_call:
            for r in CALLER_SAVED:
                his.pop(r, None)
                idx.pop(r, None)
    return hits


def scan(recomp, tables):
    """[(function, address, table, kind)] of the translated game, by address"""
    sites = []
    for path in sorted(glob.glob(os.path.join(recomp, '*_0x*.cpp'))):
        name = os.path.basename(path).rsplit('_0x', 1)[0]
        sites += [(name, addr, table, kind) for addr, table, kind, _ in scan_text(open(path, errors='replace').read(), tables, name)]
    return sorted(sites, key=lambda s: s[1])


def elf_segments(path):
    """[(address, bytes, code)] of the ELF's allocated sections with contents (the game's ELF has one RWX segment, so the section
    headers tell code from data)"""
    d = open(path, 'rb').read()
    shoff, = struct.unpack_from('<I', d, 0x20)
    shnum, = struct.unpack_from('<H', d, 0x30)
    out = []
    for i in range(shnum):
        _, typ, flags, addr, off, size = struct.unpack_from('<6I', d, shoff + 40 * i)
        if typ == 1 and flags & 2 and addr and size:   # PROGBITS, SHF_ALLOC
            out.append((addr, d[off:off + size], bool(flags & 4)))   # SHF_EXECINSTR
    return out


def data_refs(segments, tables):
    """[(address, table, value)] of the aligned data words that hold an aligned address inside a table: pointers the game keeps in
    initialized data, which no instruction forms (the gate repoints them: native/wotm_bigmap.hpp kPointers)"""
    out = []
    for addr, data, code in segments:
        if code:
            continue
        for o in range(0, len(data) - 3 - (addr + 0) % 4, 4):
            a = addr + o
            if a % 4:
                continue
            v, = struct.unpack_from('<I', data, o)
            if v % 4:   # a pointer to a table's word is aligned; code and packed data in .data match by chance
                continue
            for t in tables:
                if not t.lui_functions and t.stock <= v < t.stock + t.stock_bytes:
                    out.append((a, t.name, v))
    return out


def window(kind, t):
    """The remap window (lo, span, delta) of a site on table t (32-bit words)"""
    return (t.stock, t.moved_bytes if kind == 'A' else t.stock_bytes, (t.moved - t.stock) & 0xFFFFFFFF)


def remap_toml(sites, tables):
    """The [[remap]] entries PS2Recomp reads (tools/runtime_patch: config_manager), each under its table's gate"""
    by_name = {t.name: t for t in tables}
    out = ['# Generated by tools/bigmap_sites.py --toml from config/bigmap_sites.csv and native/wotm_bigmap.hpp: do not edit\n']
    for name, addr, table, kind in sites:
        lo, span, d = window(kind, by_name[table])
        out.append(f'[[remap]]  # {name} {table} {kind}\naddress = 0x{addr:06X}\ngate = "{by_name[table].gate}"\n'
                   f'windows = [[0x{lo:X}, 0x{span:X}, 0x{d:X}]]\n')
    return '\n'.join(out)


def read_list(path):
    with open(path, newline='') as f:
        return sorted(((r['function'], int(r['address'], 16), r['table'], r['kind']) for r in csv.DictReader(f)), key=lambda s: s[1])


def write_list(path, sites):
    with open(path, 'w', newline='') as f:
        w = csv.writer(f, lineterminator='\n')
        w.writerow(['function', 'address', 'table', 'kind'])
        for name, addr, table, kind in sites:
            w.writerow([name, f'0x{addr:06X}', table, kind])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--recomp', default=os.path.join(REPO, 'recomp', 'retail'))
    ap.add_argument('--list', default=os.path.join(REPO, 'config', 'bigmap_sites.csv'))
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument('--write', action='store_true')
    g.add_argument('--check', action='store_true')
    g.add_argument('--scan', action='store_true')
    g.add_argument('--toml', metavar='OUT')
    g.add_argument('--data', metavar='ELF')
    a = ap.parse_args()
    tables = read_tables()
    if a.data:
        for addr, table, v in data_refs(elf_segments(a.data), tables):
            print(f'{table}\t0x{addr:06X}\tholds 0x{v:06X}')
        return 0
    if a.toml:
        with open(a.toml, 'w') as f:
            f.write(remap_toml(read_list(a.list), tables))
        return 0
    if not os.path.isfile(os.path.join(a.recomp, 'register_functions.cpp')):
        print(f'bigmap_sites: no translated game in {a.recomp} (run sh tools/setup_runtime.sh); nothing to scan')
        return 0
    sites = scan(a.recomp, tables)
    if a.scan:
        for name, addr, table, kind in sites:
            print(f'{table}\t{kind}\t0x{addr:06X}\t{name}')
        return 0
    odd = [s for s in sites if s[3] == '?']
    for name, addr, table, kind in odd:
        print(f'bigmap_sites: {name} 0x{addr:06X} addresses {table} with an instruction the recompiler cannot move', file=sys.stderr)
    if a.write:
        if odd:
            return 1
        write_list(a.list, sites)
        print(f'bigmap_sites: {len(sites)} sites in {len({s[0] for s in sites})} functions -> {a.list}')
        return 0
    listed = read_list(a.list)
    if sites != listed:
        for s in sorted(set(sites) - set(listed), key=lambda s: s[1]):
            print(f'bigmap_sites: new site {s[0]} 0x{s[1]:06X} {s[2]} {s[3]}')
        for s in sorted(set(listed) - set(sites), key=lambda s: s[1]):
            print(f'bigmap_sites: listed site gone {s[0]} 0x{s[1]:06X} {s[2]} {s[3]}')
        return 1
    print(f'bigmap_sites: {len(sites)} sites match {a.list}')
    return 1 if odd else 0


if __name__ == '__main__':
    sys.exit(main())
