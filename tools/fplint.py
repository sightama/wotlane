#!/usr/bin/env python3
# ABOUTME: Refuses fast-math compiler flags in the port's build files, loosening float pragmas and float self-comparisons (x == x,
# ABOUTME: x != x) in native/: each lets Windows, the Mac and the browser compute different game states, which desyncs an online match.
"""Usage: python tools/fplint.py            (every file it checks; exit 1 with findings)
       python tools/fplint.py --staged   (the same, only when the commit stages a file it checks: the pre-commit hook)

Every build of the game rounds each float operation on its own, as the PS2 does: /fp:precise on MSVC, -ffp-contract=off
-fno-fast-math on clang and gcc, on every build type (WotmStrictFloat in tools/runtime_patch/wotm-runtime.patch). A fast-math flag lets one compiler fuse
a*b+c into an FMA, reorder sums or assume no NaN where another does not, so two machines in a network match drift apart.

1. Flags: /fp:fast, /fp:contract (also spelled -fp:), -ffast-math, -Ofast, -ffp-model=fast|aggressive,
   -ffp-contract=fast|on|fast-honor-pragmas and the single
   -f*-math options that fast-math is made of, outside comments, in native/'s CMake files, in the CMake hunks of the runtime
   patches (added and kept lines) and in the build scripts (repo root and tools/). The PS2 decompilation's own ee-gcc build
   (config/, tools/wsl/) is not the port and is not checked.
2. Pragmas and attributes in native/ (C++) and in the C/C++ hunks of the runtime patches that loosen the rules for the code after
   them: #pragma float_control(precise, off), fp_contract(on), STDC FP_CONTRACT ON|DEFAULT, clang fp contract(fast|on) /
   reassociate(on) / reciprocal(on), _Pragma forms, and GCC optimize pragmas or optimize attributes asking for fast-math options.
   The strict forms (float_control(precise, on), fp_contract(off)) pass.
3. Self-comparisons in native/ (C++): under fast math the compiler assumes no NaN and folds `x == x` to true and `x != x` to false,
   so a NaN test silently does nothing on one platform. Use std::isnan / std::isfinite for a computed value and a separate bool for
   "was this set". Clang folds std::isnan too under -ffinite-math-only or -ffast-math: the strict flags are the guard, the spelling
   only keeps the intent readable. A line that needs a flagged form on purpose ends with the comment `fplint: ok`.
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
FLAG = re.compile(r"(?<![\w-])([/-]fp:fast|[/-]fp:contract|-ffast-math|-Ofast|-funsafe-math-optimizations|-ffinite-math-only"
                  r"|-fno-honor-nans|-fno-honor-infinities|-fassociative-math|-freciprocal-math|-fno-signed-zeros"
                  r"|-ffp-model=(?:fast|aggressive)|-ffp-contract=(?:fast-honor-pragmas|fast|on))(?![\w-])")
BATCH_COMMENT = re.compile(r"^\s*(?:@?rem\b|::)", re.IGNORECASE)
# source pragmas and attributes that turn contraction, reassociation or fast math back on for the code after them
PRAGMA_OPERATOR = re.compile(r'_Pragma\s*\(\s*"([^"]*)"\s*\)')
LOOSE_PRAGMA = re.compile(r"#\s*pragma\s+(?:float_control\s*\(\s*precise\s*,\s*off\b|fp_contract\s*\(\s*on\s*\)"
                          r"|STDC\s+FP_CONTRACT\s+(?:ON|DEFAULT)\b"
                          r"|clang\s+fp\b.*\b(?:contract\s*\(\s*(?:fast|on)|reassociate\s*\(\s*on|reciprocal\s*\(\s*on))")
OPTIMIZE = re.compile(r"\boptimize\s*\(([^)]*)\)")
FAST_OPTION = re.compile(r"fast-math|Ofast|unsafe-math|finite-math|associative-math|reciprocal-math|no-signed-zeros|no-honor"
                         r"|fp-contract=(?:fast|on)|fp-model=(?:fast|aggressive)")


def self_compares(text):
    """[(line number, "a op a")] of the float self-comparisons in C++ text."""
    out = []
    for n, line in enumerate(text.splitlines(), 1):
        if "fplint: ok" in line:
            continue
        code = STRING.sub('""', LINE_COMMENT.sub("", line))
        out += [(n, "%s %s %s" % (m.group(1), m.group(2), m.group(1))) for m in SELF.finditer(code)]
    return out


def loosening_pragmas(text):
    """[(line number, line)] of the pragmas and optimize attributes in C++ text that loosen the float rules."""
    out = []
    for n, line in enumerate(text.splitlines(), 1):
        if "fplint: ok" in line:
            continue
        code = PRAGMA_OPERATOR.sub(lambda m: "#pragma " + m.group(1), LINE_COMMENT.sub("", line))
        if LOOSE_PRAGMA.search(code) or any(FAST_OPTION.search(m.group(1)) for m in OPTIMIZE.finditer(code)):
            out.append((n, line.strip()))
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


def patch_lines(text):
    """(patched file, patch line number, text) of the added and kept lines of a patch: what the patched file holds."""
    target = None
    for n, line in enumerate(text.splitlines(), 1):
        if line.startswith("diff --git "):
            target = line.rsplit(" b/", 1)[-1]
        elif target and not line.startswith(("+++", "---", "@@")) and line[:1] in ("+", " "):
            yield target, n, line[1:]


def patch_fast_math_flags(text):
    """[(patched file, patch line number, flag)]: the flags on the added and kept lines of a patch's CMake files."""
    return [(target, n, flag) for target, n, line in patch_lines(text) if target.endswith(("CMakeLists.txt", ".cmake"))
            for _n, flag in fast_math_flags(line)]


def patch_loosening_pragmas(text):
    """[(patched file, patch line number, line)]: the loosening pragmas on the added and kept lines of a patch's C/C++ files."""
    return [(target, n, found) for target, n, line in patch_lines(text) if target.endswith(CPP_EXT + (".c", ".cc"))
            for _n, found in loosening_pragmas(line)]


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
        text = p.read_text(encoding="utf-8", errors="replace")
        for n, expr in self_compares(text):
            add(p, n, "`%s` is constant under fast math: std::isnan for a computed value, a bool for \"was set\"" % expr)
        for n, line in loosening_pragmas(text):
            add(p, n, "`%s` loosens the float rules for the code after it" % line)
    for p in walk(native, ("CMakeLists.txt", ".cmake")):
        for n, flag in fast_math_flags(p.read_text(encoding="utf-8", errors="replace")):
            add(p, n, "fast-math flag %s: the game's builds keep strict float rules" % flag)
    for p in sorted((root / "tools" / "runtime_patch").glob("*.patch")):
        for target, n, flag in patch_fast_math_flags(p.read_text(encoding="utf-8", errors="replace")):
            add(p, n, "fast-math flag %s in %s: the game's builds keep strict float rules" % (flag, target))
        for target, n, line in patch_loosening_pragmas(p.read_text(encoding="utf-8", errors="replace")):
            add(p, n, "`%s` in %s loosens the float rules for the code after it" % (line, target))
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
