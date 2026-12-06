# ABOUTME: Counts the recompiled functions (recomp/retail) that reach TheGame's monster slots: this + 0x1203xx, the 0x11190 slot stride.
# ABOUTME: Usage: python3 slotrefs.py recomp/retail [list]. Reads the asm comments only; prints counts (and names with 'list').
import glob, os, re, sys, collections
d = sys.argv[1]
hits = collections.defaultdict(set)
for path in glob.glob(os.path.join(d, '*_0x*.cpp')):
    name = os.path.basename(path).rsplit('_0x', 1)[0]
    text = open(path, errors='replace').read()
    asm = re.findall(r'// 0x[0-9a-f]+: 0x[0-9a-f]+\s+(.*)', text)
    lui = {}
    for ins in asm:
        m = re.match(r'lui\s+\$(\w+), (0x[0-9A-Fa-f]+)', ins)
        if m:
            lui[m.group(1)] = int(m.group(2), 16)
            continue
        m = re.match(r'(?:addiu|ori|lw|sw|lb|lbu|lh|lhu|sb|sh)\s+\$(\w+), (?:\$(\w+), )?(-?0x[0-9A-Fa-f]+)(?:\(\$(\w+)\))?', ins)
        if m:
            base = m.group(2) or m.group(4)
            off = int(m.group(3), 16)
            if base in lui:
                full = ((lui[base] << 16) + off) & 0xFFFFFFFF
                if 0x3D3920 <= full < 0x3D39C0:
                    hits['abs m_monsters/m_num*'].add(name)
                if lui[base] == 0x1 and (off & 0xFFFF) == 0x1190:
                    hits["stride lui 1 + 0x1190"].add(name)
                if lui[base] == 0x12 and 0x0380 <= (off & 0xFFFF) < 0x03E8:
                    hits['this+0x1203xx'].add(name)
        if re.search(r'0x11190\b', ins, re.I):
            hits['stride 0x11190'].add(name)
        if re.search(r'0x1119\b', ins, re.I) or re.search(r'\b0x1(19|1A)\b', ins):
            pass
allf = set().union(*hits.values())
for k, v in hits.items():
    print(f'{k}: {len(v)}')
print('any:', len(allf))
if len(sys.argv) > 2:
    for n in sorted(allf):
        print(' ', n)
