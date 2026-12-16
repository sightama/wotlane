#!/usr/bin/env python3
# ABOUTME: Lists the stock stage numbers whose level patch (mods/<mod>/levels/<STAGE>.json) asks for the big map ("bigMap": true), as
# ABOUTME: wotm_server --bigmap-stages takes them: only a game with 128 MB plays those (docs/investigacoes/2026-12-16/supermap-phase2-arena).
"""The stock stages a mods folder turns into big maps.

  python tools/bigmap_stages.py <mods folder>      # prints "1,4" (empty when none), for wotm_server --bigmap-stages

A stage is a big map when the level patch the game would apply to it says "bigMap": true at its top level. As in the game's mod
registry, the mods are taken in name order (case aside), a folder starting with "_" or "." is a disabled mod, and the last one
with the stage's patch decides; file names are compared
without case. A patch that is not valid JSON, or a custom stage's patch (not a stock file name), counts as none. The stock file
names come from native/wotm_mods.hpp (kLevelFiles), so this stays in step with the game.
"""
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
MODS_HPP = os.path.join(os.path.dirname(HERE), "native", "wotm_mods.hpp")


def stage_files():
    """The stock stage file names by stage number (kLevelFiles in native/wotm_mods.hpp)."""
    with open(MODS_HPP, encoding="utf-8") as f:
        text = f.read()
    m = re.search(r"kLevelFiles\[\d+\]\s*=\s*\{(.*?)\};", text, re.S)
    if not m:
        raise SystemExit("bigmap_stages: no kLevelFiles in %s" % MODS_HPP)
    return re.findall(r'"([^"]*)"', m.group(1))


def big_map_stages(mods):
    """The stock stage numbers, ascending, whose deciding level patch in `mods` has "bigMap": true."""
    by_name = {n.upper(): i for i, n in enumerate(stage_files()) if i > 0}
    decided = {}
    if not os.path.isdir(mods):
        return []
    for mod in sorted(os.listdir(mods), key=str.lower):
        if mod.startswith(("_", ".")):   # a disabled mod (native/wotm_mods.hpp): the game never applies its patches
            continue
        levels = next((os.path.join(mods, mod, d) for d in os.listdir(os.path.join(mods, mod))
                       if d.lower() == "levels" and os.path.isdir(os.path.join(mods, mod, d))), None) \
            if os.path.isdir(os.path.join(mods, mod)) else None
        if not levels:
            continue
        for f in sorted(os.listdir(levels), key=str.lower):
            stem, ext = os.path.splitext(f)
            if ext.lower() != ".json" or stem.upper() not in by_name:
                continue
            try:
                with open(os.path.join(levels, f), encoding="utf-8") as fh:
                    patch = json.load(fh)
                big = isinstance(patch, dict) and patch.get("bigMap") is True
            except (OSError, ValueError):
                big = False
            decided[by_name[stem.upper()]] = big
    return sorted(n for n, big in decided.items() if big)


def format_list(numbers):
    return ",".join(str(n) for n in numbers)


def main(argv):
    if len(argv) != 1 or argv[0] in ("-h", "--help"):
        print(__doc__.strip())
        return 0 if argv and argv[0] in ("-h", "--help") else 2
    if not os.path.isdir(argv[0]):
        print("bigmap_stages: %s is not a folder" % argv[0], file=sys.stderr)
        return 1
    print(format_list(big_map_stages(argv[0])))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
