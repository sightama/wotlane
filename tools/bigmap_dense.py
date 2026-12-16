#!/usr/bin/env python3
# ABOUTME: Writes a dense big-map level patch from a stage's own objects: copies of its buildings and cars on free ground, until the
# ABOUTME: Interactives pass the 64 MB table (1024), so only the 128 MB big-map gate can load it. Needs the user's disc.
"""A stage made dense with copies of its own buildings and cars, as a big map.

  python tools/bigmap_dense.py [--disc DIR] [--stage CENTRAL] [--target 1050] [--driving 40] [--out FILE]
                               [--buildings 20] [--step 40] [--margin 24] [--car-step 30] [--lane-gap 35] [--drive-gap 50]

The patch holds only handles and coordinates ("copies", docs/passos/MODS.md "Level patches") and "bigMap": true. Three phases:
1. Buildings: the stage's destructibles standing on the ground (the bottom of their collision within 10 units of z 0, not nested)
   take turns on a lattice of --step units across the area the stage's objects span. A copy goes where its collision box, grown by
   --margin, meets no collision box of the stage (objects, walls, scenery; the ground plane and the sky ceiling, boxes over a
   quarter of the grid, do not count) nor an earlier copy's, and no lane of the traffic net passes within --lane-gap of it (the
   streets stay open). Each keeps its template's heading and height.
2. Driving cars: --driving copies of the stage's car pickups with "traffic": true, along the links of its traffic net (PTS/<STAGE>.FOP),
   --drive-gap units apart, headed down their lane, clear of every collision path.
A car is a square of 2 * 30 units; it is tested against each collision path's XY convex hull, grown by the margin (a box would close
the streets beside a rotated building), and against the building copies' boxes.
3. Parked cars: copies of the car pickups with "traffic": false on a lattice of --car-step units, at least --lane-gap units from
   every lane and clear of every collision path, until the Interactives (lvl.LevelPatch.interactives: slots at load, debris pickups
   at most, the spare) reach --target.
Every copy keeps 61 units (SPAWN_GAP, what the stage's own cars keep) from the respawn points (PTS/<STAGE>.SPT), and --driving is at
most 100 (MAX_DRIVING: what was run at 16 monsters, about half the global memory stack's big-map pool).
The target must pass 1024 (a 64 MB game's table) and stay within 2048 (the big-map gate's). The result is checked by applying it with
lvl.py on the big arena: every copy placed, the counts, the collision. Prints the counts; exit 1 when the target is not reached or the
check fails. Deterministic: the same disc and options give the same file.
"""
import argparse
import json
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import lvl  # noqa: E402

GROUND_Z = 10.0
CAR_HALF = 30.0   # half the side of the square a car is kept in (the car pickups have no static collision of their own)
SPAWN_GAP = 61.0  # the least distance from a respawn point (PTS/<STAGE>.SPT) to a copy: CENTRAL's own cars keep 61 or more
# Extra driving cars the patch may ask for. A fight's setup takes 0x100 bytes of the global memory stack per traffic car; the retail
# 512 KB ran out at 45 extra in a 16-monster fight, and a big map now gives the stack 1 MB (wotm_bigmap.hpp memStackPool): at 100
# extra and 16 monsters it holds about 526 KB, about 498 KB free (room for some 1900 more). 100 is more than CENTRAL's traffic net
# takes (94 at --drive-gap 50) and was run at 16 monsters (docs/investigacoes/2026-12-16/bigmap-trial-stage/README.md)
MAX_DRIVING = 100


def box_of(st, paths):
    """The XY box (x0, y0, x1, y1) of these collision paths' corners, or None."""
    pts = [q for p in paths for q in (st.path_corners(p) or ())]
    if not pts:
        return None
    return (min(q[0] for q in pts), min(q[1] for q in pts), max(q[0] for q in pts), max(q[1] for q in pts))


def clear_of(points, pos, gap):
    """Whether pos (XY) is at least `gap` from every point."""
    return all(math.dist(pos, q) >= gap for q in points)


def box_clear_of(points, b, gap):
    """Whether the box (x0, y0, x1, y1) is at least `gap` from every point."""
    return all(math.hypot(max(b[0] - q[0], 0, q[0] - b[2]), max(b[1] - q[1], 0, q[1] - b[3])) >= gap for q in points)


def meets(a, b, margin):
    return a[0] - margin < b[2] and b[0] - margin < a[2] and a[1] - margin < b[3] and b[1] - margin < a[3]


def seg_dist(p, a, b):
    """Distance from point p to the segment a-b (XY)."""
    dx, dy = b[0] - a[0], b[1] - a[1]
    n = dx * dx + dy * dy
    t = 0.0 if n == 0 else max(0.0, min(1.0, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / n))
    return math.hypot(p[0] - a[0] - t * dx, p[1] - a[1] - t * dy)


def lanes(disc, stage):
    """The traffic net's links as XY segments, each once."""
    pts = lvl.stage_points(disc, stage).get("FOP", [])
    out, seen = [], set()
    for p in pts:
        for k in p["links"][:p["nlinks"]]:
            if 0 <= k < len(pts) and k != p["i"] and (min(p["i"], k), max(p["i"], k)) not in seen:
                seen.add((min(p["i"], k), max(p["i"], k)))
                out.append((p["pos"][:2], pts[k]["pos"][:2]))
    return out


def plan(st, disc, o):
    """(the patch, the Interactives it reaches, {phase: copies}) for the options `o`."""
    objs = st.objects()
    through = st.paths_through()
    allp = {p.addr: p for ps in through.values() for p in ps}
    g = st.grid
    gx0, gy0, gx1, gy1 = g.min_x, g.min_y, g.max_x, g.max_y
    taken = []   # (XY box, convex hull or None): the stage's collision paths, then the building copies (their box alone)
    for p in allp.values():
        b = box_of(st, [p])
        if b and (b[2] - b[0]) * (b[3] - b[1]) <= (gx1 - gx0) * (gy1 - gy0) / 4:
            h = lvl.hull2d([q[:2] for q in st.path_corners(p)])
            taken.append((b, h if len(h) >= 3 else None))
    lp = lvl.LevelPatch(st, big=True)
    w = lp.weights([x["handle"] for x in objs if x["handle"]])
    load, deb, spare = lp.interactives()
    total = load + deb + spare
    entries = {}   # template handle -> its entry

    def add(t, pos, heading, cost, traffic=None):
        e = entries.setdefault(t["handle"], {"handle": "0x%X" % t["handle"], "from": [round(c, 1) for c in t["pos"]], "copies": []})
        c = {"pos": [round(pos[0], 2), round(pos[1], 2), round(t["pos"][2], 2)], "heading": round(heading, 2)}
        if traffic is not None:
            c["traffic"] = traffic
        e["copies"].append(c)
        return total + cost

    def inside(b):
        return b[0] >= gx0 and b[1] >= gy0 and b[2] <= gx1 and b[3] <= gy1

    spawns = [q["pos"][:2] for q in lvl.stage_points(disc, st.name).get("SPT", [])]
    xs = [x["pos"][0] for x in objs]
    ys = [x["pos"][1] for x in objs]
    counts = {"buildings": 0, "driving": 0, "parked": 0}

    net = lanes(disc, st.name)

    def off_lanes(b, gap):
        poly = [(b[0], b[1]), (b[2], b[1]), (b[2], b[3]), (b[0], b[3])]
        return not any(lvl.seg_in_poly(a, c, poly, gap) for a, c in net)

    # 1. buildings, round robin over the ground destructibles, off the streets
    builds = []
    for x in sorted(objs, key=lambda x: x["handle"] or 0):
        if x["kind"] != "destr" or x["nested"] or not x["handle"]:
            continue
        paths = [p for n in st.subtree(x["handle"]) for p in through.get(n, ()) if not p.trigger]
        b = box_of(st, paths)
        if not b or abs(min(q[2] for p in paths for q in (st.path_corners(p) or ()))) > GROUND_Z:
            continue
        builds.append((x, (b[0] - x["pos"][0], b[1] - x["pos"][1], b[2] - x["pos"][0], b[3] - x["pos"][1])))
    turn, y = 0, min(ys)
    while builds and counts["buildings"] < o.buildings and y <= max(ys):
        x0 = min(xs)
        while x0 <= max(xs):
            for k in range(len(builds) if counts["buildings"] < o.buildings else 0):
                t, r = builds[(turn + k) % len(builds)]
                b = (x0 + r[0], y + r[1], x0 + r[2], y + r[3])
                cost = sum(w[t["handle"]])
                if not inside(b) or total + cost > lvl.INTERACTIVES_BIG or any(meets(b, q, o.margin) for q, _ in taken):
                    continue
                if not off_lanes(b, o.lane_gap) or not box_clear_of(spawns, b, SPAWN_GAP):
                    continue
                taken.append((b, None))
                total = add(t, (x0, y), t["heading"], cost)
                counts["buildings"] += 1
                turn = (turn + k + 1) % len(builds)
                break
            x0 += o.step
        y += o.step

    cars = sorted((x for x in objs if x["kind"] == "pickup" and x["traffic"] is not None), key=lambda x: x["handle"])
    if not cars:
        raise SystemExit("bigmap_dense: %s has no car pickup to copy" % st.name)
    placed = []

    def car_free(pos, margin, gap):
        b = (pos[0] - CAR_HALF, pos[1] - CAR_HALF, pos[0] + CAR_HALF, pos[1] + CAR_HALF)
        if not inside(b) or any(math.dist(pos, c) < gap for c in placed) or not clear_of(spawns, pos, SPAWN_GAP):
            return False
        return not any(meets(b, q, margin) and (h is None or lvl.seg_in_poly(pos, pos, h, margin + CAR_HALF)) for q, h in taken)

    # 2. driving cars along the traffic net
    turn = 0
    for a, b in net:
        n = int(math.dist(a, b) // o.drive_gap)
        heading = math.degrees(math.atan2(b[1] - a[1], b[0] - a[0]))
        for i in range(n):
            if counts["driving"] >= o.driving or total + 1 > lvl.INTERACTIVES_BIG:
                break
            f = (i + 0.5) / n
            pos = (a[0] + f * (b[0] - a[0]), a[1] + f * (b[1] - a[1]))
            if not car_free(pos, 8.0, o.drive_gap):
                continue
            t = cars[turn % len(cars)]
            turn += 1
            placed.append(pos)
            total = add(t, pos, heading, sum(w[t["handle"]]), traffic=True)
            counts["driving"] += 1

    # 3. parked cars off the lanes, until the target
    y = min(ys)
    while total < o.target and y <= max(ys):
        x0 = min(xs)
        while total < o.target and x0 <= max(xs):
            pos = (x0, y)
            if car_free(pos, o.margin / 2, o.car_step * 0.9) and all(seg_dist(pos, a, b) >= o.lane_gap for a, b in net):
                t = cars[turn % len(cars)]
                turn += 1
                placed.append(pos)
                total = add(t, pos, t["heading"], sum(w[t["handle"]]), traffic=False)
                counts["parked"] += 1
            x0 += o.car_step
        y += o.car_step
    return {"objects": sorted(entries.values(), key=lambda e: int(e["handle"], 16)), "bigMap": True}, total, counts


def check(st, patch):
    """Applies the patch with lvl.py on the big arena: (copies placed, Interactives after, collision ok, log lines)."""
    lp = lvl.LevelPatch(st, big=True)
    lp.apply(patch)
    load, deb, spare = lp.interactives()
    st.grid = lvl.Grid(st.img, st.grid.addr)
    lines, copies_ok = lp.check_copies()
    return lp.stats.get("copies", 0), load + deb + spare, copies_ok, lp.log + lines


def main(argv=None):
    ap = argparse.ArgumentParser(description="a dense big-map level patch from a stage's own buildings and cars")
    ap.add_argument("--disc", default=os.path.join(os.path.dirname(HERE), "disc"))
    ap.add_argument("--stage", default="CENTRAL")
    ap.add_argument("--target", type=int, default=1050, help="Interactives to reach: over 1024, at most 2048 (default 1050)")
    ap.add_argument("--driving", type=int, default=40, help="cars copied onto the traffic net, driving (default 40, at most 100)")
    ap.add_argument("--buildings", type=int, default=20, help="building copies at most (default 20); cars take the rest")
    ap.add_argument("--step", type=float, default=40.0, help="the buildings' free-ground lattice, in units (default 40)")
    ap.add_argument("--margin", type=float, default=24.0, help="the gap kept around every collision box (default 24)")
    ap.add_argument("--car-step", type=float, default=30.0, help="the parked cars' lattice, in units (default 30)")
    ap.add_argument("--lane-gap", type=float, default=35.0, help="the least distance from a parked car or a building copy to a lane (default 35)")
    ap.add_argument("--drive-gap", type=float, default=50.0, help="the spacing of the driving cars along a lane (default 50)")
    ap.add_argument("--out", help="where the patch goes (default: print it)")
    a = ap.parse_args(argv)
    if not lvl.INTERACTIVES < a.target <= lvl.INTERACTIVES_BIG:
        ap.error("--target must pass %d and stay within %d" % (lvl.INTERACTIVES, lvl.INTERACTIVES_BIG))
    if not 0 <= a.driving <= MAX_DRIVING:
        ap.error("--driving takes 0 to %d: past that no 16-monster fight was run, and the global memory stack's big-map pool "
                 "(1 MB) leaves about half free at %d" % (MAX_DRIVING, MAX_DRIVING))
    patch, total, counts = plan(lvl.Stage(a.stage, a.disc), a.disc, a)
    n = sum(len(e["copies"]) for e in patch["objects"])
    placed, after, ok, log = check(lvl.Stage(a.stage, a.disc), patch)
    for line in log:
        if "skipped" in line or "FAILED" in line:
            print("  " + line)
    print("%s: %d copies (%d buildings, %d driving cars, %d parked cars) of %d objects, %d placed; Interactives %d planned, %d "
          "after applying (a 64 MB game's table %d, the big map's %d); collision %s" % (
              a.stage, n, counts["buildings"], counts["driving"], counts["parked"], len(patch["objects"]), placed, total, after,
              lvl.INTERACTIVES, lvl.INTERACTIVES_BIG, "ok" if ok else "FAILED"))
    if counts["driving"] < a.driving:
        print("only %d of the %d driving cars found room on the traffic net" % (counts["driving"], a.driving))
    if a.out:
        os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
        with open(a.out, "w", encoding="utf-8") as f:
            json.dump(patch, f, indent=1)
            f.write("\n")
    else:
        print(json.dumps(patch, indent=1))
    return 0 if total >= a.target and placed == n and after == total and ok and counts["driving"] == a.driving else 1


if __name__ == "__main__":
    sys.exit(main())
