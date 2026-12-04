#!/usr/bin/env python3
"""Finds host code in native/ that writes guest RAM without marking the pages it writes.

The rollback snapshot copies only the 4 KB pages written since a save (native/wotm_rollback.hpp, State::addPaged). The recompiled
code's stores mark their pages in the runtime; host code in native/ must write guest RAM through native/wotm_guestmem.hpp
(wotm::guestmem::copy, move, fill, put) or the runtime's WRITE*/FAST_WRITE* macros, which mark too. A write that marks nothing is a
rollback desync that only shows when a rollback restores that page.

This lint flags the raw forms: memcpy/memset/memmove into `rdram + ...` (or `ram`, `rd`), stores through `rdram[...]`, non-const
pointer casts of `rdram + ...` and mutable pointers set to `rdram + ...`. A line that writes guest RAM another way on purpose (and
marks it some other way, or runs where no snapshot exists) carries a `// guest-write: <why>` comment.

  python tools/guest_write_lint.py              # lists the unmarked writes (file:line: text); exits 1 if any
  python tools/guest_write_lint.py --self-test  # checks the patterns against known lines; exits 1 on a failure
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "native")
SKIP_DIRS = {"build", "tests"}
SKIP_FILES = {"wotm_guestmem.hpp"}
EXT = (".hpp", ".h", ".cpp", ".inc")
RAM = r"(?:rdram|ram|rd)"
PATTERNS = [
    re.compile(r"\bmem(?:cpy|set|move)\(\s*\(?\s*" + RAM + r"\s*\+"),
    re.compile(r"\b" + RAM + r"\[[^\]]+\]\s*(?:=|\+=|-=|\|=|&=|\^=)(?!=)"),
    re.compile(r"reinterpret_cast<(?!\s*const)[^>]*\*\s*>\(\s*" + RAM + r"\s*\+"),
    re.compile(r"^\s*(?:auto|u?int(?:8|16|32|64)_t|char|float|void)\s*\*\s*\w+\s*=\s*\(?\s*" + RAM + r"\s*\+"),
]
ALLOW = "// guest-write:"


def unmarked(line):
    return ALLOW not in line and any(p.search(line) for p in PATTERNS)


def scan():
    hits = []
    for dirpath, dirs, files in os.walk(SRC):
        dirs[:] = [d for d in dirs if d not in SKIP_DIRS]
        for f in sorted(files):
            if not f.endswith(EXT) or f in SKIP_FILES:
                continue
            path = os.path.join(dirpath, f)
            with open(path, encoding="utf-8", errors="replace") as fh:
                for n, line in enumerate(fh, 1):
                    if unmarked(line):
                        hits.append((os.path.relpath(path, ROOT), n, line.strip()))
    return hits


SELF_TEST = [
    ("std::memcpy(rdram + a, &v, 4);", True),
    ("std::memset(rdram + sm::kReserve, 0, sm::kReserveSize);", True),
    ("std::memmove(ram + to, ram + from, e);", True),
    ("rdram[cs + 0xC] = 0;", True),
    ("rdram[f.dirty + c / 8u] |= uint8_t(1u << (c & 7u));", True),
    ("char *e = reinterpret_cast<char *>(rdram + ((names + type * 12) & 0x01FFFFFFu));", True),
    ("uint8_t *d = rdram + data;", True),
    ("std::memcpy(&v, rdram + a, 4);", False),
    ("const uint8_t *p = rdram + a;", False),
    ("auto *p = reinterpret_cast<const float *>(rdram + a);", False),
    ("if (rdram[a] == 0)", False),
    ("wotm::guestmem::copy(rdram, a, &v, 4);", False),
    ("std::memset(rdram + offset, 0, bytes);   // guest-write: a RAM dump being loaded", False),
]


def self_test():
    bad = [(text, want) for text, want in SELF_TEST if unmarked(text) != want]
    for text, want in bad:
        print(f"self-test: {'missed' if want else 'false hit'}: {text}")
    return 1 if bad else 0


def main():
    if "--self-test" in sys.argv[1:]:
        return self_test()
    if any(a in ("-h", "--help") for a in sys.argv[1:]):
        print(__doc__)
        return 0
    hits = scan()
    for path, n, text in hits:
        print(f"{path}:{n}: {text}")
    if hits:
        print(f"\n{len(hits)} unmarked guest RAM write(s): use wotm::guestmem (native/wotm_guestmem.hpp) or WRITE*/FAST_WRITE*",
              file=sys.stderr)
    return 1 if hits else 0


if __name__ == "__main__":
    sys.exit(main())
