# ABOUTME: Summarizes one thread of a macOS `sample` report: inclusive share of chosen functions and the top functions by self time.
# ABOUTME: Used to see where the native game thread's time goes (hierarchy walk, VU0, game update) without Instruments.
"""usage: python3 tools/sample_top.py <sample.txt> [--thread GameThread] [--top 25] [--fn substring ...]

<sample.txt> is the output of `sample <pid> <seconds> -file <sample.txt>`. Counts outside the thread's idle waits are the
"busy" samples; shares are of those. --fn takes substrings of symbol names (default: the hierarchy walk and VU0 entry points);
each prints the busy samples that have it anywhere in their stack (counted once per stack).
"""
import argparse
import re
import sys

LINE = re.compile(r"^(?P<indent>[ +!:|]*)(?P<count>\d+) (?P<name>.+?)(?:  \(in [^)]*\).*)?$")
IDLE = ("__psynch_cvwait", "__semwait_signal", "mach_msg", "__ulock_wait", "kevent", "nanosleep", "__workq_kernreturn",
        "_pthread_cond_wait", "__psynch_mutexwait")
DEFAULT_FNS = ["hier__Fii", "hierTraceCsList", "hierTraverseAsm", "hierCsUpdateAsm", "pktAddVu1ObjAsm", "hierTraceWorld",
               "hierShadow", "executeVU0Microprogram", "wotmVu0NativeRun", "Update__7TheGame", "copyVu0"]


def parse_thread(lines, thread):
    """Returns (depth, count, name) nodes of the thread's call tree."""
    start = None
    for k, line in enumerate(lines):
        if re.match(r"^ +\d+ Thread_\S+", line) and thread in line:
            start = k
            break
    if start is None:
        sys.exit(f"no thread matching {thread!r} in the report")
    base = len(lines[start]) - len(lines[start].lstrip())
    nodes = []
    for line in lines[start + 1:]:
        if not line.strip() or re.match(r"^ +\d+ Thread_", line):
            break
        m = LINE.match(line.rstrip("\n"))
        if not m:
            continue
        depth = len(m.group("indent")) - base
        nodes.append((depth, int(m.group("count")), m.group("name").strip()))
    return nodes


def leaves(nodes):
    """Each node's self count and its stack (names from the root), as (self, stack) pairs."""
    out = []
    stack = []
    for k, (depth, count, name) in enumerate(nodes):
        while stack and stack[-1][0] >= depth:
            stack.pop()
        stack.append((depth, name))
        # children are the following nodes one level deeper until a node at this depth or above
        child = 0
        first_child_depth = None
        for depth2, count2, _ in nodes[k + 1:]:
            if depth2 <= depth:
                break
            if first_child_depth is None:
                first_child_depth = depth2
            if depth2 == first_child_depth:
                child += count2
        self_count = count - child
        if self_count > 0:
            out.append((self_count, [n for _, n in stack]))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("report")
    ap.add_argument("--thread", default="GameThread")
    ap.add_argument("--top", type=int, default=25)
    ap.add_argument("--fn", nargs="*", default=DEFAULT_FNS)
    ap.add_argument("--under", help="also break down the samples that have this function in their stack")
    args = ap.parse_args()
    with open(args.report, encoding="utf-8", errors="replace") as f:
        lines = f.readlines()
    samples = leaves(parse_thread(lines, args.thread))
    busy = [(c, s) for c, s in samples if not any(i in s[-1] for i in IDLE)]
    total = sum(c for c, _ in busy)
    if total == 0:
        sys.exit("no busy samples")
    print(f"busy samples: {total} (idle {sum(c for c, _ in samples) - total})")
    for fn in args.fn:
        n = sum(c for c, s in busy if any(fn in name for name in s))
        print(f"  {100.0 * n / total:5.1f}%  {fn}")
    if args.under:
        inside = [(c, s[next(k for k, name in enumerate(s) if args.under in name):]) for c, s in busy
                  if any(args.under in name for name in s)]
        sub = sum(c for c, _ in inside)
        print(f"under {args.under}: {sub} samples ({100.0 * sub / total:.1f}% of busy); functions below it, inclusive:")
        incl = {}
        for c, s in inside:
            for name in set(s[1:]):
                incl[name] = incl.get(name, 0) + c
        for name, c in sorted(incl.items(), key=lambda kv: -kv[1])[:args.top]:
            print(f"  {100.0 * c / sub:5.1f}%  {name[:110]}")
        selfs_in = {}
        for c, s in inside:
            selfs_in[s[-1]] = selfs_in.get(s[-1], 0) + c
        print(f"  by self time below {args.under}:")
        for name, c in sorted(selfs_in.items(), key=lambda kv: -kv[1])[:args.top]:
            print(f"  {100.0 * c / sub:5.1f}%  {name[:110]}")
    selfs = {}
    for c, s in busy:
        selfs[s[-1]] = selfs.get(s[-1], 0) + c
    print(f"top {args.top} by self time:")
    for name, c in sorted(selfs.items(), key=lambda kv: -kv[1])[:args.top]:
        print(f"  {100.0 * c / total:5.1f}%  {name[:110]}")


if __name__ == "__main__":
    main()
