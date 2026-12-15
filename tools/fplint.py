#!/usr/bin/env python3
# ABOUTME: Refuses fast-math compiler flags in the port's build files and float self-comparisons (x == x, x != x) in native/: both
# ABOUTME: let Windows, the Mac and the browser compute different game states, which desyncs an online match.
"""Usage: python tools/fplint.py            (every file it checks; exit 1 with findings)
       python tools/fplint.py --staged   (the same, only when the commit stages a file it checks: the pre-commit hook)

Every build of the game rounds each float operation on its own, as the PS2 does: /fp:precise on MSVC, -ffp-contract=off
-fno-fast-math on clang and gcc (tools/runtime_patch/wotm-runtime.patch, ReleaseMode.cmake). A fast-math flag lets one compiler fuse
a*b+c into an FMA, reorder sums or assume no NaN where another does not, so two machines in a network match drift apart.

1. Flags: /fp:fast, /fp:contract, -ffast-math, -Ofast, -ffp-model=fast|aggressive, -ffp-contract=fast|on and the single
   -f*-math options that fast-math is made of, outside comments, in native/'s CMake files, in the CMake hunks of the runtime
   patches (added and kept lines) and in the build scripts (repo root and tools/). The PS2 decompilation's own ee-gcc build
   (config/, tools/wsl/) is not the port and is not checked.
2. Self-comparisons in native/ (C++): under fast math the compiler assumes no NaN and folds `x == x` to true and `x != x` to false,
   so a NaN test silently does nothing on one platform. Use std::isnan / std::isfinite for a computed value and a separate bool for
   "was this set". A line that needs the comparison on purpose ends with the comment `fplint: ok`.
native/third_party (vendored code) is skipped.
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CPP_EXT = (".hpp", ".h", ".cpp", ".inc")
SCRIPT_EXT = (".sh", ".ps1", ".bat", ".cmd")
SKIP_DIRS = {"third_party", "build"}

# the same operand on both sides: a name with members, indexes and calls without arguments
OPERAND = r"[A-Za-z_]\w*(?:(?:\.|->)[A-Za-z_]\w*|\[[\w+\- ]*\]|\(\))*"
SELF = re.compile(r"(?<![\w.>\]])(%s)\s*([!=]=)\s*\1(?![\w.\[(]|->)" % OPERAND)
LINE_COMMENT = re.compile(r"//.*$")
STRING = re.compile(r'"(?:\\.|[^"\\])*"')
FLAG = re.compile(r"(?<![\w-])(/fp:fast|/fp:contract|-ffast-math|-Ofast|-funsafe-math-optimizations|-ffinite-math-only"
                  r"|-fno-honor-nans|-fno-honor-infinities|-fassociative-math|-freciprocal-math|-fno-signed-zeros"
                  r"|-ffp-model=(?:fast|aggressive)|-ffp-contract=(?:fast|on))(?![\w-])")
BATCH_COMMENT = re.compile(r"^\s*(?:@?rem\b|::)", re.IGNORECASE)


def self_compares(text):
    """[(line number, "a op a")] of the float self-comparisons in C++ text."""
    out = []
    for n, line in enumerate(text.splitlines(), 1):
        if "fplint: ok" in line:
            continue
        code = STRING.sub('""', LINE_COMMENT.sub("", line))
        out += [(n, "%s %s %s" % (m.group(1), m.group(2), m.group(1))) for m in SELF.finditer(code)]
    return out


def fast_math_flags(text, batch=False):
    """[(line number, flag)] of the fast-math flags outside comments in CMake or script text (`#` comments; REM and :: in batch)."""
    out = []
    for n, line in enumerate(text.splitlines(), 1):
        if batch:
            if BATCH_COMMENT.match(line):
                continue
        else:
            line = line.split("#", 1)[0]
        out += [(n, m.group(1)) for m in FLAG.finditer(line)]
    return out


def patch_fast_math_flags(text):
    """[(patched file, patch line number, flag)]: the flags on the added and kept lines of a patch's CMake files."""
    out, target = [], None
    for n, line in enumerate(text.splitlines(), 1):
        if line.startswith("diff --git "):
            target = line.rsplit(" b/", 1)[-1]
            continue
        if line.startswith(("+++", "---", "@@")) or not line[:1] in ("+", " "):
            continue
        if target and (target.endswith("CMakeLists.txt") or target.endswith(".cmake")):
            out += [(target, n, flag) for _n, flag in fast_math_flags(line[1:])]
    return out


def walk(top, exts):
    for dirpath, dirs, names in os.walk(top):
        dirs[:] = sorted(d for d in dirs if d not in SKIP_DIRS)
        for name in sorted(names):
            if name.endswith(exts):
                yield Path(dirpath) / name


def findings(root=ROOT):
    """[{file, line, message}] (file relative to root, forward slashes)."""
    root = Path(root)
    out = []

    def add(path, line, message):
        out.append({"file": path.relative_to(root).as_posix(), "line": line, "message": message})

    native = root / "native"
    for p in walk(native, CPP_EXT):
        for n, expr in self_compares(p.read_text(encoding="utf-8", errors="replace")):
            add(p, n, "`%s` is constant under fast math: std::isnan for a computed value, a bool for \"was set\"" % expr)
    for p in walk(native, ("CMakeLists.txt", ".cmake")):
        for n, flag in fast_math_flags(p.read_text(encoding="utf-8", errors="replace")):
            add(p, n, "fast-math flag %s: the game's builds keep strict float rules" % flag)
    for p in sorted((root / "tools" / "runtime_patch").glob("*.patch")):
        for target, n, flag in patch_fast_math_flags(p.read_text(encoding="utf-8", errors="replace")):
            add(p, n, "fast-math flag %s in %s: the game's builds keep strict float rules" % (flag, target))
    scripts = [p for d in (root, root / "tools") if d.is_dir() for p in sorted(d.iterdir()) if p.is_file() and p.suffix in SCRIPT_EXT]
    for p in scripts:
        text = p.read_text(encoding="utf-8", errors="replace")
        for n, flag in fast_math_flags(text, batch=p.suffix in (".bat", ".cmd")):
            add(p, n, "fast-math flag %s: the game's builds keep strict float rules" % flag)
    return out


def staged_paths():
    out = subprocess.run(["git", "diff", "--cached", "--name-only", "--diff-filter=ACM"], cwd=ROOT, capture_output=True, text=True)
    return [p for p in out.stdout.split("\n") if p]


def checked(path):
    """Whether a repo-relative path is one of the files findings() reads."""
    parts = path.split("/")
    if parts[0] == "native":
        return not SKIP_DIRS.intersection(parts) and path.endswith(CPP_EXT + ("CMakeLists.txt", ".cmake"))
    if path.startswith("tools/runtime_patch/"):
        return path.endswith(".patch")
    in_script_dir = len(parts) == 1 or (len(parts) == 2 and parts[0] == "tools")
    return in_script_dir and path.endswith(SCRIPT_EXT)


def main(argv):
    if "-h" in argv or "--help" in argv:
        print(__doc__)
        return 0
    if "--staged" in argv and not any(checked(p) for p in staged_paths()):
        return 0
    found = findings()
    for f in found:
        print("%s:%d: %s" % (f["file"], f["line"], f["message"]))
    if found:
        print("fplint: %d finding(s). See python tools/fplint.py --help." % len(found))
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
