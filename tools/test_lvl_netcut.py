# ABOUTME: Test of lvl.py cut_nets with coll_ meshes (Surface): a mesh cuts a lane where its floor is 40 to 100 units above it or
# ABOUTME: where its walls close around it. The same cases as native levelpatch_mesh_cuts_nets_by_its_triangles. No disc needed.
"""Test: lvl.py cut_nets with a coll_ mesh footprint (Surface) on a vehicle link and a pedestrian pair along y = 0 from x -60 to 60.

Flat ground and a gentle slope cut nothing, a deck 45 up cuts both, a building (walls to 300 and a roof) cuts both, a bridge deck 150
up on two pylons beside the lane cuts nothing, and a mesh past Surface's limits keeps the box rule (the link is cut, pedestrians walk
over a box that low).
Run: python tools/test_lvl_netcut.py
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import lvl  # noqa: E402


def floor(c, h, z):
    cx, cy = c
    v = [(cx - h, cy - h, z[0]), (cx + h, cy - h, z[1]), (cx + h, cy + h, z[2]), (cx - h, cy + h, z[3])]
    return [(v[0], v[1], v[2]), (v[0], v[2], v[3])]


def box(c, h, z0, z1, roof):
    cx, cy = c
    xy = [(cx - h, cy - h), (cx + h, cy - h), (cx + h, cy + h), (cx - h, cy + h)]
    lo, hi = [(x, y, z0) for x, y in xy], [(x, y, z1) for x, y in xy]
    out = []
    for i in range(4):
        j = (i + 1) % 4
        out += [(lo[i], lo[j], hi[j]), (lo[i], hi[j], hi[i])]
    if roof:
        out += [(hi[0], hi[1], hi[2]), (hi[0], hi[2], hi[3])]
    return out


def cuts(tris):
    pts = [p for t in tris for p in t]
    bb = lvl.aabb(pts)
    fps = [(lvl.hull2d(pts), bb[0][2], bb[1][2], lvl.Surface.make(tris))]

    def pair(width):
        return [{"pos": [-60.0, 0.0, 0.0], "type": 0, "links": [[1, width, 0]]},
                {"pos": [60.0, 0.0, 0.0], "type": 0, "links": [[0, width, 0]]}]
    log = lvl.cut_nets(fps, {"fodder": pair(1), "ped": pair(4)})
    return any(l.startswith("vehicles: link 0-1 cut") for l in log), any(l.startswith("pedestrians: ") for l in log)


def main():
    huge = floor((0, 0), 60, (0, 0, 0, 0))
    huge[0] = ((-2e6, -60.0, 0.0),) + huge[0][1:]
    huge[1] = ((-2e6, -60.0, 0.0),) + huge[1][1:]
    cases = [
        ("flat ground", floor((0, 0), 60, (0, 0, 0, 0)), (False, False)),
        ("gentle slope", floor((0, 0), 60, (0, 30, 30, 0)), (False, False)),
        ("deck 45 up", floor((0, 0), 60, (45, 45, 45, 45)), (True, True)),
        ("building", box((0, 0), 30, 0, 300, True), (True, True)),
        ("bridge on pylons", floor((0, 0), 60, (150,) * 4) + box((0, -45), 8, 0, 150, False) + box((0, 45), 8, 0, 150, False),
         (False, False)),
        ("past the limits", huge, (True, False)),
    ]
    assert lvl.Surface.make(huge) is None
    bad = 0
    for name, tris, want in cases:
        got = cuts(tris)
        print("%-4s  %s: vehicles cut %s, pedestrians cut %s" % ("ok" if got == want else "FAIL", name, got[0], got[1]))
        bad += got != want
    if bad:
        sys.exit("test_lvl_netcut: %d case(s) failed" % bad)
    print("test_lvl_netcut: ok")


if __name__ == "__main__":
    main()
