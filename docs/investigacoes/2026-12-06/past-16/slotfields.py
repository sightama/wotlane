# ABOUTME: Per TheGame offset 0x120380..0x12043F, how many recompiled functions form it (lui 0x12 + offset), and the slot-stride users.
# ABOUTME: Usage: python3 slotfields.py recomp/retail [list]. Reads the asm comments only.
import glob, os, re, sys, collections
d = sys.argv[1]
byoff = collections.defaultdict(set)
stride = set()
for path in glob.glob(os.path.join(d, '*_0x*.cpp')):
    name = os.path.basename(path).rsplit('_0x', 1)[0]
    lui = {}
    for ins in re.findall(r'// 0x[0-9a-f]+: 0x[0-9a-f]+\s+(.*)', open(path, errors='replace').read()):
        m = re.match(r'lui\s+\$(\w+), (0x[0-9A-Fa-f]+)', ins)
        if m:
            lui[m.group(1)] = int(m.group(2), 16)
            continue
        m = re.match(r'(?:addiu|ori|lw|sw|lb|lbu|lh|lhu|sb|sh|lwc1|swc1)\s+\$(\w+), (?:\$(\w+), )?(-?0x[0-9A-Fa-f]+)(?:\(\$(\w+)\))?', ins)
        if m:
            base = m.group(2) or m.group(4)
            off = int(m.group(3), 16) & 0xFFFF
            if base in lui and lui[base] == 0x12 and 0x0380 <= off < 0x0440:
                byoff[off].add(name)
            if base in lui and lui[base] == 0x1 and off == 0x1190:
                stride.add(name)
for off in sorted(byoff):
    names = sorted(byoff[off])
    print(f'0x12{off:04X}: {len(names):3d}  {", ".join(n.split("__")[0] + "::" + (n.split("__")[1][:12] if "__" in n else "") for n in names[:6])}{" ..." if len(names) > 6 else ""}')
print(f'stride users: {len(stride)}')
if len(sys.argv) > 2:
    for n in sorted(stride):
        print(' ', n)
