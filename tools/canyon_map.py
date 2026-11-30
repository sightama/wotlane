#!/usr/bin/env python3
# ABOUTME: Ironmaw Canyon design generator: the canyon's heightmap, start points, power-ups, AI net and level patch, all from one
# ABOUTME: point-symmetric terrain function, in the formats tools/lvl.py and tools/lvlterrain.py read (an original stage).
"""Ironmaw Canyon: an original two-base box canyon for 2 to 8 monsters (docs/investigacoes/2026-11-30/canyon-map/README.md).

  python tools/canyon_map.py build <out dir> [--disc DIR] [--stage CANYON1]

writes into <out dir>:
- `heightmap.png` and `colors.png`: the terrain for `tools/lvlterrain.py` (size FOOT_X x FOOT_Y, height HEIGHT);
- `PTS/IRONMAW.SPT`, `.PUP`, `.AIP`: start points, power-ups and the CPUs' route net (codecs of tools/lvl.py);
- `levels/IRONMAW.json`: the level patch (`clear` the base stage's bare scenery, the terrain prop, and with --disc the stage's
  destructibles moved into place), the file `tools/lvl.py patch` checks and the loader of upstream's editor reads;
- `layout.svg`: the top-down plan.
Nothing of the game is written: the disc is only read, for the pieces' handles and positions.

The terrain is one function, `height(x, y)`, point-symmetric about the middle: turning the map half a turn gives the same
map, so the two bases are equal. Units are game units (about 18 per meter). X runs west to east along the canyon, Y south to north.
"""
import argparse
import json
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import lvl  # noqa: E402
import tex  # noqa: E402

STAGE_ID = "IRONMAW"
TERRAIN_MODEL = "IRONTERR"           # a prop name is 1 to 8 letters, digits or _
FOOT_X, FOOT_Y, HEIGHT = 4400.0, 2200.0, 760.0     # the terrain prop's footprint and its tallest point
MAP_PIXELS = (440, 220)                             # 10 units a pixel
CELLS = 90                                          # lvlterrain --cells: 90 x 45 cells, 8100 collision triangles

HALF_WIDTH = 620.0          # the valley floor's half width, measured across the S-curve
CURVE = 200.0               # the S-curve's amplitude
END_X = 1980.0              # the valley closes at |x| = END_X
WALL_HEIGHT, WALL_RUN = 700.0, 140.0
BASE_TOP, BASE_EDGE, BASE_RAMP = 180.0, 1560.0, 300.0   # plateau height, where it starts (|x|), the ramp's run toward the middle
MESA_TOP, MESA_RX, MESA_RY, MESA_RAMP = 240.0, 380.0, 170.0, 400.0
LEDGE_TOP, LEDGE_RAMP, LEDGE_FROM, LEDGE_TO = 300.0, 500.0, -1250.0, -250.0   # the north ledge (west half); the south one is its half turn
LEDGE_LIP, LEDGE_DEPTH = 60.0, 200.0
START_LIFT = 25.0           # a start point is this high over the ground (the disc's CPU starts are 23 to 31)
ROCKS = ((-1020, -430, 100, 190), (-640, 400, 110, 170), (-250, -420, 120, 210), (-1380, 300, 90, 150), (-960, 120, 80, 130))
# (x, y offset from the curve, radius, height) of the west half's boulders; the east half is the half turn


def clamp01(t):
    return 0.0 if t < 0.0 else 1.0 if t > 1.0 else t


def smooth(t):
    t = clamp01(t)
    return t * t * (3.0 - 2.0 * t)


def centre(x):
    """Y of the valley's centre line at x: an S-curve, odd in x."""
    return CURVE * math.sin(math.pi * x / 2200.0)


def half_width(x):
    return HALF_WIDTH + 80.0 * smooth((abs(x) - 1300.0) / 300.0)


def ledge_height(x):
    """Height of the north ledge along x (west half): a long climb, a flat, and a cliff at the end."""
    return LEDGE_TOP * smooth((x - LEDGE_FROM) / LEDGE_RAMP) * (1.0 - smooth((x - LEDGE_TO) / 80.0))


def _wall(d, lh):
    """Ground height at d units outside the valley's edge on a wall that may carry a ledge of height lh."""
    plain = WALL_HEIGHT * smooth(d / WALL_RUN)
    if lh <= 0.0:
        return plain
    a = smooth(lh / 20.0)
    lip = lh * smooth((d + LEDGE_LIP) / LEDGE_LIP)
    if d <= LEDGE_DEPTH:
        strip = lip
    else:
        strip = lh + (WALL_HEIGHT - lh) * smooth((d - LEDGE_DEPTH) / 120.0)
    return (1.0 - a) * plain + a * strip


def height(x, y):
    """Ground height at (x, y), 0 to HEIGHT, with the footprint centred on the origin."""
    c = centre(x)
    hw = half_width(x)
    across = y - c
    side = 1 if across >= 0 else -1
    d_side = abs(across) - hw                              # outside the long walls
    d_end = abs(x) - END_X                                 # outside the end walls
    d_out = math.hypot(max(d_side, 0.0), max(d_end, 0.0))
    # the ledge sits on the north wall in the west half and on the south wall in the east half
    lh = ledge_height(x if side > 0 else -x)
    if d_end > 0:
        ground = _wall(d_out, 0.0)
    elif d_side > -LEDGE_LIP:
        ground = _wall(d_side, lh)
    else:
        ground = 0.0
    # base plateaus and their ramps toward the middle
    ax = abs(x)
    ground = max(ground, BASE_TOP * smooth((ax - (BASE_EDGE - BASE_RAMP)) / BASE_RAMP))
    # the mesa: a body with steep sides and a ramp off each end
    r = math.hypot(x / MESA_RX, y / MESA_RY)
    ground = max(ground, MESA_TOP * smooth((1.0 - r) / 0.2))
    ramp = MESA_TOP * smooth((MESA_RX + MESA_RAMP - ax) / MESA_RAMP) * smooth((120.0 - abs(y)) / 40.0)
    ground = max(ground, ramp)
    # boulders, west half and its half turn
    for bx, by, br, bh in ROCKS:
        for sx, sy in ((1, 1), (-1, -1)):
            px, py = bx * sx, (centre(bx) + by) * sy
            ground = max(ground, bh * smooth(1.0 - math.hypot(x - px, y - py) / br))
    # the lip of the footprint keeps a monster that reaches the rim from walking off the terrain
    edge = min(FOOT_X / 2 - abs(x), FOOT_Y / 2 - abs(y))
    ground += (HEIGHT - WALL_HEIGHT) * smooth(1.0 - edge / 100.0) * smooth((ground - (WALL_HEIGHT - 60.0)) / 60.0)
    return min(ground, HEIGHT)


def base_centre(side):
    """The middle of a base plateau: side -1 is the west base, +1 the east one."""
    x = side * 1750.0
    return (x, centre(x))


def ledge_point(side):
    """A spot on a ledge: side 1 is the north ledge (west half), -1 the south ledge (east half)."""
    x = -700.0 * side
    return (x, centre(x) + side * (half_width(x) + 100.0))


# ------------------------------------------------------------------------------------------------------------ start points
def _toward(p, q):
    """Heading (degrees, 0 = +Y, clockwise, the editor's) from p toward q."""
    return math.degrees(math.atan2(q[0] - p[0], q[1] - p[1])) % 360.0


def _half_turn(p):
    return (-p[0], -p[1])


# west base starts, as (dx from the base centre, dy): four first-life starts and four respawns, mirrored to the east base
_STARTS = ((60, -230), (60, 230), (-120, -80), (-120, 80))
_RESPAWNS = ((-170, -300), (-170, 300), (200, -130), (200, 130))


def start_points():
    """The .SPT points: list 2 (first life, CPU and players alike), 3 (respawns), 1 (two player starts) and 0 (story: the mesa top)."""
    out = []
    bx, by = base_centre(-1)
    mid = (0.0, 0.0)

    def add(lst, p):
        for q in (p, _half_turn(p)):
            out.append({"list": lst, "pos": [round(q[0], 1), round(q[1], 1), round(height(q[0], q[1]) + START_LIFT, 1)],
                        "heading": round(_toward(q, mid), 1), "snap": False})

    for dx, dy in _STARTS:
        add(2, (bx + dx, by + dy))
    for dx, dy in _RESPAWNS:
        add(3, (bx + dx, by + dy))
    add(1, (bx + 40, by))
    out.append({"list": 0, "pos": [0.0, 0.0, round(height(0, 0) + START_LIFT, 1)], "heading": 0.0, "snap": False})
    return out


# ------------------------------------------------------------------------------------------------------------ power-ups
# west half, (x, y offset from the curve or an absolute y for the base), type: lvl.PUP_TYPES (0 Health 25, 1 Health 50, 2 Health 100,
# 3 Stamina 25, 4 Stamina 50, 5 Stamina 100, 8 Special weapon, 9 Cloak); the east half is the half turn
_PUPS = ((-1850, -90, 2), (-1850, 90, 5), (-1720, -300, 3), (-1720, 300, 3), (-1100, -320, 0), (-1100, 320, 0), (-780, 380, 1),
         (-780, -380, 4), (-470, -350, 3), (-470, 350, 0), (-700, 770, 9), (-1000, 680, 4))


def power_ups():
    out = []
    for x, dy, t in _PUPS:
        p = (x, centre(x) + dy)
        for q in (p, _half_turn(p)):
            out.append({"type": t, "pos": [round(q[0], 1), round(q[1], 1), round(height(*q) + 10.0, 1)], "flags": lvl.PUP_FLAGS})
    out.append({"type": 8, "pos": [0.0, 0.0, round(height(0, 0) + 10.0, 1)], "flags": lvl.PUP_FLAGS})
    return out


# ------------------------------------------------------------------------------------------------------------ AI net
# west half nodes (name: x, y offset from the curve) and the links between them; the east half is the half turn of every node
_NODES = {"base_back": (-1800, 0), "base_front": (-1450, 0), "lane_n1": (-1200, 250), "lane_s1": (-1200, -250),
          "lane_n2": (-800, 250), "lane_s2": (-800, -250), "mesa_foot": (-820, None), "ledge_a": (-1160, 650), "ledge_b": (-700, 720)}
_EDGES = (("base_back", "base_front"), ("base_front", "lane_n1"), ("base_front", "lane_s1"), ("lane_n1", "lane_n2"),
          ("lane_s1", "lane_s2"), ("lane_n1", "ledge_a"), ("ledge_a", "ledge_b"))
_MESA_TOP, _LINK_WIDTH = (0.0, 0.0), 25


def ai_net():
    """The CPUs' route net as lvl.build_aip's nodes: both bases, both lanes, the ledges, the mesa and its top; every link goes both ways."""
    pos, names = [], []
    for side in (1, -1):
        for name, (x, dy) in _NODES.items():
            p = (x * side, (0.0 if dy is None else centre(x) + dy) * side)   # dy None: on the mesa axis, y = 0
            pos.append(p)
            names.append((name, side))
    pos.append(_MESA_TOP)
    names.append(("mesa_top", 0))
    index = {n: i for i, n in enumerate(names)}
    pairs = [((a, s), (b, s)) for s in (1, -1) for a, b in _EDGES]
    pairs += [(("mesa_foot", s), ("mesa_top", 0)) for s in (1, -1)]
    pairs += [(("mesa_foot", s), (lane, s)) for s in (1, -1) for lane in ("lane_n2", "lane_s2")]
    nodes = [{"pos": [round(p[0], 1), round(p[1], 1), round(height(*p), 1)], "type": 0, "links": []} for p in pos]
    for a, b in pairs:
        i, j = index[a], index[b]
        nodes[i]["links"].append({"to": j, "width": _LINK_WIDTH})
        nodes[j]["links"].append({"to": i, "width": _LINK_WIDTH})
    return nodes


# ------------------------------------------------------------------------------------------------------------ destructibles
# west half sites (x, y offset from the curve): the base's buildings, then cover along the lanes, then on the ledges
_SITES = ((-1900, -330), (-1900, 0), (-1900, 330), (-1720, -430), (-1720, 430), (-1600, 0),
          (-1250, -250), (-1250, 250), (-880, -300), (-950, 430), (-780, 150), (-780, -150), (-420, 260), (-420, -260),
          (-300, 500), (-450, 700), (-800, 700), (-600, 700))


def sites():
    """Every destructible site, west then its half turn, in pairs: [(x, y)]."""
    out = []
    for x, dy in _SITES:
        p = (x, centre(x) + dy)
        out += [p, _half_turn(p)]
    return out


def usable_pieces(objects):
    """The stage's destructibles that can be moved to the ground: handle, disc position, size, from lvl.py's objects.
    Biggest first (by node count), ties by handle, so a pair of sites gets two pieces of the same class."""
    keep = [o for o in objects if o["kind"] == "destr" and abs(o["pos"][2]) < 0.1 and o["n_paths"] in (1, 2) and not o["nested"]
            and not o["handle_shared"] and o["handle"]]
    return sorted(keep, key=lambda o: (-o["n_nodes"], o["handle"]))


def _handle(piece):
    return "0x%07x" % piece["handle"] if isinstance(piece["handle"], int) else piece["handle"]


def build_patch(stage, pieces, unused=()):
    """The level patch: the base stage's bare scenery out, the terrain prop in, `pieces` (dicts with "handle" and "from") on the
    sites in order, and `unused` (the same kind of dicts: the base stage's other objects) deleted. Fewer pieces than sites leaves
    the last sites empty."""
    objects = []
    for piece, (x, y) in zip(pieces, sites()):
        objects.append({"handle": _handle(piece), "from": [round(v, 1) for v in piece["from"]],
                        "pos": [round(x, 1), round(y, 1), round(height(x, y), 1)]})
    for piece in unused:
        objects.append({"handle": _handle(piece), "from": [round(v, 1) for v in piece["from"]], "delete": True})
    return {"clear": "scenery", "objects": objects,
            "props": [{"id": 1, "model": TERRAIN_MODEL, "pos": [0, 0, 0], "heading": 0, "name": "Ironmaw terrain"}]}


# ------------------------------------------------------------------------------------------------------------ images
def write_heightmap(path):
    w, h = MAP_PIXELS
    px = []
    for j in range(h):
        y = FOOT_Y / 2 - j * FOOT_Y / (h - 1)
        for i in range(w):
            x = -FOOT_X / 2 + i * FOOT_X / (w - 1)
            v = int(round(height(x, y) / HEIGHT * 255.0))
            px.append((v, v, v, 255))
    tex.write_png(path, w, h, px)


def _colour(x, y, z):
    """sRGB of the terrain at a point: sand floor, red rock walls, a cooler stone for the west base and a warmer one for the east."""
    if abs(x) > BASE_EDGE - 40 and z <= BASE_TOP + 5:
        return (96, 120, 150) if x < 0 else (160, 100, 70)
    if z < 5:
        return (196, 170, 118)
    if z <= MESA_TOP + 5:
        return (172, 128, 92)
    k = clamp01((z - 240.0) / 460.0)
    return (int(150 - 30 * k), int(92 - 24 * k), int(70 - 20 * k))


def write_colors(path):
    w, h = MAP_PIXELS
    px = []
    for j in range(h):
        y = FOOT_Y / 2 - j * FOOT_Y / (h - 1)
        for i in range(w):
            x = -FOOT_X / 2 + i * FOOT_X / (w - 1)
            px.append(_colour(x, y, height(x, y)) + (255,))
    tex.write_png(path, w, h, px)


def write_svg(path):
    """The top-down plan: ground heights as a grey ramp (the walls dark), start points, power-ups, the AI net and the destructible sites."""
    step, sc = 40.0, 0.25
    w, h = FOOT_X * sc, FOOT_Y * sc
    out = ['<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 %d %d" width="%d" height="%d">' % (w, h, w, h),
           '<rect width="100%" height="100%" fill="#222"/>']

    def X(x):
        return (x + FOOT_X / 2) * sc

    def Y(y):
        return (FOOT_Y / 2 - y) * sc

    for j in range(int(FOOT_Y / step)):
        for i in range(int(FOOT_X / step)):
            x, y = -FOOT_X / 2 + (i + 0.5) * step, FOOT_Y / 2 - (j + 0.5) * step
            z = height(x, y)
            r, g, b = _colour(x, y, z)
            shade = 1.0 - 0.55 * clamp01(z / HEIGHT)
            out.append('<rect x="%.1f" y="%.1f" width="%.1f" height="%.1f" fill="rgb(%d,%d,%d)"/>' % (
                i * step * sc, j * step * sc, step * sc + 0.5, step * sc + 0.5, r * shade, g * shade, b * shade))
    net = ai_net()
    for k, n in enumerate(net):
        for l in n["links"]:
            if l["to"] > k:
                m = net[l["to"]]
                out.append('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="#7df" stroke-width="1.2" stroke-dasharray="4 3"/>' % (
                    X(n["pos"][0]), Y(n["pos"][1]), X(m["pos"][0]), Y(m["pos"][1])))
    for x, y in sites():
        out.append('<rect x="%.1f" y="%.1f" width="8" height="8" fill="#fc3" stroke="#000"/>' % (X(x) - 4, Y(y) - 4))
    for p in power_ups():
        out.append('<circle cx="%.1f" cy="%.1f" r="3.5" fill="#6f6" stroke="#000"/>' % (X(p["pos"][0]), Y(p["pos"][1])))
    for p in start_points():
        colour = {0: "#fff", 1: "#f9f", 2: "#f55", 3: "#f93"}[p["list"]]
        hd = math.radians(p["heading"])
        x, y = p["pos"][0], p["pos"][1]
        out.append('<polygon points="%.1f,%.1f %.1f,%.1f %.1f,%.1f" fill="%s" stroke="#000"/>' % (
            X(x) + 11 * math.sin(hd), Y(y) - 11 * math.cos(hd),
            X(x) - 6 * math.cos(hd) - 5 * math.sin(hd), Y(y) - 6 * math.sin(hd) + 5 * math.cos(hd),
            X(x) + 6 * math.cos(hd) - 5 * math.sin(hd), Y(y) + 6 * math.sin(hd) + 5 * math.cos(hd), colour))
    out.append('<text x="10" y="18" fill="#fff" font-family="monospace" font-size="13">Ironmaw Canyon, top down (N up). '
               'red/orange: starts, green: power-ups, yellow: destructibles, cyan: AI net</text>')
    out.append("</svg>")
    with open(path, "w") as f:
        f.write("\n".join(out))


def build(out_dir, disc=None, stage="CANYON1"):
    os.makedirs(os.path.join(out_dir, "PTS"), exist_ok=True)
    os.makedirs(os.path.join(out_dir, "levels"), exist_ok=True)
    write_heightmap(os.path.join(out_dir, "heightmap.png"))
    write_colors(os.path.join(out_dir, "colors.png"))
    for ext, data in (("SPT", lvl.build_spt(start_points())), ("PUP", lvl.build_pup(power_ups())), ("AIP", lvl.build_aip(ai_net()))):
        with open(os.path.join(out_dir, "PTS", "%s.%s" % (STAGE_ID, ext)), "wb") as f:
            f.write(data)
    pieces, unused = [], []
    if disc:
        objs = lvl.Stage(stage, disc).objects()
        pieces = [{"handle": o["handle"], "from": list(o["pos"])} for o in usable_pieces(objs)][:len(sites())]
        placed = {p["handle"] for p in pieces}
        unused = [{"handle": o["handle"], "from": list(o["pos"])} for o in objs
                  if o["kind"] in ("destr", "pickup") and o["handle"] and o["handle"] not in placed]
    with open(os.path.join(out_dir, "levels", STAGE_ID + ".json"), "w") as f:
        json.dump(build_patch(stage, pieces, unused), f, indent=1)
        f.write("\n")
    write_svg(os.path.join(out_dir, "layout.svg"))
    return len(pieces)


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build", help="write the heightmap, points, patch and plan")
    b.add_argument("out")
    b.add_argument("--disc", help="the extracted disc (for the stage's destructibles); without it the patch moves no pieces")
    b.add_argument("--stage", default="CANYON1", help="the disc stage the canyon is made on (default CANYON1)")
    a = ap.parse_args(argv)
    n = build(a.out, a.disc, a.stage)
    print("wrote %s: %d destructibles placed" % (a.out, n))


if __name__ == "__main__":
    main(sys.argv[1:])
