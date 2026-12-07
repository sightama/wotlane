# ABOUTME: Sizes (bytes of MIPS, from native/wotm_syms.h) of the recompiled functions slotrefs.py lists as reaching TheGame's monster slots,
# ABOUTME: smallest first, with a running total. Usage: python3 slotsizes.py <names file from "slotrefs.py recomp/retail list"> native/wotm_syms.h
import re
import sys

names = [l.strip() for l in open(sys.argv[1]) if l.strip() and not l.startswith(('this', 'stride', 'any', 'abs'))]
syms = {}
for m in re.finditer(r'constexpr uint32_t (\w+) = 0x([0-9A-Fa-f]+);\s*// size 0x([0-9A-Fa-f]+)', open(sys.argv[2]).read()):
    syms[m.group(1)] = int(m.group(3), 16)
rows = sorted((syms.get(n, -1), n) for n in names)
total = 0
for size, n in rows:
    total += max(size, 0)
    print(f'{size:6d} {total:7d}  {n}')
print(f'{len(rows)} functions, {total} bytes ({total // 4} instructions)')
