#!/usr/bin/env python3
# ABOUTME: Unit tests for tools/stagemap_to_levelpatch.py: verifies moves, turns, removes, copies,
# ABOUTME: power-up edits (.PUP round-trip), custom stage descriptors, and LevelPatch apply on real disc data.
import json
import math
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
REPO = TOOLS_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import lvl  # noqa: E402
import stagemap_to_levelpatch as conv  # noqa: E402

DISC = REPO / "disc"


def find_central_handles(st: lvl.Stage, count: int = 4):
    """Pick clean world TRANSLATE/ROTATE handles in CENTRAL (what the map creator edits)."""
    out = []
    seen = set()
    for obj in st.objects():
        n = obj["handle"]
        if not n or n in seen or st.op(n) not in (3, 4) or len(st.parents[n]) != 1 or n < lvl.B:
            continue
        if any(st.op(x) not in (0, 1, 2, 3, 4, 6, 8, 9, 30, 31, 39, 42) for x in st.subtree(n)):
            continue
        seen.add(n)
        W = lvl.chain_matrix(st.img, st.chain(n))
        pos = [float(W[3][0]), float(W[3][1]), float(W[3][2])]
        heading = math.degrees(math.atan2(W[0][1], W[0][0]))
        out.append((n - lvl.B, n, pos, heading))
        if len(out) >= count:
            break
    return out


@unittest.skipUnless((DISC / "LVL" / "CENTRAL.NGP").is_file(), "disc/LVL/CENTRAL.NGP required")
class StageMapConverterTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.st = lvl.Stage("CENTRAL", str(DISC))
        cls.base_hash = f"{conv.fnv1a_64(bytes(cls.st.img.d)):016x}"
        cls.handles = find_central_handles(cls.st, 4)
        assert len(cls.handles) == 4
        cls.pups = lvl.read_pup(str(DISC / "PTS" / "CENTRAL.PUP"))
        assert len(cls.pups) >= 2

    def _write_legacy(self, root: Path, stage_id: str, edits: list, base_hash: str = None, with_photo: bool = False) -> Path:
        d = root / "stages" / stage_id
        d.mkdir(parents=True, exist_ok=True)
        doc = {
            "name": "MY CENTRAL",
            "base": "CENTRAL",
            "baseHash": base_hash or self.base_hash,
            "edits": edits,
        }
        (d / "stage.json").write_text(json.dumps(doc), encoding="utf-8")
        if with_photo:
            (d / "photo.png").write_bytes(b"\x89PNG\r\n\x1a\nFAKE")
        return d

    def test_converts_custom_stage_moves_turns_deletes_copies_and_powerups(self):
        (o0, h0, p0, hd0), (o1, h1, p1, hd1), (o2, h2, p2, hd2), (o3, h3, p3, hd3) = self.handles
        pup0 = self.pups[0]
        pup1 = self.pups[1]
        edits = [
            {"node": f"0x{o0:x}", "move": [p0[0] + 100.0, p0[1] - 50.0, p0[2]], "turn": 90.0},
            {"node": f"0x{o1:x}", "remove": True},
            {"node": f"0x{o2:x}", "remove": True},
            {"copy": f"0x{o2:x}", "at": [p2[0] + 200.0, p2[1], p2[2]], "turn": 45.0},
            {"copy": f"0x{o3:x}", "at": [p3[0] - 150.0, p3[1] + 50.0, p3[2]]},
            {"powerup": 0, "from": pup0["pos"], "at": [pup0["pos"][0] + 25.0, pup0["pos"][1], pup0["pos"][2]]},
            {"addpowerup": 1, "from": pup1["pos"], "at": [pup1["pos"][0] - 40.0, pup1["pos"][1] + 10.0, pup1["pos"][2]]},
        ]
        with tempfile.TemporaryDirectory() as tmp:
            tmp_p = Path(tmp)
            src_dir = self._write_legacy(tmp_p / "in", "mycity", edits, with_photo=True)
            out_mod = tmp_p / "out_mod"
            res = conv.convert_stagemap(src_dir, out_mod, disc=DISC, narrator="MIDTOWN", random_pool=True)

            self.assertEqual(res["stage_id"], "MYCITY")
            self.assertEqual(res["entries"], 4)
            self.assertEqual(res["copies"], 2)
            self.assertEqual(res["deletes"], 2)
            self.assertEqual(res["powerup_moves"], 1)
            self.assertEqual(res["powerup_adds"], 1)
            self.assertEqual(res["warnings"], [])

            # Upstream custom-stage stage.json
            stage_desc = json.loads((out_mod / "stages" / "mycity" / "stage.json").read_text(encoding="utf-8"))
            self.assertEqual(stage_desc, {
                "id": "MYCITY",
                "name": "MY CENTRAL",
                "base": "CENTRAL",
                "narrator": "MIDTOWN",
                "random": True,
            })
            self.assertTrue((out_mod / "stages" / "mycity" / "photo.png").is_file())

            # Level patch JSON matches expected semantics and applies cleanly with lvl.LevelPatch
            patch_doc = json.loads((out_mod / "levels" / "MYCITY.json").read_text(encoding="utf-8"))
            self.assertEqual(patch_doc["stage"], "MYCITY")
            objs = patch_doc["objects"]
            self.assertEqual(len(objs), 4)
            self.assertEqual(objs[0]["handle"], f"0x{h0:x}")
            self.assertAlmostEqual(objs[0]["pos"][0], p0[0] + 100.0, places=3)
            self.assertAlmostEqual(objs[0]["heading"], conv.norm_angle(hd0 + 90.0), places=3)
            self.assertTrue(objs[1]["delete"])
            # Removed + copied piece keeps both copies and delete: true (copy runs before erase)
            self.assertTrue(objs[2]["delete"])
            self.assertEqual(len(objs[2]["copies"]), 1)
            self.assertAlmostEqual(objs[2]["copies"][0]["heading"], conv.norm_angle(hd2 + 45.0), places=3)
            # Copy-only piece emits handle + from + copies without delete/pos
            self.assertNotIn("delete", objs[3])
            self.assertNotIn("pos", objs[3])
            self.assertEqual(len(objs[3]["copies"]), 1)
            self.assertNotIn("heading", objs[3]["copies"][0])

            # Apply converted patch directly to real CENTRAL.NGP via lvl.LevelPatch
            st_fresh = lvl.Stage("CENTRAL", str(DISC))
            lp = lvl.LevelPatch(st_fresh)
            lp.apply(patch_doc)
            self.assertFalse(any("skipped" in line for line in lp.log), lp.log)
            self.assertEqual(lp.stats["moved"], 1)
            self.assertEqual(lp.stats["deleted"], 2)
            self.assertEqual(lp.stats["copies"], 2)

            # Converted .PUP round-trips with moved point 0 and appended clone of point 1
            out_pup = out_mod / "stages" / "mycity" / "MYCITY.PUP"
            self.assertTrue(out_pup.is_file())
            pts_after = lvl.read_pup(str(out_pup))
            self.assertEqual(len(pts_after), len(self.pups) + 1)
            self.assertAlmostEqual(pts_after[0]["pos"][0], pup0["pos"][0] + 25.0, places=3)
            self.assertEqual(pts_after[-1]["type"], pup1["type"])
            self.assertAlmostEqual(pts_after[-1]["pos"][0], pup1["pos"][0] - 40.0, places=3)
            self.assertAlmostEqual(pts_after[-1]["pos"][1], pup1["pos"][1] + 10.0, places=3)

    def test_stock_mode_writes_base_level_json_and_pts_pup(self):
        (o0, h0, p0, _), *_ = self.handles
        pup0 = self.pups[0]
        edits = [
            {"node": f"0x{o0:x}", "move": [p0[0] + 50.0, p0[1], p0[2]]},
            {"powerup": 0, "from": pup0["pos"], "at": [pup0["pos"][0], pup0["pos"][1] + 20.0, pup0["pos"][2]]},
        ]
        with tempfile.TemporaryDirectory() as tmp:
            tmp_p = Path(tmp)
            src_dir = self._write_legacy(tmp_p / "in", "mycity", edits)
            out_mod = tmp_p / "out_mod"
            res = conv.convert_stagemap(src_dir / "stage.json", out_mod, disc=DISC, stock=True)
            self.assertEqual(res["stage_id"], "CENTRAL")
            self.assertIsNone(res["stage_json_path"])
            self.assertTrue((out_mod / "levels" / "CENTRAL.json").is_file())
            self.assertTrue((out_mod / "PTS" / "CENTRAL.PUP").is_file())

    def test_refuses_mismatched_basehash_unless_ignored(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_p = Path(tmp)
            src_dir = self._write_legacy(tmp_p / "in", "badhash", [], base_hash="0000000000000000")
            with self.assertRaises(ValueError):
                conv.convert_stagemap(src_dir, tmp_p / "out1", disc=DISC)
            res = conv.convert_stagemap(src_dir, tmp_p / "out2", disc=DISC, ignore_hash=True)
            self.assertEqual(len(res["warnings"]), 1)
            self.assertIn("baseHash mismatch", res["warnings"][0])

    def test_refuses_upstream_stage_json_as_legacy_input(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "stage.json"
            p.write_text(json.dumps({"id": "MYCITY", "name": "MY CITY", "base": "CENTRAL"}), encoding="utf-8")
            with self.assertRaises(ValueError):
                conv.convert_stagemap(p, Path(tmp) / "out", disc=DISC)


if __name__ == "__main__":
    unittest.main()
