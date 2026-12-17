#!/usr/bin/env python3
# ABOUTME: Converts legacy map-creator stage.json maps (baseHash/edits) into upstream level patches (levels/<ID>.json),
# ABOUTME: upstream custom-stage descriptors (stages/<id>/stage.json), and .PUP power-up files.
"""Convert a legacy map-creator stage.json into upstream level patch format.

Usage:
  python3 tools/stagemap_to_levelpatch.py <stage.json or stages/<id> dir> --out-mod <mod dir> [options]

By default, converts into an upstream custom stage:
  <out-mod>/stages/<id>/stage.json   ({"id", "name", "base"})
  <out-mod>/levels/<ID>.json         (object moves, turns, deletes, copies)
  <out-mod>/stages/<id>/<ID>.PUP     (when powerup/addpowerup edits exist)
  <out-mod>/stages/<id>/photo.png    (copied if present next to input stage.json)

Pass --stock to emit a stock-stage override instead (<out-mod>/levels/<BASE>.json
and optional <out-mod>/PTS/<BASE>.PUP).
"""
import argparse
import json
import math
import os
import re
import shutil
import sys
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
REPO = TOOLS_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import lvl  # noqa: E402

PUP_FROM_TOL = 1.0
MAX_PUP_POINTS = 255
# Must match native/wotm_mods.hpp (kStageBases, narrator check; the reserved ids below are tested against it)
STAGE_ID_RE = re.compile(r"^[A-Z][A-Z0-9]{0,7}$")
NARRATOR_RE = re.compile(r"^[a-z0-9_-]{1,32}$")
STAGE_BASES = (
    "CENTRAL", "VEGAS", "CANYON2", "METRO", "UFO", "CAPITOL", "CANYON1", "MINISF", "TOKYODM",
)
# The ids the game refuses for a custom stage (scanStages' reservedCustomId; tools/test_stagemap_to_levelpatch.py compares these with
# the header): GameLevelNames (kLevelFiles), other game file names, and a monster file prefix followed by digits only (ROBOT, ROBOT57).
# The game also refuses an installed custom monster's id, which depends on the mods and is not checked here.
LEVEL_FILES = (
    "NULL", "CENTRAL", "VEGAS", "CANYON2", "METRO", "AIRPORT", "3-MILE", "SANFRAN", "ISLAND", "TOKYO", "UFO", "CAPITOL", "TRAINING",
    "CANYON1", "MINISF", "VOLCANO", "TOKYODM", "DYLAN", "DAVID", "LARS", "JENN", "YEON", "JACOB", "STEVE", "PIERRE", "DBALL", "BIGSHOT",
    "CRUSH",
)
RESERVED_FILE_NAMES = (
    "MONSTER", "SHELL", "SHELL2", "PRESHELL", "LOAD", "UI", "ARMY", "CRATER", "QUAKE", "MONSTERS", "OGRE", "SPIDER",
)
MONSTER_PREFIXES = (
    "MONKEY", "ROBOT", "LIZARD", "SHOGUN", "MANTIS", "ENERGY", "LAVA", "DRAGON", "ROCK", "ALIEN", "ASSBOSS", "JELLY", "FINAL",
)


def reserved_why(up: str):
    """Why the game refuses the custom stage id `up` (upper case), or None"""
    if up in LEVEL_FILES:
        return "a stock stage file name"
    if up in RESERVED_FILE_NAMES:
        return "a reserved game file name"
    for p in MONSTER_PREFIXES:
        if up.startswith(p) and up[len(p):].isdigit() or up == p:
            return "a monster file name"
    return None


def fnv1a_64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def norm_angle(deg: float) -> float:
    a = (deg + 180.0) % 360.0 - 180.0
    if a <= -180.0:
        a += 360.0
    return round(a, 4)


def clean_vec3(v) -> list:
    return [round(float(x), 4) for x in v]


def parse_offset(s: str) -> int:
    if not isinstance(s, str) or not s.lower().startswith("0x"):
        raise ValueError(f"invalid node offset {s!r}: expected '0x<hex>'")
    off = int(s, 16)
    if off < 0 or off >= (0x2000000 - lvl.B) or (off % 4) != 0:
        raise ValueError(f"node offset {s!r} out of range or unaligned")
    return off


def validate_stage_id(cand: str) -> str:
    up = cand.upper()
    if not STAGE_ID_RE.match(up):
        raise ValueError(f"invalid custom stage id {cand!r}: must be 1 to 8 letters and digits, starting with a letter")
    why = reserved_why(up)
    if why:
        raise ValueError(f"reserved custom stage id {up!r}: {why}, which the game refuses; pass --id or --stock")
    return up


def sanitize_stage_id(raw: str, explicit: bool = False) -> str:
    if explicit:
        return validate_stage_id(raw)
    cleaned = re.sub(r"[^A-Z0-9]", "", raw.upper())
    cleaned = re.sub(r"^[0-9]+", "", cleaned)[:8]
    if not cleaned:
        raise ValueError(f"cannot derive valid custom stage id from {raw!r} (needs a letter); pass --id")
    return validate_stage_id(cleaned)


def validate_narrator(raw: str) -> str:
    nl = raw.lower()
    if nl and not NARRATOR_RE.match(nl):
        raise ValueError(f"invalid narrator {raw!r}: may only use 1 to 32 letters, digits, _ and -")
    return nl


def load_legacy_stage(path: Path) -> tuple[dict, Path]:
    if path.is_dir():
        stage_dir = path
        json_path = path / "stage.json"
    else:
        json_path = path
        stage_dir = path.parent
    if not json_path.is_file():
        raise FileNotFoundError(f"missing legacy stage.json: {json_path}")
    data = json.loads(json_path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError(f"{json_path}: root must be a JSON object")
    if "edits" not in data or "baseHash" not in data:
        raise ValueError(f"{json_path}: not a legacy map-creator stage.json (needs 'baseHash' and 'edits')")
    if not isinstance(data.get("base"), str) or not data["base"]:
        raise ValueError(f"{json_path}: missing 'base' stage name")
    if not isinstance(data.get("name"), str) or not data["name"]:
        raise ValueError(f"{json_path}: missing 'name'")
    if not isinstance(data["edits"], list):
        raise ValueError(f"{json_path}: 'edits' must be a list")
    return data, stage_dir


def convert_stagemap(
    src_path,
    out_mod,
    disc=None,
    stage_id=None,
    stock=False,
    narrator=None,
    random_pool=False,
    ignore_hash=False,
):
    src = Path(src_path)
    out_mod = Path(out_mod)
    disc_path = Path(disc) if disc else (REPO / "disc")
    data, stage_dir = load_legacy_stage(src)

    base = data["base"].upper()
    name = data["name"]
    st = lvl.Stage(base, str(disc_path))
    warnings = []

    expected_hash = f"{fnv1a_64(bytes(st.img.d)):016x}"
    got_hash = str(data["baseHash"]).lower()
    if got_hash != expected_hash:
        msg = f"baseHash mismatch for {base}: stage.json has {got_hash}, disc NGP has {expected_hash}"
        if ignore_hash:
            warnings.append(msg)
        else:
            raise ValueError(msg)

    # Separate legacy edits into piece edits, copies, powerup moves, and powerup additions.
    piece_edits = {}   # offset -> dict
    copies_by_off = {}  # offset -> list of {"at": [...], "turn": float}
    order = []          # offsets in first-seen order
    pup_moves = []
    pup_adds = []

    def remember(off: int):
        if off not in piece_edits and off not in copies_by_off:
            order.append(off)

    for idx, e in enumerate(data["edits"]):
        if not isinstance(e, dict):
            raise ValueError(f"edit {idx + 1}: expected object")
        if "copy" in e:
            off = parse_offset(e["copy"])
            remember(off)
            copies_by_off.setdefault(off, []).append({
                "at": [float(x) for x in e["at"]],
                "turn": float(e.get("turn", 0.0)),
            })
        elif "addpowerup" in e:
            pup_adds.append({
                "index": int(e["addpowerup"]),
                "from": [float(x) for x in e["from"]],
                "at": [float(x) for x in e["at"]],
            })
        elif "powerup" in e:
            pup_moves.append({
                "index": int(e["powerup"]),
                "from": [float(x) for x in e["from"]],
                "at": [float(x) for x in e["at"]],
            })
        elif "node" in e:
            off = parse_offset(e["node"])
            remember(off)
            piece_edits[off] = {
                "remove": bool(e.get("remove", False)),
                "move": [float(x) for x in e["move"]] if "move" in e else None,
                "turn": float(e.get("turn", 0.0)) if "turn" in e else None,
            }
        else:
            raise ValueError(f"edit {idx + 1}: unrecognized edit keys {sorted(e.keys())}")

    objects = []
    total_copies = 0
    total_deletes = 0
    for off in order:
        handle = lvl.B + off
        if handle not in st.root_of:
            warnings.append(f"0x{off:x} (handle 0x{handle:x}): not in stage tree, skipped")
            continue
        op = st.op(handle)
        pe = piece_edits.get(off)
        cps = copies_by_off.get(off, [])
        if op not in (3, 4) and not (op == 39 and pe and pe["remove"] and not cps):
            warnings.append(f"0x{off:x} (handle 0x{handle:x}): op {op} is not TRANSLATE/ROTATE, skipped")
            continue
        W = lvl.chain_matrix(st.img, st.chain(handle))
        from_pos = [float(W[3][0]), float(W[3][1]), float(W[3][2])]
        disc_heading = math.degrees(math.atan2(W[0][1], W[0][0]))

        entry = {
            "handle": f"0x{handle:x}",
            "from": clean_vec3(from_pos),
        }
        if pe:
            if pe["remove"]:
                entry["delete"] = True
                total_deletes += 1
            else:
                if pe["move"] is not None:
                    entry["pos"] = clean_vec3(pe["move"])
                if pe["turn"] is not None and abs(pe["turn"]) > 1e-6:
                    entry["heading"] = norm_angle(disc_heading + pe["turn"])
        if cps:
            out_copies = []
            for c in cps:
                cp = {"pos": clean_vec3(c["at"])}
                if abs(c["turn"]) > 1e-6:
                    cp["heading"] = norm_angle(disc_heading + c["turn"])
                out_copies.append(cp)
            entry["copies"] = out_copies
            total_copies += len(out_copies)
        objects.append(entry)

    # Power-up edits: apply additions (from stock points) first, then moves on stock points, matching wotm_stagemap.cpp.
    pup_bytes = None
    applied_pup_adds = 0
    applied_pup_moves = 0
    if pup_adds or pup_moves:
        pup_src = disc_path / "PTS" / f"{base}.PUP"
        if not pup_src.is_file():
            raise FileNotFoundError(f"power-up edits present, but missing disc file: {pup_src}")
        pts = lvl.read_pup(str(pup_src))
        stock_count = len(pts)

        def near3(a, b):
            return all(abs(float(a[i]) - float(b[i])) <= PUP_FROM_TOL for i in range(3))

        for add in pup_adds:
            i = add["index"]
            if i < 0 or i >= stock_count:
                warnings.append(f"addpowerup {i}: out of range (stock has {stock_count}), skipped")
                continue
            if len(pts) >= MAX_PUP_POINTS:
                warnings.append(f"addpowerup {i}: .PUP cap ({MAX_PUP_POINTS}) reached, skipped")
                continue
            if not near3(pts[i]["pos"], add["from"]):
                warnings.append(f"addpowerup {i}: disc point at {pts[i]['pos']} does not match from {add['from']}, skipped")
                continue
            clone = dict(pts[i])
            clone["pos"] = [float(x) for x in add["at"]]
            pts.append(clone)
            applied_pup_adds += 1

        for mv in pup_moves:
            i = mv["index"]
            if i < 0 or i >= stock_count:
                warnings.append(f"powerup {i}: out of range (stock has {stock_count}), skipped")
                continue
            if not near3(pts[i]["pos"], mv["from"]):
                warnings.append(f"powerup {i}: disc point at {pts[i]['pos']} does not match from {mv['from']}, skipped")
                continue
            pts[i]["pos"] = [float(x) for x in mv["at"]]
            applied_pup_moves += 1

        pup_bytes = lvl.build_pup(pts)

    patch_doc = {
        "stage": base if stock else None,
        "objects": objects,
    }
    stage_json_out = None
    pup_out = None

    if stock:
        target_id = base
        patch_doc["stage"] = base
        patch_out = out_mod / "levels" / f"{base}.json"
        if pup_bytes is not None:
            pup_out = out_mod / "PTS" / f"{base}.PUP"
    else:
        if base not in STAGE_BASES:
            raise ValueError(
                f"stage base {base!r} is scripted and cannot be a custom stage base "
                f"(supported: {', '.join(STAGE_BASES)}); pass --stock to emit levels/{base}.json instead"
            )
        raw_id = stage_id if stage_id is not None else (stage_dir.name if stage_dir.name else name)
        target_id = sanitize_stage_id(raw_id, explicit=(stage_id is not None))
        patch_doc["stage"] = target_id
        patch_out = out_mod / "levels" / f"{target_id}.json"
        stage_folder = out_mod / "stages" / target_id.lower()
        stage_folder.mkdir(parents=True, exist_ok=True)
        stage_desc = {"id": target_id, "name": name, "base": base, "random": bool(random_pool)}
        if narrator is not None:
            nl = validate_narrator(narrator)
            if nl:
                stage_desc["narrator"] = nl
        stage_json_out = stage_folder / "stage.json"
        stage_json_out.write_text(json.dumps(stage_desc, indent=2) + "\n", encoding="utf-8")
        if pup_bytes is not None:
            pup_out = stage_folder / f"{target_id}.PUP"
        photo = stage_dir / "photo.png"
        if photo.is_file():
            shutil.copyfile(photo, stage_folder / "photo.png")

    patch_out.parent.mkdir(parents=True, exist_ok=True)
    patch_out.write_text(json.dumps(patch_doc, indent=2) + "\n", encoding="utf-8")
    if pup_bytes is not None and pup_out is not None:
        pup_out.parent.mkdir(parents=True, exist_ok=True)
        pup_out.write_bytes(pup_bytes)

    return {
        "stage_id": target_id,
        "base": base,
        "patch_path": patch_out,
        "stage_json_path": stage_json_out,
        "pup_path": pup_out,
        "entries": len(objects),
        "copies": total_copies,
        "deletes": total_deletes,
        "powerup_moves": applied_pup_moves,
        "powerup_adds": applied_pup_adds,
        "warnings": warnings,
    }


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("source", help="Legacy stage.json file or its stage directory")
    ap.add_argument("--out-mod", required=True, help="Destination mod folder (e.g. mods/MyMod)")
    ap.add_argument("--disc", default=None, help="Path to extracted disc folder (default: <repo>/disc)")
    ap.add_argument("--id", dest="stage_id", default=None, help="Custom stage ID (1..8 letters and digits, starting with a letter)")
    ap.add_argument("--stock", action="store_true", help="Emit a stock-stage patch (levels/<BASE>.json) instead of a custom stage")
    ap.add_argument("--narrator", default=None, help="Optional narrator/<name>.mp3 stem for custom stage.json (letters, digits, _, -)")
    ap.add_argument("--random", dest="random_pool", action="store_true", help="Set random: true in custom stage.json (default: false)")
    ap.add_argument("--ignore-hash", action="store_true", help="Warn instead of failing if baseHash differs from disc NGP")
    a = ap.parse_args(argv)

    res = convert_stagemap(
        a.source,
        a.out_mod,
        disc=a.disc,
        stage_id=a.stage_id,
        stock=a.stock,
        narrator=a.narrator,
        random_pool=a.random_pool,
        ignore_hash=a.ignore_hash,
    )
    for w in res["warnings"]:
        print(f"warning: {w}", file=sys.stderr)
    print(
        f"converted {res['stage_id']} (base {res['base']}): "
        f"{res['entries']} object entries ({res['copies']} copies, {res['deletes']} deletes), "
        f"{res['powerup_moves']} powerup moves, {res['powerup_adds']} powerup adds -> {res['patch_path']}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
