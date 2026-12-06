# ABOUTME: Compares the base and branch native image of each frame snapcmp.sh replayed (--vu1cmp *_nat.png), pixel for pixel,
# ABOUTME: and their [vu1check] lines. Usage: python natcmp.py <snapcmp.sh out folder> (needs Pillow).
import re, sys
from pathlib import Path
from PIL import Image
d = Path(sys.argv[1])
same = 0
names = sorted(p.name for p in (d / 'branch').glob('*_nat.png'))
for n in names:
    a, b = Image.open(d / 'base' / n).convert('RGB'), Image.open(d / 'branch' / n).convert('RGB')
    eq = a.size == b.size and a.tobytes() == b.tobytes()
    same += eq
    print(n, a.size, 'identical' if eq else 'DIFFERENT')
print(f'{same} of {len(names)} native images identical')
la = [re.sub(r'/[^ ]*/(base|branch)/', '/', l) for l in (d / 'base.err.log').read_text(errors='replace').splitlines() if l.startswith('[vu1check] g=')]
lb = [re.sub(r'/[^ ]*/(base|branch)/', '/', l) for l in (d / 'branch.err.log').read_text(errors='replace').splitlines() if l.startswith('[vu1check] g=')]
print(f'[vu1check] g= lines: base {len(la)}, branch {len(lb)}, identical: {la == lb}')
