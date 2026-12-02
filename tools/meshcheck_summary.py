#!/usr/bin/env python3
# ABOUTME: Summarizes the [meshcheck] lines of native logs (WOTM_MESHCHECK: GPU meshes against the CPU path in the same redraw):
# ABOUTME: per log, the views checked, the pixels over 2 and over 8 levels for GPU vs CPU and for CPU vs CPU (the check's noise).
"""usage: python3 tools/meshcheck_summary.py <log> [<log>...] [--worst N]
  --worst N  also list the N views with the most GPU-only pixels over 8 levels (GPU vs CPU minus CPU vs CPU)"""
import re
import sys

LINE = re.compile(r"\[meshcheck\] view (\d+): (\d+)x(\d+), GPU mesh vertices (\d+); GPU vs CPU: worst (\d+) levels, pixels over 2: (\d+), "
                  r"over 8: (\d+) \(box ([^)]*)\); CPU vs CPU: worst (\d+), over 2: (\d+), over 8: (\d+)")


def main(argv):
    worst_n = 0
    logs = []
    i = 0
    while i < len(argv):
        if argv[i] in ("-h", "--help"):
            print(__doc__)
            return 0
        if argv[i] == "--worst":
            worst_n = int(argv[i + 1])
            i += 2
            continue
        logs.append(argv[i])
        i += 1
    if not logs:
        print(__doc__, file=sys.stderr)
        return 2
    for path in logs:
        views = []
        with open(path, errors="replace") as f:
            for line in f:
                m = LINE.search(line)
                if m:
                    g = m.groups()
                    v = [int(x) for x in g[:7] + g[8:]]
                    views.append({"view": v[0], "pixels": v[1] * v[2], "verts": v[3], "worst": v[4], "over2": v[5], "over8": v[6],
                                  "box": g[7], "nworst": v[7], "nover2": v[8], "nover8": v[9]})
        if not views:
            print(f"{path}: no [meshcheck] lines")
            continue
        px = sum(v["pixels"] for v in views)
        o2, o8 = sum(v["over2"] for v in views), sum(v["over8"] for v in views)
        n2, n8 = sum(v["nover2"] for v in views), sum(v["nover8"] for v in views)
        extra8 = [max(0, v["over8"] - v["nover8"]) for v in views]
        print(f"{path}: {len(views)} views, GPU mesh vertices per view {min(v['verts'] for v in views)} to {max(v['verts'] for v in views)}")
        print(f"  GPU vs CPU: pixels over 2 {o2} ({100 * o2 / px:.4f}%), over 8 {o8} ({100 * o8 / px:.4f}%)")
        print(f"  CPU vs CPU: pixels over 2 {n2} ({100 * n2 / px:.4f}%), over 8 {n8} ({100 * n8 / px:.4f}%)")
        print(f"  GPU-only pixels over 8 per view: median {sorted(extra8)[len(extra8) // 2]}, max {max(extra8)}; "
              f"views with none: {sum(1 for e in extra8 if e == 0)}")
        for v in sorted(views, key=lambda v: v["over8"] - v["nover8"], reverse=True)[:worst_n]:
            print(f"    view {v['view']}: over 8 {v['over8']} (noise {v['nover8']}), over 2 {v['over2']} (noise {v['nover2']}), box {v['box']}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
