# ABOUTME: Test of tools/bigmap_stages.py: the stock stage numbers whose level patch in a mods folder asks for the big map, as
# ABOUTME: wotm_server --bigmap-stages takes them. Builds its own mods folders in a temporary directory; no disc needed.
"""Test: tools/bigmap_stages.py on mods folders made here.

A patch with "bigMap": true makes its stage a big map; false, no key or a broken file does not; the last mod (by name, case aside)
with a stage's patch decides, as the game's mod registry does; a custom stage's patch (not a stock file name) is no stock stage.
Run: python tools/test_bigmap_stages.py
"""
import json
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import bigmap_stages  # noqa: E402


def put(root, mod, stage, body):
    d = os.path.join(root, mod, "levels")
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, stage + ".json"), "w", encoding="utf-8") as f:
        f.write(body if isinstance(body, str) else json.dumps(body))


def main():
    names = bigmap_stages.stage_files()
    assert names[1] == "CENTRAL" and names[4] == "METRO" and names[11] == "CAPITOL", names[:12]
    with tempfile.TemporaryDirectory() as root:
        assert bigmap_stages.big_map_stages(root) == []
        put(root, "A", "CENTRAL", {"bigMap": True, "objects": []})
        put(root, "A", "VEGAS", {"bigMap": False})
        put(root, "A", "CANYON2", {"objects": []})
        put(root, "A", "metro", {"bigMap": True})                 # file names without regard to case
        put(root, "A", "CAPITOL", "{ not json")
        put(root, "A", "MAUAC", {"bigMap": True})                 # a custom stage: no stock number
        put(root, "b", "METRO", {"bigMap": False})               # the last mod by name (b after A) decides
        got = bigmap_stages.big_map_stages(root)
        assert got == [1], got
        assert bigmap_stages.format_list(got) == "1"
        assert bigmap_stages.format_list([1, 4]) == "1,4" and bigmap_stages.format_list([]) == ""
    print("test_bigmap_stages: ok")


if __name__ == "__main__":
    main()
