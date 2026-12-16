# ABOUTME: Test of tools/bigmap_dense.py's geometry (box overlap, distance to a lane, the traffic net's links) and of the shipped dense
# ABOUTME: CENTRAL (mods/_bigmap_dense): a disabled big map whose copies pass the 64 MB game's table. No disc needed.
"""Test: tools/bigmap_dense.py without a disc, and its output in the repo.
Run: python tools/test_bigmap_dense.py
"""
import contextlib
import io
import json
import os
import shutil
import sys
import tempfile
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import bigmap_dense  # noqa: E402
import bigmap_stages  # noqa: E402

STOCK_INTERACTIVES = 349   # CENTRAL before any patch (lvl.LevelPatch.interactives: 183 + 133 + the 32 spare + slot 0)


def main():
    assert bigmap_dense.meets((0, 0, 10, 10), (12, 0, 20, 10), 3)          # 2 apart, within a 3 margin
    assert not bigmap_dense.meets((0, 0, 10, 10), (12, 0, 20, 10), 1)
    assert not bigmap_dense.meets((0, 0, 10, 10), (0, 30, 10, 40), 5)
    assert bigmap_dense.seg_dist((5, 3), (0, 0), (10, 0)) == 3              # beside the segment
    assert bigmap_dense.seg_dist((13, 4), (0, 0), (10, 0)) == 5             # past its end: to the end point
    assert bigmap_dense.seg_dist((2, 2), (1, 1), (1, 1)) > 1.41             # a point segment
    pts = [{"i": 0, "pos": (0, 0, 0, 0), "nlinks": 2, "links": [1, 2, 0, 0, 0, 0]},
           {"i": 1, "pos": (100, 0, 0, 0), "nlinks": 2, "links": [0, 9, 0, 0, 0, 0]},   # 9: no such point, left out
           {"i": 2, "pos": (0, 100, 0, 0), "nlinks": 1, "links": [0, 0, 0, 0, 0, 0]}]
    with mock.patch.object(bigmap_dense.lvl, "stage_points", return_value={"FOP": pts}):
        net = bigmap_dense.lanes("disc", "CENTRAL")
    assert sorted(net) == [((0, 0), (0, 100)), ((0, 0), (100, 0))], net    # each link once, both ways merged

    # respawn points (PTS/<STAGE>.SPT): a copy keeps the stock cars' distance from them
    spawns = [(0.0, 0.0), (500.0, 0.0)]
    assert not bigmap_dense.clear_of(spawns, (30.0, 40.0), 61.0)           # 50 from the first
    assert bigmap_dense.clear_of(spawns, (0.0, 61.0), 61.0)
    assert bigmap_dense.clear_of([], (0.0, 0.0), 61.0)
    # driving cars past the cap are refused before the disc is read; 45 to 100, which overflowed the retail global memory stack in a
    # 16-monster fight, pass the check now that a big map gives the stack 1 MB (wotm_bigmap.hpp memStackPool)
    for good in ("45", "100"):
        try:
            with contextlib.redirect_stderr(io.StringIO()):
                bigmap_dense.main(["--disc", "/nonexistent", "--driving", good])
        except SystemExit as e:
            raise AssertionError("--driving %s was refused (exit %s)" % (good, e.code))
        except (OSError, ValueError):
            pass   # past the check: the disc it then reads is missing
    for bad in ("101", "1000", "-1"):
        err = io.StringIO()
        try:
            with contextlib.redirect_stderr(err):
                bigmap_dense.main(["--disc", "/nonexistent", "--driving", bad])
        except SystemExit as e:
            assert e.code == 2, (bad, e.code)
        else:
            raise AssertionError("--driving %s was taken" % bad)
        assert "--driving takes 0 to 100" in err.getvalue(), err.getvalue()

    # the shipped dense CENTRAL: disabled, a big map once enabled, and enough copies to pass a 64 MB game's 1024 Interactives
    mods = os.path.join(os.path.dirname(HERE), "mods")
    dense = os.path.join(mods, "_bigmap_dense")
    with open(os.path.join(dense, "levels", "CENTRAL.json"), encoding="utf-8") as f:
        patch = json.load(f)
    assert patch["bigMap"] is True
    copies = [c for e in patch["objects"] for c in e["copies"]]
    driving = [c for c in copies if c.get("traffic") is True]
    assert STOCK_INTERACTIVES + len(copies) > 1024, len(copies)            # every copy here takes one slot or more
    assert len(driving) == 40, len(driving)                                # the default
    assert all(set(e) == {"handle", "from", "copies"} for e in patch["objects"])
    assert bigmap_stages.big_map_stages(mods) == []
    with tempfile.TemporaryDirectory() as root:
        shutil.copytree(dense, os.path.join(root, "bigmap_dense"))
        assert bigmap_stages.big_map_stages(root) == [1]
    # with the user's disc: no shipped copy within 61 units of a respawn point
    disc = os.path.join(os.path.dirname(HERE), "disc")
    if os.path.isfile(os.path.join(disc, "PTS", "CENTRAL.SPT")):
        spts = [p["pos"][:2] for p in bigmap_dense.lvl.stage_points(disc, "CENTRAL")["SPT"]]
        near = [c["pos"] for c in copies if not bigmap_dense.clear_of(spts, c["pos"][:2], bigmap_dense.SPAWN_GAP)]
        assert not near, near[:3]
    else:
        print("test_bigmap_dense: SKIPPED the respawn-point check: no disc at %s (PTS/CENTRAL.SPT)" % disc)
    print("test_bigmap_dense: ok")


if __name__ == "__main__":
    main()
