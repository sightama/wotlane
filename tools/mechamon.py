#!/usr/bin/env python3
# ABOUTME: Builds the Mecha (the final boss's first form, pieces of the CAPITOL stage) as a Jelly-based monster's own files (MECHA.NGP,
# ABOUTME: .PTR, .TEX, .RTX) from the user's disc, for a custom monster with "kind": "mecha" (MODS.md, "Mecha").
"""Builds the Mecha (the final boss's first form, made of CAPITOL stage pieces) as a monster file on a Jelly base.

  python3 tools/mechamon.py <mods dir> [--iso <iso> | --disc <dir>]

writes the mod <mods dir>/Mecha/monsters/mecha/: monster.json and files/MECHA.NGP, .PTR, .TEX, .RTX. Give the folder the game reads
(<runtime>/discroot/mods, which tools/sync_mods.sh leaves alone) or your own; never the repo's mods/ (its files ship with the browser
build), which it refuses.

The template is MON/JELLY0 (type 0x1C0): everything of it stays (shadow, reticle, root 1's attachments, COLL_GRID) but the body.
Root 0 points at the Mecha's instance copied from LVL/CAPITOL.NGP (a contiguous range, no pointer out of it), and a new ANIM_MGR lists
the Mecha's instances in place of Jelly's. On the way (MODS.md, "Mecha"):
- ids: the main instance becomes 0x1C0; shield 0x27A7 -> 0x1D8 and laser 0x27A9 -> 0x1D9 (instances the port finds by id); every
  other node id in the range (0x27A6..0x27AA) becomes 0, so finalBoss.addEpNode never takes the pieces outside the stage.
- locators: 0x27AA (the laser's tip) -> 0x80B; a fingertip of each claw -> 0x802/0x803; another of the right one -> 0x808.
- animations renumbered to the ids the Monster asks for (ANIM_MAP).
- textures: CAPITOL.TEX's 7 packets (204 to 214) go to the end of JELLY0.TEX with ids after its own, and the palettes to the end of
  JELLY0.RTX; the range's texIds and TEX0 CBPs are rewritten.
- .PTR: JELLY0's lists, plus the range's positions (from CAPITOL.PTR) moved, plus the new ANIM_MGR's.
It reads your disc (--iso, default the ISO sh tools/setup_runtime.sh recorded; --disc for an extracted folder): nothing of the game
goes to the repo (the output is a modified game file: do not commit it).
"""
import json
import os
import struct
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ngp  # noqa: E402
import tex  # noqa: E402
from ngpparts import build_rtx, build_tex, pad16, read_ptr, source_from_args, subtree  # noqa: E402

B = ngp.LEVEL_BASE
LO, HI = 0x1232E80, 0x12A9A00          # the Mecha's range in CAPITOL.NGP
CI_MAIN, CI_SHIELD, CI_LASER, CI_SCROLL = 0x126A5C0, 0x123A290, 0x1237CA0, 0x1237730
ARM_L, ARM_R = 0x1235C40, 0x1237F60    # the arms' SKEL_BONEs (fingers with an ATTACHPT id 0 at the tip)
TYPE = 0x1C0
# the Mecha's animation id -> the Monster's (MonsterInit: m_anims[0..299])
ANIM_MAP = {
    2: 90,      # stop/wait -> idle
    0: 2,       # walk +y -> run (StateRun)
    3: 70,      # take a hit -> recoil (StateRecoil::transitionOK asks for 70)
    4: 160, 6: 161, 5: 162,   # get ready, fire, end of the laser -> the special (StateUltraTazer)
    9: 92,      # power up again -> taunt
    10: 120,    # power down -> death (without 120 the round never ends)
    1: 289, 65: 288, 11: 290, 12: 291, 194: 299, 195: 298,   # unused by the Monster (290/291: the turret, wotm_custom.inc)
}
TEX_IDS = (204, 205, 207, 209, 210, 211, 214)   # 214 is the 0x27A8 disc's (outside the monster, but inside the range)
# the mod's monster.json (MODS.md, "Mecha"): Togera's camera at 3.5x, Cerebulon's narrator
MONSTER_JSON = {"id": "mecha", "name": "MECHA", "base": "jelly", "costume": 0, "files": True, "kind": "mecha",
                "camera": {"from": "togera", "scale": 350}, "narrator": "cerebulon", "ai": True}
REPO_MODS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "mods")


def build(source, outdir, log=print):
    """Writes MECHA.* into `outdir`; `source(rel)` is the local path of a disc file ("LVL/CAPITOL.NGP")."""
    cap = ngp.Image.load(source("LVL/CAPITOL.NGP"))
    jel = ngp.Image.load(source("MON/JELLY0.NGP"))
    c0, c1, c2 = read_ptr(source("LVL/CAPITOL.PTR"))
    j0, j1, j2 = read_ptr(source("MON/JELLY0.PTR"))

    img = bytearray(jel.d)
    while len(img) & 0x7F:
        img.append(0)
    nb = B + len(img)                      # where the range starts in the new image
    img += cap.d[LO - B:HI - B]

    def new(a):                            # CAPITOL address -> address in the new image
        assert LO <= a < HI, hex(a)
        return a - LO + nb

    def put32(a, v):
        struct.pack_into("<I", img, a - B, v)

    def get32(a):
        return struct.unpack_from("<I", img, a - B)[0]

    # the range's pointers
    slots = sorted(B + x for x in c0 if LO <= B + x < HI)
    for s in slots:
        v = cap.u32(s)
        put32(new(s), (v & 0xF0000000) | new(v & 0x0FFFFFFF))
    texid_slots = sorted(B + x for x in c1 if LO <= B + x < HI)
    tex0_slots = sorted(B + x for x in c2 if LO <= B + x < HI)

    # the Mecha's nodes (from the main instance; the shield, the laser and the scroll are inside it)
    nodes = subtree(cap, CI_MAIN)

    def set_id(n, id1):
        w = get32(new(n))
        put32(new(n), (w & 0x3FFFF) | (id1 << 18))

    fingers = {}
    for arm in (ARM_L, ARM_R):
        fingers[arm] = [n for n in subtree(cap, arm) if cap.u32(n) & 63 == 40 and cap.u32(n) >> 18 == 0]
    loc = {fingers[ARM_L][0]: 0x803, fingers[ARM_R][0]: 0x802, fingers[ARM_R][1]: 0x808}
    renamed = []
    for n in nodes:
        op, id1 = cap.u32(n) & 63, cap.u32(n) >> 18
        if n == CI_MAIN:
            set_id(n, TYPE)
        elif n == CI_SHIELD:
            set_id(n, TYPE + 0x18)
        elif n == CI_LASER:
            set_id(n, TYPE + 0x19)
        elif op == 40 and id1 == 0x27AA:
            set_id(n, 0x80B)
        elif n in loc:
            set_id(n, loc[n])
        elif op == 40:
            continue                           # 0x804/0x805/0x816/0x817/0x809/0x80C/0x80E stay
        elif id1:
            set_id(n, 0)
            renamed.append((ngp.OPNAMES.get(op, op), hex(id1)))

    # the main instance's animations
    ch = cap.u32(CI_MAIN + 0x20)
    anims = []
    for k in range(cap.u16(ch)):
        a = cap.u32(ch + 0xC + 4 * k) & 0x0FFFFFFF
        old = cap.u32(a) >> 18
        nid = ANIM_MAP.get(old, old)
        set_id(a, nid)
        anims.append((old, nid, cap.f32(a + 8)))

    # textures
    jtex = tex.parse(tex.read_file(source("MON/JELLY0.TEX"))[0])
    top = max(p.texId for p in jtex["packets"])
    new_ids = {old: top + 1 + i for i, old in enumerate(TEX_IDS)}
    cbps = set()
    for s in tex0_slots:
        v = struct.unpack_from("<Q", cap.d, s - B)[0]
        cbps.add(tex.tex0_fields(v)["cbp"])
    rtx, cbp_map = build_rtx(source("MON/JELLY0.RTX"), source("LVL/CAPITOL.RTX"), cbps)
    for s in texid_slots:
        old = cap.u16(s)
        if old:
            struct.pack_into("<H", img, new(s) - B, new_ids[old])
    for s in tex0_slots:
        v = struct.unpack_from("<Q", cap.d, s - B)[0]
        cbp = (v >> 37) & 0x3FFF
        v = (v & ~(0x3FFF << 37)) | (cbp_map[cbp] << 37)
        struct.pack_into("<Q", img, new(s) - B, v)
    texf = build_tex(source("MON/JELLY0.TEX"), source("LVL/CAPITOL.TEX"), new_ids)

    # root 0 (GROUP 0x1C0) -> the Mecha's instance; a new ANIM_MGR at the end
    roots = jel.roots()
    r0, rmgr = roots[0], roots[3]
    assert jel.u32(rmgr) & 63 == 7 and jel.u32(r0) & 63 == 1
    struct.pack_into("<H", img, r0 + 8 - B, 1)
    put32(r0 + 0x20, new(CI_MAIN))
    keep = [jel.u32(rmgr + 8 + 4 * k) for k in range(jel.u32(rmgr + 4))]
    keep = [c for c in keep if jel.u32(c & 0x0FFFFFFF) >> 18 not in (0, TYPE)]   # root 1's 0x63 stays
    cis = [new(CI_MAIN)] + keep + [new(CI_SHIELD), new(CI_LASER), new(CI_SCROLL)]
    pad16(img)
    mgr = B + len(img)
    img += struct.pack("<II", jel.u32(rmgr), len(cis)) + struct.pack("<%dI" % len(cis), *cis)
    pad16(img)
    struct.pack_into("<I", img, 4 + 4 * 3, mgr)
    new_slots = [mgr + 8 + 4 * k for k in range(len(cis))]

    # .PTR
    l0 = j0 + [new(s) - B for s in slots] + [s - B for s in new_slots]
    l1 = j1 + [new(s) - B for s in texid_slots]
    l2 = j2 + [new(s) - B for s in tex0_slots]
    ptr = bytearray()
    for lst in (l0, l1, l2):
        ptr += struct.pack("<I", len(lst)) + struct.pack("<%dI" % len(lst), *lst)
    ptr += b"\0" * 16
    if len(ptr) > 0x30D40:
        raise ValueError(".PTR of %d bytes (the game takes up to 200000)" % len(ptr))

    os.makedirs(outdir, exist_ok=True)
    for ext, data in ((".NGP", img), (".PTR", ptr), (".TEX", texf), (".RTX", rtx)):
        with open(os.path.join(outdir, "MECHA" + ext), "wb") as f:
            f.write(data)
    log("MECHA.NGP %d bytes (the Mecha at %#x), .PTR %d (%d/%d/%d), .TEX %d, .RTX %d" % (
        len(img), nb, len(ptr), len(l0), len(l1), len(l2), len(texf), len(rtx)))
    log("textures: %s palettes: %s" % (dict(new_ids), cbp_map))
    log("animations (old -> new, frames): %s" % anims)
    log("ids cleared: %s" % renamed)
    log("finger locators: %s" % {hex(k): hex(v) for k, v in loc.items()})


def write_mod(mods, source, log=print):
    """Writes the Mecha mod into the mods folder `mods`; returns its monster folder."""
    mon = os.path.join(mods, "Mecha", "monsters", "mecha")
    build(source, os.path.join(mon, "files"), log)
    with open(os.path.join(mon, "monster.json"), "w") as f:
        json.dump(MONSTER_JSON, f, indent=2)
        f.write("\n")
    log("mod: %s" % mon)
    return mon


def main(argv):
    if not argv or argv[0].startswith("-"):
        print(__doc__)
        return 1
    mods = os.path.realpath(argv[0])
    repo = os.path.realpath(REPO_MODS)
    if mods == repo or mods.startswith(repo + os.sep):
        print("mechamon: %s is the repo's mods folder, whose files ship with the browser build; give the game's (<runtime>/discroot/mods)"
              % argv[0], file=sys.stderr)
        return 1
    with tempfile.TemporaryDirectory(prefix="mechamon_") as work:
        source, why = source_from_args(argv, work)
        if not source:
            print("mechamon:", why, file=sys.stderr)
            return 1
        write_mod(mods, source)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
