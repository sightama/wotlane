"""Test: the Ironmaw Canyon design (tools/canyon_map.py): the terrain's fairness and walkability, the start points, the power-ups,
the AI net and the heightmap PNG. Needs no disc. Run: python tools/test_canyon_map.py
"""
import math
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import canyon_map as cm   # noqa: E402
import lvl                # noqa: E402
import tex                # noqa: E402

WALK_SLOPE = math.tan(math.radians(45))      # steepest ground a monster is assumed to walk (a design threshold)


def grid(step=20.0):
    """(xs, ys, z[j][i]) of the terrain over the footprint."""
    xs = [-cm.FOOT_X / 2 + i * step for i in range(int(cm.FOOT_X / step) + 1)]
    ys = [-cm.FOOT_Y / 2 + j * step for j in range(int(cm.FOOT_Y / step) + 1)]
    return xs, ys, [[cm.height(x, y) for x in xs] for y in ys]


def gradient(x, y, d=10.0):
    """Steepness of the ground at (x, y): the length of the height gradient (rise over run), by central differences."""
    gx = (cm.height(x + d, y) - cm.height(x - d, y)) / (2 * d)
    gy = (cm.height(x, y + d) - cm.height(x, y - d)) / (2 * d)
    return math.hypot(gx, gy)


def reach(xs, ys, z, start, step=20.0):
    """The cells a walker reaches from `start` (x, y): only cells whose true gradient is walkable, joined to a neighbour that is too."""
    ok = [[gradient(x, y) <= WALK_SLOPE + 0.02 for x in xs] for y in ys]
    i0, j0 = int(round((start[0] - xs[0]) / step)), int(round((start[1] - ys[0]) / step))
    seen, todo = {(i0, j0)}, [(i0, j0)]
    while todo:
        i, j = todo.pop()
        for di, dj in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            a, b = i + di, j + dj
            if 0 <= a < len(xs) and 0 <= b < len(ys) and (a, b) not in seen and ok[b][a]:
                seen.add((a, b))
                todo.append((a, b))
    return seen


def link_is_walkable(p, q, step=10.0):
    n = max(1, int(math.hypot(q[0] - p[0], q[1] - p[1]) / step))
    return max(gradient(p[0] + (q[0] - p[0]) * k / n, p[1] + (q[1] - p[1]) * k / n) for k in range(n + 1))


def cell(xs, ys, x, y, step=20.0):
    return int(round((x - xs[0]) / step)), int(round((y - ys[0]) / step))


def test_terrain_is_point_symmetric():
    """Turning the map half a turn gives the same map, so neither base has the better ground."""
    for x in range(-2200, 2201, 110):
        for y in range(-1100, 1101, 110):
            assert abs(cm.height(x, y) - cm.height(-x, -y)) < 1e-6, (x, y)


def test_heights():
    assert 0 <= min(min(r) for r in grid()[2])
    assert max(max(r) for r in grid()[2]) <= cm.HEIGHT
    assert abs(cm.height(0, 0) - cm.MESA_TOP) < 1e-6
    for sign in (-1, 1):
        bx, by = sign * 1750, cm.centre(sign * 1750)
        assert abs(cm.height(bx, by) - cm.BASE_TOP) < 1e-6, "the base is a plateau"
    assert cm.height(0, 1000) >= 690, "the rim above the walls"


def test_every_place_a_player_goes_is_connected():
    xs, ys, z = grid()
    got = reach(xs, ys, z, cm.base_centre(-1))
    for name, p in (("the other base", cm.base_centre(1)), ("the mesa top", (0, 0)), ("the west ledge", cm.ledge_point(1)),
                    ("the east ledge", cm.ledge_point(-1))):
        assert cell(xs, ys, *p) in got, "%s is not walkable from the west base" % name
    assert cell(xs, ys, 0, 1000) not in got, "the rim must not be reachable on foot"
    highest = max(z[j][i] for i, j in got)
    assert highest <= cm.LEDGE_TOP + 5, "a walker climbs only to the ledges (%.0f)" % highest
    assert cell(xs, ys, 0, -1000) not in got


def test_start_points():
    pts = cm.start_points()
    assert len(pts) <= 255
    for lst, cap in enumerate(lvl.SPT_CAPS):
        assert sum(1 for p in pts if p["list"] == lst) <= cap, "list %d over its room" % lst
    assert sum(1 for p in pts if p["list"] == 2) == 8, "eight CPU or player starts, four per base"
    assert sum(1 for p in pts if p["list"] == 3) == 8, "eight respawns"
    lvl.build_spt(pts)                                   # the codec accepts all of them
    for p in pts:
        assert abs(p["pos"][2] - (cm.height(p["pos"][0], p["pos"][1]) + cm.START_LIFT)) < 0.2, p
    for base in (-1, 1):                                  # four of each list on each side of the map, facing the middle
        side = [p for p in pts if p["list"] in (2, 3) and p["pos"][0] * base > 0]
        assert len(side) == 8
        for p in side:
            h = math.radians(p["heading"])
            assert (math.sin(h) * -base) > 0.3, "a start faces the middle"
    # the other half of the map is the half-turn of this one
    a = sorted((p["list"], round(p["pos"][0]), round(p["pos"][1])) for p in pts if p["pos"][0] < 0 and p["list"] in (2, 3))
    b = sorted((p["list"], round(-p["pos"][0]), round(-p["pos"][1])) for p in pts if p["pos"][0] > 0 and p["list"] in (2, 3))
    assert a == b


def test_powerups():
    pups = cm.power_ups()
    assert len(pups) <= lvl.PUP_MAX_ACTIVE
    lvl.build_pup(pups)
    for p in pups:
        assert abs(p["pos"][2] - cm.height(p["pos"][0], p["pos"][1])) < 25, "rest height follows the ground"
    a = sorted((p["type"], round(p["pos"][0]), round(p["pos"][1])) for p in pups if p["pos"][0] < 0)
    b = sorted((p["type"], round(-p["pos"][0]), round(-p["pos"][1])) for p in pups if p["pos"][0] > 0)
    assert a == b
    assert not [p for p in pups if p["pos"][0] == 0 and p["pos"][1] != 0], "the middle ones sit on the symmetry point"
    places = [(p["pos"][0], p["pos"][1]) for p in pups]
    for i, a in enumerate(places):
        for b in places[:i]:
            assert math.hypot(a[0] - b[0], a[1] - b[1]) > 60, "two power-ups on top of each other at %s" % (a,)


def test_ai_net_is_one_connected_walkable_net():
    nodes = cm.ai_net()
    lvl.build_aip(nodes)
    assert len(nodes) <= lvl.AIP_NODES
    xs, ys, z = grid()
    reached = reach(xs, ys, z, cm.base_centre(-1))
    for k, n in enumerate(nodes):
        assert cell(xs, ys, n["pos"][0], n["pos"][1]) in reached, "node %d is not on walkable ground" % k
        assert len(n["links"]) <= lvl.AIP_LINKS
        for l in n["links"]:
            assert any(m["to"] == k for m in nodes[l["to"]]["links"]), "link %d to %d is one way" % (k, l["to"])
            steepest = link_is_walkable(n["pos"], nodes[l["to"]]["pos"])
            assert steepest <= WALK_SLOPE + 0.05, "link %d to %d crosses ground of slope %.2f" % (k, l["to"], steepest)
    a = sorted((round(n["pos"][0]), round(n["pos"][1])) for n in nodes)
    assert a == sorted((-x, -y) for x, y in a), "the net is not point-symmetric"
    seen, todo = {0}, [0]
    while todo:
        for l in nodes[todo.pop()]["links"]:
            if l["to"] not in seen:
                seen.add(l["to"])
                todo.append(l["to"])
    assert len(seen) == len(nodes), "the net is in pieces"


def test_heightmap_png_round_trips_to_the_terrain():
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "h.png")
        cm.write_heightmap(path)
        w, h, px = tex.read_png(path)
        assert (w, h) == cm.MAP_PIXELS
        # the image's top row is +Y, pixel centres span the footprint (lvlterrain samples the pixels' centres as the cells' corners)
        for (x, y) in ((0, 0), (-1750, cm.centre(-1750)), (0, 1000), (900, -380)):
            u, v = (x + cm.FOOT_X / 2) / cm.FOOT_X, (cm.FOOT_Y / 2 - y) / cm.FOOT_Y
            r, g, b, _a = px[int(round(v * (h - 1))) * w + int(round(u * (w - 1)))]
            assert r == g == b
            assert abs(r / 255.0 * cm.HEIGHT - cm.height(x, y)) < 14, (x, y, r)


def test_destructible_sites_are_symmetric_and_on_even_ground():
    pts = cm.sites()
    assert sorted((round(x), round(y)) for x, y in pts) == sorted((-round(x), -round(y)) for x, y in pts)
    for x, y in pts:
        spread = max(cm.height(x + dx, y + dy) for dx in (-30, 30) for dy in (-30, 30)) - min(
            cm.height(x + dx, y + dy) for dx in (-30, 30) for dy in (-30, 30))
        assert spread < 30, "a piece at (%d, %d) would float or sink (%.0f)" % (x, y, spread)


def test_patch_json_moves_only_listed_pieces_inside_the_footprint():
    pieces = [{"handle": 0xA7AAE0 + 0x100 * k, "from": [100.0 * k, 0.0, 0.0]} for k in range(60)]
    patch = cm.build_patch("IRONMAW", pieces)
    assert patch["clear"] == "scenery"
    objs = patch["objects"]
    assert len({o["handle"] for o in objs}) == len(objs), "a piece is placed once"
    for o in objs:
        x, y, z = o["pos"]
        assert abs(x) < cm.FOOT_X / 2 - 100 and abs(y) < cm.FOOT_Y / 2 - 100
        assert abs(z - cm.height(x, y)) < 1e-6
    assert patch["props"][0]["model"] == cm.TERRAIN_MODEL
    # what the base stage has that the canyon does not use is deleted, so nothing hangs in the air over the new ground
    extra = [{"handle": 0xB00000 + 0x100 * k, "from": [5.0 * k, 1.0, 300.0]} for k in range(5)]
    patch = cm.build_patch("IRONMAW", pieces, extra)
    gone = [o for o in patch["objects"] if o.get("delete")]
    assert [o["handle"] for o in gone] == ["0x%07x" % e["handle"] for e in extra]
    assert all("pos" not in o and o["from"] for o in gone)
    assert len(patch["objects"]) == len(objs) + len(extra)


if __name__ == "__main__":
    for name, fn in sorted(globals().items()):
        if name.startswith("test_") and callable(fn):
            fn()
            print("ok  ", name)
