#!/usr/bin/env python3
# ABOUTME: Golden check of the native level patch (native/wotm_levelpatch.cpp) against tools/lvl.py: the same patches on the real
# ABOUTME: stage images must give the same image and arena bytes, the same counts and the same log lines. Needs the game disc.
"""Golden check of the native level patch against tools/lvl.py.

  python tools/levelpatch_golden.py [--disc DIR] [--exe PATH] [--keep DIR] [-v] [STAGE...]

For each stage (default: every disc/LVL/*.NGP) it makes a few patches from the stage's own objects (moves, turns, deletes,
copies of destructibles and pickups, "hp", "scale", "traffic", a bigger "grid", "walls": "off", and "clear": "scenery" on its
own), applies each with lvl.py (LevelPatch with the arena where the game puts it, lvl.ARENA) and with the native applier
(native/tests/build/levelpatch_apply, built by `sh tools/test_native.sh`); the "objects" and "props" patches also with the big-map
gate's arena and Interactives budget (lvl.ARENA_BIG, the 128 MB server copy's), as `objects_big` and `props_big`; and compares:
- the stage image and the arena, byte for byte (the first differing address is printed);
- the counts ("moved 3, copies 2, ...");
- the log lines (lvl.py's LevelPatch.log and the native Result::log).
Prints one line per patch and a total; exit 0 when everything matches. --keep DIR leaves each patch's files there; -v prints the
log lines of every patch. Reads the disc and writes nothing of the game; the temporary files go to a temporary folder.
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import lvl  # noqa: E402
import lvlprop  # noqa: E402


def _png_chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


def make_tiny_png(w=16, h=16):
    """Valid RGBA PNG built with stdlib only (no Pillow needed), for own-texture prop tests."""
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        for x in range(w):
            rows.extend(((x * 16) & 255, (y * 16) & 255, 200, 255))
    return b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", ihdr) + _png_chunk(b"IDAT", zlib.compress(bytes(rows))) + _png_chunk(b"IEND", b"")


def _build_glb(meshes, materials=None, png_bytes=None, empties=None):
    """Minimal valid binary glTF (.glb): meshes = [(name, pts, uvs, tris, mat_idx)], empties = [(name, pos)]."""
    blob, views, accs, ms, nodes = bytearray(), [], [], [], []
    images, textures = [], []
    if png_bytes is not None:
        views.append({"buffer": 0, "byteOffset": 0, "byteLength": len(png_bytes)})
        blob.extend(png_bytes)
        blob.extend(bytes((-len(blob)) % 4))
        images.append({"bufferView": 0, "mimeType": "image/png", "name": "own"})
        textures.append({"source": 0})
    for name, pts, uvs, tris, mat_idx in meshes:
        pdat = struct.pack("<%df" % (3 * len(pts)), *[c for p in pts for c in p])
        idat = struct.pack("<%dH" % len(tris), *tris)
        parts = [(pdat, 5126, len(pts), "VEC3", 34962,
                  ([min(p[i] for p in pts) for i in range(3)], [max(p[i] for p in pts) for i in range(3)]))]
        if uvs is not None:
            udat = struct.pack("<%df" % (2 * len(uvs)), *[c for u in uvs for c in u])
            parts.append((udat, 5126, len(uvs), "VEC2", 34962, None))
        parts.append((idat, 5123, len(tris), "SCALAR", 34963, None))
        first_acc = len(accs)
        for data, ctype, count, typ, target, mm in parts:
            views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(data), "target": target})
            blob.extend(data)
            blob.extend(bytes((-len(blob)) % 4))
            acc = {"bufferView": len(views) - 1, "componentType": ctype, "count": count, "type": typ}
            if mm:
                acc["min"], acc["max"] = mm
            accs.append(acc)
        attrs = {"POSITION": first_acc}
        if uvs is not None:
            attrs["TEXCOORD_0"] = first_acc + 1
            idx_acc = first_acc + 2
        else:
            idx_acc = first_acc + 1
        prim = {"attributes": attrs, "indices": idx_acc}
        if mat_idx is not None:
            prim["material"] = mat_idx
        ms.append({"primitives": [prim]})
        nodes.append({"mesh": len(ms) - 1, "name": name})
    for name, pos in empties or []:
        nodes.append({"name": name, "translation": list(pos)})
    doc = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": list(range(len(nodes)))}],
           "nodes": nodes, "meshes": ms, "accessors": accs, "bufferViews": views, "buffers": [{"byteLength": len(blob)}]}
    if materials:
        doc["materials"] = materials
    if images:
        doc["images"] = images
        doc["textures"] = textures
    js = json.dumps(doc).encode()
    js += b" " * ((-len(js)) % 4)
    return (struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(js) + 8 + len(blob)) + struct.pack("<I4s", len(js), b"JSON") + js
            + struct.pack("<I4s", len(blob), b"BIN\0") + bytes(blob))


def _box_mesh(cx, cy, cz, hx, hy, hz):
    """Blender-space (Y up) closed box: 8 vertices, 12 outward triangles, unit UVs."""
    pts = [(cx - hx, cy - hy, cz - hz), (cx + hx, cy - hy, cz - hz), (cx + hx, cy + hy, cz - hz), (cx - hx, cy + hy, cz - hz),
           (cx - hx, cy - hy, cz + hz), (cx + hx, cy - hy, cz + hz), (cx + hx, cy + hy, cz + hz), (cx - hx, cy + hy, cz + hz)]
    uvs = [(0.1, 0.1), (0.9, 0.1), (0.9, 0.9), (0.1, 0.9)] * 2
    tris = [0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4, 2, 3, 7, 2, 7, 6, 1, 2, 6, 1, 6, 5, 3, 0, 4, 3, 4, 7]
    return pts, uvs, tris


def build_stage_props(disc, st, mod_dir):
    """Builds a static stage-textured prop, a destructible own-texture+debris+smoke prop, and a sky prop for stage `st`."""
    objs = lvlprop.stage_objects(st)
    have = lvlprop.stage_tex_ids(disc, st.name)
    stage_tid = None
    for tid in sorted(have):
        if lvlprop.stage_ctx(st.img, tid, objs) is not None:
            stage_tid = tid
            break
    if stage_tid is None:
        return None
    glb_dir = os.path.join(mod_dir, "_glb")
    os.makedirs(glb_dir, exist_ok=True)
    pts, uvs, tris = _box_mesh(0.0, 1.0, 0.0, 1.0, 1.0, 1.0)
    # 1. Static stage-textured prop with coll_floor
    s_glb = os.path.join(glb_dir, "PROP_A.glb")
    with open(s_glb, "wb") as f:
        f.write(_build_glb([("vis", pts, uvs, tris, 0), ("coll_floor", pts, None, tris, None)],
                           materials=[{"name": "tex%d" % stage_tid}]))
    lvlprop.build(s_glb, os.path.join(mod_dir, "props", "PROP_A"), st.name, disc=disc, name="PROP_A", log=lambda _s: None)
    # 2. Destructible prop with own PNG texture, debris chunk, and smoke emitter in state 1
    p1, u1, t1 = _box_mesh(0.0, 0.4, 0.0, 0.9, 0.4, 0.9)
    pd, ud, td = _box_mesh(0.0, 1.2, 0.0, 0.3, 0.3, 0.3)
    d_glb = os.path.join(glb_dir, "PROP_D.glb")
    with open(d_glb, "wb") as f:
        f.write(_build_glb(
            [("vis", pts, uvs, tris, 0), ("state1_vis", p1, u1, t1, 0), ("state1_debris_a", pd, ud, td, 0)],
            materials=[{"name": "ownmat", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],
            png_bytes=make_tiny_png(16, 16),
            empties=[("state1_smoke", (0.0, 0.5, 0.0))]))
    lvlprop.build(d_glb, os.path.join(mod_dir, "props", "PROP_D"), st.name, disc=disc, name="PROP_D", strength=3, log=lambda _s: None)
    # 3. Sky prop (untextured vertex color)
    sky_glb = os.path.join(glb_dir, "SKY_A.glb")
    with open(sky_glb, "wb") as f:
        f.write(_build_glb([("vis", pts, uvs, tris, 0)], materials=[{"name": "tex%d" % stage_tid}]))
    lvlprop.build(sky_glb, os.path.join(mod_dir, "props", "SKY_A"), st.name, disc=disc, name="SKY_A", log=lambda _s: None)
    return {"texIds": sorted(have), "bins": [[c, sz] for c, sz in lvlprop.stage_tex_sizes(disc, st.name)]}


def pack_net(nodes):
    """Serializes lvl.net_from_points into PathNet guest RAM layout (u16 count + 0x30-byte nodes from +0x10)."""
    buf = bytearray(0x10 + 0x30 * 256)
    struct.pack_into("<H", buf, 0, len(nodes))
    for i, n in enumerate(nodes[:256]):
        o = 0x10 + 0x30 * i
        struct.pack_into("<4f", buf, o, float(n["pos"][0]), float(n["pos"][1]), float(n["pos"][2]), 1.0)
        buf[o + 0x10] = int(n["type"]) & 0xFF
        links = n["links"][:6]
        buf[o + 0x11] = len(links)
        for j, l in enumerate(links):
            struct.pack_into("<HBB", buf, o + 0x12 + 4 * j, int(l[0]) & 0xFFFF, int(l[1]) & 0xFF, int(l[2]) & 0xFF)
    return bytes(buf)


def unpack_net(raw):
    """Reads PathNet guest RAM bytes back into the lvl.py net list for exact comparison."""
    count = struct.unpack_from("<H", raw, 0)[0]
    out = []
    for i in range(min(count, 256)):
        o = 0x10 + 0x30 * i
        pos = list(struct.unpack_from("<3f", raw, o))
        ntype = raw[o + 0x10]
        nl = min(raw[o + 0x11], 6)
        links = [list(struct.unpack_from("<HBB", raw, o + 0x12 + 4 * j)) for j in range(nl)]
        out.append({"pos": pos, "type": ntype, "links": links})
    return out


def make_patches(st, nets, has_props=False):
    """{name: patch} built from the stage's objects, nets and props (deterministic order)."""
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
    # peds: replace segments + edit/add/delete groups
    pg = lvl.ped_groups(st)
    ped_groups_edits = []
    if pg and nets["ped"]:
        p0 = pg[0]
        ped_groups_edits.append({"handle": "0x%X" % p0["node"], "from": [round(x, 1) for x in p0["pos"]],
                                 "pos": [round(p0["pos"][0] + 15.0, 2), round(p0["pos"][1] - 10.0, 2), round(p0["pos"][2], 2)], "count": 25})
        if len(pg) > 1:
            p1 = pg[1]
            ped_groups_edits.append({"handle": "0x%X" % p1["node"], "from": [round(x, 1) for x in p1["pos"]], "delete": True})
        n0 = nets["ped"][0]["pos"]
        ped_groups_edits.append({"pos": [round(n0[0], 2), round(n0[1], 2), round(n0[2], 2)], "count": 15})
        ped_groups_edits.append({"pos": [0, 0, 0], "count": 300})
        out["peds"] = {"objects": [], "peds": {"groups": ped_groups_edits}}
    cx = round((g.min_x + g.max_x) * 0.5, 1) if g else 0.0
    cy = round((g.min_y + g.max_y) * 0.5, 1) if g else 0.0
    out["peds_segs"] = {"objects": [], "peds": {
        "segments": [{"a": [cx - 100, cy, 0], "b": [cx + 100, cy, 0], "width": 6},
                     {"a": [cx - 100, cy + 200, 0], "b": [cx + 100, cy + 200, 0]}],
        "groups": [{"pos": [cx - 10, cy, 0], "count": 18}]}}
    if has_props and g:
        prop_ents = [{"model": "PROP_A", "pos": [cx, cy, 0]},
                     {"model": "PROP_A", "pos": [cx + 120, cy + 60, 10], "heading": 35, "pitch": 10, "roll": -5},
                     {"model": "PROP_D", "pos": [cx - 120, cy - 60, 0]},
                     {"model": "PROP_D", "pos": [cx - 120, cy + 100, 0], "heading": 90}]
        # also replace sky dome and clouds when the stage has them
        lp_probe = lvl.LevelPatch(st, arena_at=lvl.ARENA)
        try:
            lp_probe.sky_plan(0)
            prop_ents.append({"model": "SKY_A", "sky": True})
        except lvl.PatchError:
            pass
        try:
            lp_probe.sky_clouds_plan(0)
            prop_ents.append({"model": "PROP_A", "sky": "clouds"})
        except lvl.PatchError:
            pass
        out["props"] = {"objects": [], "props": prop_ents}
    return out


def run_lvl(disc, name, patch, mod_dir=None, big=False):
    st = lvl.Stage(name, disc)
    before = bytes(st.img.d)
    pts = lvl.stage_points(disc, st.name)
    nets_in = {"fodder": lvl.net_from_points(pts.get("FOP", [])), "ped": lvl.net_from_points(pts.get("PED", []))}
    nets = {"fodder": json.loads(json.dumps(nets_in["fodder"])), "ped": json.loads(json.dumps(nets_in["ped"]))}
    arena_at = lvl.ARENA_BIG if big else lvl.ARENA
    lp = lvl.LevelPatch(st, arena_at=arena_at, big=big)
    try:
        lp.apply(patch)
    except lvl.PatchError as err:   # only a full arena gets here, as in the game
        lp.log.append("stopped halfway: %s" % err)
    if mod_dir and patch.get("props"):
        try:
            lp.apply_props(patch, mod_dir)
        except lvl.PatchError as err:
            lp.log.append("props: stopped halfway: %s" % err)
    if patch.get("peds"):
        try:
            lp.apply_peds(patch, nets)
        except lvl.PatchError as err:
            lp.log.append("pedestrians: stopped halfway: %s" % err)
    if lp.footprints:
        lp.log.extend(lvl.cut_nets(lp.footprints, nets))
    if patch.get("peds"):
        lp.log.extend(lp.ped_report(nets))
    lp.log_pickups(patch)   # the hook logs it after every section
    d = bytes(lp.img.d)
    image = d[:len(before)]
    arena = d[arena_at - lvl.B:]
    stats = ", ".join("%s %d" % kv for kv in sorted(lp.stats.items()))
    return before, nets_in, image, arena, nets, stats, lp.log


def run_native(exe, before, nets_in, patch, work, props_meta=None, big=False):
    img, js = os.path.join(work, "in.bin"), os.path.join(work, "patch.json")
    fop_in, ped_in = os.path.join(work, "fodder_in.bin"), os.path.join(work, "ped_in.bin")
    with open(img, "wb") as f:
        f.write(before)
    with open(js, "w", encoding="utf-8") as f:
        json.dump(patch, f)
    with open(fop_in, "wb") as f:
        f.write(pack_net(nets_in["fodder"]))
    with open(ped_in, "wb") as f:
        f.write(pack_net(nets_in["ped"] or lvl.DEFAULT_PED_NET))
    cmd = [exe, img, js, os.path.join(work, "native_"), "--fodder", fop_in, "--ped", ped_in]
    if props_meta is not None:
        meta_path = os.path.join(work, "props_meta.json")
        with open(meta_path, "w", encoding="utf-8") as f:
            json.dump(props_meta, f)
        cmd += ["--props-meta", meta_path]
    if big:
        cmd.append("--big")
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode:
        raise RuntimeError("levelpatch_apply failed: %s" % (res.stderr.strip() or res.returncode))
    read = lambda n: open(os.path.join(work, "native_" + n), "rb").read()   # noqa: E731
    lines = read("log.txt").decode("utf-8").splitlines()
    stats = lines[0][len("stats: "):] if lines and lines[0].startswith("stats: ") else "?"
    nets_out = {"fodder": unpack_net(read("fodder.bin")), "ped": unpack_net(read("ped.bin"))}
    return read("image.bin"), read("arena.bin"), nets_out, stats, lines[1:]


def norm_net(nodes):
    return [{"pos": [round(float(x), 3) for x in n["pos"]], "type": int(n["type"]), "links": [[int(a), int(b), int(c)] for a, b, c in n["links"]]}
            for n in nodes]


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
            st = lvl.Stage(name, a.disc)
            pts = lvl.stage_points(a.disc, st.name)
            nets_stage = {"fodder": lvl.net_from_points(pts.get("FOP", [])), "ped": lvl.net_from_points(pts.get("PED", []))}
        except Exception as err:   # a stage lvl.py cannot read (no grid): nothing to compare
            print("%-9s skipped: %s" % (name, err))
            continue
        mod_dir = os.path.join(a.keep, "%s_mod" % name) if a.keep else tempfile.mkdtemp(prefix="lpmod_")
        prop_info = None
        try:
            prop_info = build_stage_props(a.disc, st, mod_dir)
        except Exception:
            prop_info = None
        props_meta = dict(prop_info, stage=st.name, modDir=mod_dir) if prop_info else None
        patches = make_patches(st, nets_stage, has_props=prop_info is not None)
        # the copies, moves and props again with the big-map gate's arena (lvl.ARENA_BIG) and Interactives budget
        runs = [(pname, patch, False) for pname, patch in patches.items()]
        runs += [(pname + "_big", patches[pname], True) for pname in ("objects", "props") if pname in patches]
        for pname, patch, big in runs:
            total += 1
            work = os.path.join(a.keep, "%s_%s" % (name, pname)) if a.keep else tempfile.mkdtemp(prefix="lpgold_")
            os.makedirs(work, exist_ok=True)
            before, nets_in, l_img, l_arena, l_nets, l_stats, l_log = run_lvl(a.disc, name, patch, mod_dir if prop_info else None, big)
            n_img, n_arena, n_nets, n_stats, n_log = run_native(a.exe, before, nets_in, patch, work, props_meta, big)
            problems = []
            if (d := first_diff(l_img, n_img, lvl.B)):
                problems.append("image differs at " + d)
            if (d := first_diff(l_arena, n_arena, lvl.ARENA_BIG if big else lvl.ARENA)):
                problems.append("arena differs at " + d)
            if norm_net(l_nets["fodder"]) != norm_net(n_nets["fodder"]):
                problems.append("fodder net differs")
            exp_ped = l_nets["ped"] if (l_nets["ped"] or ("peds" in patch and "segments" in (patch.get("peds") or {}))) else lvl.DEFAULT_PED_NET
            if norm_net(exp_ped) != norm_net(n_nets["ped"]):
                problems.append("ped net differs")
            if l_stats != n_stats:
                problems.append("counts differ:\n      lvl.py: %s\n      native: %s" % (l_stats, n_stats))
            if l_log != n_log:
                only_l = [x for x in l_log if x not in n_log]
                only_n = [x for x in n_log if x not in l_log]
                diff = "".join("\n      lvl.py only: " + x for x in only_l) + "".join("\n      native only: " + x for x in only_n)
                problems.append("log differs:" + diff if diff else "log differs in order or in repeated lines")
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
