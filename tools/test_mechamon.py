#!/usr/bin/env python3
# ABOUTME: Tests for tools/mechamon.py: builds the Mecha monster files from the user's ISO (runtime/.wotm_iso; skipped without it) and
# ABOUTME: checks the root, the instance ids the port looks for, the animation ids, the textures and the .PTR.
import contextlib
import io
import json
import os
import shutil
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import mechamon  # noqa: E402
import ngp  # noqa: E402
import ngpparts  # noqa: E402
import tex  # noqa: E402


def iso_path():
    p = os.path.join(REPO, "runtime", ".wotm_iso")
    if not os.path.exists(p):
        return None
    with open(p) as f:
        path = f.read().strip()
    return path if os.path.exists(path) else None


class Mecha(unittest.TestCase):
    def test_animation_map_targets_the_monster_slots(self):
        self.assertEqual(mechamon.ANIM_MAP[4], 160)   # get ready, fire, end of the laser -> the special
        self.assertEqual(mechamon.ANIM_MAP[6], 161)
        self.assertEqual(mechamon.ANIM_MAP[5], 162)
        self.assertEqual(mechamon.ANIM_MAP[10], 120)  # power down -> death: without it the round never ends
        self.assertEqual(len(set(mechamon.ANIM_MAP.values())), len(mechamon.ANIM_MAP))

    def test_refuses_the_repo_mods_folder(self):
        # web/builtin_mods and tools/web_mods.py ship every file of a repo mod: the generated game files must never land there
        for d in (os.path.join(REPO, "mods"), os.path.join(REPO, "mods", "x", "..")):
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                self.assertEqual(mechamon.main([d, "--disc", "/nonexistent"]), 1)
            self.assertIn("the repo's mods", err.getvalue())

    def test_monster_json_is_a_jelly_based_mecha(self):
        j = mechamon.MONSTER_JSON
        self.assertEqual((j["id"], j["base"], j["files"], j["kind"]), ("mecha", "jelly", True, "mecha"))

    @unittest.skipUnless(iso_path(), "no ISO (runtime/.wotm_iso)")
    def test_build_from_the_iso(self):
        work = tempfile.mkdtemp(prefix="wotm_mecha_")
        try:
            lines = []
            with tempfile.TemporaryDirectory(prefix="mecha_src_") as src:
                mon = mechamon.write_mod(work, ngpparts.iso_source(iso_path(), src), log=lines.append)
            self.assertEqual(mon, os.path.join(work, "Mecha", "monsters", "mecha"))
            with open(os.path.join(mon, "monster.json")) as f:
                self.assertEqual(json.load(f), mechamon.MONSTER_JSON)
            out = os.path.join(mon, "files")
            img = ngp.Image.load(os.path.join(out, "MECHA.NGP"))
            roots = img.roots()
            r0 = roots[0] & 0x0FFFFFFF
            self.assertEqual(img.u32(r0) & 63, 1)          # root 0 stays the type's GROUP...
            self.assertEqual(img.u16(r0 + 8), 1)           # ...with one child: the Mecha's instance
            main = img.u32(r0 + 0x20) & 0x0FFFFFFF
            self.assertEqual(img.u32(main) >> 18, mechamon.TYPE)
            ids = {img.u32(n) >> 18 for n in ngpparts.subtree(img, main)}
            for i in (mechamon.TYPE + 0x18, mechamon.TYPE + 0x19, 0x80B, 0x802, 0x803, 0x808):   # shield, laser, laser tip, claws
                self.assertIn(i, ids)
            for i in range(0x27A6, 0x27AB):   # the stage's ids are gone (finalBoss.addEpNode would take the parts)
                self.assertNotIn(i, ids)
            mgr = roots[3] & 0x0FFFFFFF
            self.assertEqual(img.u32(mgr) & 63, 7)
            self.assertIn(main, [img.u32(mgr + 8 + 4 * k) & 0x0FFFFFFF for k in range(img.u32(mgr + 4))])
            packets = tex.parse(tex.read_file(os.path.join(out, "MECHA.TEX"))[0])["packets"]
            tex_ids = [p.texId for p in packets]
            self.assertEqual(len(tex_ids), len(set(tex_ids)))
            self.assertLessEqual(os.path.getsize(os.path.join(out, "MECHA.PTR")), 0x30D40)
            self.assertTrue(any(ln.startswith("MECHA.NGP") for ln in lines))
        finally:
            shutil.rmtree(work)


if __name__ == "__main__":
    unittest.main()
