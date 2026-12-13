#!/usr/bin/env python3
# ABOUTME: Golden check of the native level patch (native/wotm_levelpatch.cpp) against tools/lvl.py: the same patches on the real
# ABOUTME: stage images must give the same image and arena bytes, the same counts and the same log lines. Needs the game disc.
"""Golden check of the native level patch against tools/lvl.py.

  python tools/levelpatch_golden.py [--disc DIR] [--exe PATH] [--keep DIR] [-v] [STAGE...]

For each stage (default: every disc/LVL/*.NGP) it makes a few patches from the stage's own objects (moves, turns, deletes,
copies of destructibles and pickups, "hp", "scale", "traffic", a bigger "grid", "walls": "off", and "clear": "scenery" on its
own), applies each with lvl.py (LevelPatch with the arena where the game puts it, lvl.ARENA) and with the native applier
(native/tests/build/levelpatch_apply, built by `sh tools/test_native.sh`), and compares:
- the stage image and the arena, byte for byte (the first differing address is printed);
- the counts ("moved 3, copies 2, ...");
- the log lines (lvl.py's LevelPatch.log and the native Result::log).
Prints one line per patch and a total; exit 0 when everything matches. --keep DIR leaves each patch's files there; -v prints the
log lines of every patch. Reads the disc and writes nothing of the game; the temporary files go to a temporary folder.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import lvl  # noqa: E402


def make_patches(st):
    """{name: patch} built from the stage's objects; the same objects every run (they are taken in the listing's order)."""
    objs = [o for o in st.objects() if o["handle"] and not o["handle_shared"] and not o["nested"] and o["parents"] == 1]
    destr = [o for o in objs if o["kind"] == "destr"]
    pickups = [o for o in objs if o["kind"] == "pickup"]
    cars = [o for o in pickups if o.get("traffic") is not None]

    def entry(o, **kw):
        return dict({"handle": "0x%X" % o["handle"], "from": [round(x, 1) for x in o["pos"]]}, **kw)

    def shifted(o, dx, dy):
        return [round(o["pos"][0] + dx, 2), round(o["pos"][1] + dy, 2), round(o["pos"][2], 2)]

    edits = []
    for i, o in enumerate(destr[:3]):
        edits.append(entry(o, pos=shifted(o, 37.5, -22.25), heading=round(o["heading"] + 30 * (i + 1), 2)))
    for o in destr[3:5]:
        edits.append(entry(o, delete=True))
    for o in destr[5:6]:
        edits.append(entry(o, hp=444, copies=[{"pos": shifted(o, 120, 40), "heading": 15.5},
                                              {"pos": shifted(o, -90, 75), "heading": -100, "hp": 12}]))
    scalable = [o for o in destr[6:] if not o["scale_no"]]
    for o in scalable[:1]:
        edits.append(entry(o, scale=1.5, copies=[{"pos": shifted(o, 60, 60), "scale": 0.75}]))
    for o in pickups[:1]:
        edits.append(entry(o, copies=[{"pos": shifted(o, 25, 25), "heading": 45}]))
    for o in cars[:1]:
        edits.append(entry(o, traffic=not o["traffic"]))
    g = st.grid
    out = {"objects": {"objects": edits}}
    if g:
        out["grid+walls"] = {"grid": {"min": [g.min_x - 400, g.min_y - 400], "max": [g.max_x + 400, g.max_y + 400]}, "walls": "off",
                             "objects": edits[:2]}
    out["clear"] = {"clear": "scenery", "objects": []}
    return out


def run_lvl(disc, name, patch):
    st = lvl.Stage(name, disc)
    before = bytes(st.img.d)
    lp = lvl.LevelPatch(st, arena_at=lvl.ARENA)
    try:
        lp.apply(patch)
    except lvl.PatchError as err:   # only a full arena gets here, as in the game
        lp.log.append("stopped halfway: %s" % err)
    d = bytes(lp.img.d)
    image = d[:len(before)]
    arena = d[lvl.ARENA - lvl.B:]
    stats = ", ".join("%s %d" % kv for kv in sorted(lp.stats.items()))
    return before, image, arena, stats, lp.log


def run_native(exe, before, patch, work):
    img, js = os.path.join(work, "in.bin"), os.path.join(work, "patch.json")
    with open(img, "wb") as f:
        f.write(before)
    with open(js, "w", encoding="utf-8") as f:
        json.dump(patch, f)
    res = subprocess.run([exe, img, js, os.path.join(work, "native_")], capture_output=True, text=True)
    if res.returncode:
        raise RuntimeError("levelpatch_apply failed: %s" % (res.stderr.strip() or res.returncode))
    read = lambda n: open(os.path.join(work, "native_" + n), "rb").read()   # noqa: E731
    lines = read("log.txt").decode("utf-8").splitlines()
    stats = lines[0][len("stats: "):] if lines and lines[0].startswith("stats: ") else "?"
    return read("image.bin"), read("arena.bin"), stats, lines[1:]


def first_diff(a, b, base):
    for i in range(min(len(a), len(b))):
        if a[i] != b[i]:
            return "0x%07X (lvl.py %02x, native %02x)" % (base + i, a[i], b[i])
    return "sizes differ: lvl.py %d bytes, native %d" % (len(a), len(b)) if len(a) != len(b) else None


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("stages", nargs="*")
    ap.add_argument("--disc", default=os.path.join(REPO, "disc"))
    ap.add_argument("--exe", default=os.path.join(REPO, "native", "tests", "build", "levelpatch_apply"))
    ap.add_argument("--keep", help="leave each patch's files in this folder")
    ap.add_argument("-v", action="store_true", help="print every patch's log lines")
    a = ap.parse_args(argv)
    if not os.path.isfile(os.path.join(a.disc, "LVL", "CENTRAL.NGP")):
        sys.exit("no stages in %s/LVL: pass --disc DIR (the extracted disc)" % a.disc)
    if not os.path.isfile(a.exe):
        sys.exit("%s missing: build it with sh tools/test_native.sh" % a.exe)
    names = a.stages or sorted(f[:-4] for f in os.listdir(os.path.join(a.disc, "LVL")) if f.upper().endswith(".NGP"))
    bad = total = 0
    for name in names:
        try:
            patches = make_patches(lvl.Stage(name, a.disc))
        except Exception as err:   # a stage lvl.py cannot read (no grid): nothing to compare
            print("%-9s skipped: %s" % (name, err))
            continue
        for pname, patch in patches.items():
            total += 1
            work = os.path.join(a.keep, "%s_%s" % (name, pname)) if a.keep else tempfile.mkdtemp(prefix="lpgold_")
            os.makedirs(work, exist_ok=True)
            before, l_img, l_arena, l_stats, l_log = run_lvl(a.disc, name, patch)
            n_img, n_arena, n_stats, n_log = run_native(a.exe, before, patch, work)
            problems = []
            if (d := first_diff(l_img, n_img, lvl.B)):
                problems.append("image differs at " + d)
            if (d := first_diff(l_arena, n_arena, lvl.ARENA)):
                problems.append("arena differs at " + d)
            if l_stats != n_stats:
                problems.append("counts differ:\n      lvl.py: %s\n      native: %s" % (l_stats, n_stats))
            if l_log != n_log:
                only_l = [x for x in l_log if x not in n_log]
                only_n = [x for x in n_log if x not in l_log]
                problems.append("log differs:%s%s" % ("".join("\n      lvl.py only: " + x for x in only_l),
                                                       "".join("\n      native only: " + x for x in only_n)) or
                                "log differs in order")
            bad += bool(problems)
            print("%-9s %-11s %s (%s; arena %d bytes)" % (name, pname, "DIFFERS" if problems else "same", l_stats or "nothing changed",
                                                         len(l_arena)))
            for p in problems:
                print("    " + p)
            if a.v:
                for x in l_log:
                    print("      | " + x)
    print("%d of %d patches the same in lvl.py and native" % (total - bad, total))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
