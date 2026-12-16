#!/usr/bin/env python3
# ABOUTME: Tests for tools/ngpgraft.py: grafts Robo-47's special parts into a copy of Togera's LIZARD0 files read from the user's ISO
# ABOUTME: (runtime/.wotm_iso; skipped without it), checks the new ids, the textures and that a second run changes nothing.
import os
import shutil
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import ngp  # noqa: E402
import ngpgraft  # noqa: E402
import tex  # noqa: E402
from iso9660 import Iso  # noqa: E402


def iso_path():
    p = os.path.join(REPO, "runtime", ".wotm_iso")
    if not os.path.exists(p):
        return None
    with open(p) as f:
        path = f.read().strip()
    return path if os.path.exists(path) else None


def read(path):
    with open(path, "rb") as f:
        return f.read()


def node_ids(path):
    """The ids the port looks for (wotm_mods.hpp ngpNodeIds): roots and GROUPs down to 4 levels under them"""
    img = ngp.Image.load(path)
    out = []

    def walk(n, depth):
        n &= 0x0FFFFFFF
        if depth > 4 or not img.ok(n):
            return
        w = img.u32(n)
        out.append(w >> 18)
        if w & 63 == 1:
            for k in range(min(img.u16(n + 8), 512)):
                walk(img.u32(n + 0x20 + 4 * k), depth + 1)

    for r in img.roots():
        walk(r, 0)
    return out


class Graft(unittest.TestCase):
    def test_an_unknown_special_is_refused(self):
        with self.assertRaises(ngpgraft.GraftError):
            ngpgraft.graft(tempfile.gettempdir(), "congar", lambda rel: None, log=lambda *_: None)

    def test_own_ids(self):
        self.assertEqual(ngpgraft.own_id(4005), 4005 + 0x100)
        self.assertEqual(ngpgraft.own_id(0x11FF), 0x11FF + 0x80)

    @unittest.skipUnless(iso_path(), "no ISO (runtime/.wotm_iso)")
    def test_robo47_parts_go_into_a_togera_copy_once(self):
        iso = Iso(iso_path())
        work = tempfile.mkdtemp(prefix="wotm_graft_")
        try:
            files, disc = os.path.join(work, "files"), os.path.join(work, "disc")
            os.makedirs(files)
            for e in (".NGP", ".PTR", ".TEX", ".RTX"):
                iso.extract("MON/LIZARD0" + e, os.path.join(files, "LIZARD0" + e))

            def source(rel):
                out = os.path.join(disc, *rel.split("/"))
                os.makedirs(os.path.dirname(out), exist_ok=True)
                if not os.path.exists(out):
                    iso.extract(rel, out)
                return out

            before = node_ids(os.path.join(files, "LIZARD0.NGP"))
            top = max(p.texId for p in tex.parse(tex.read_file(os.path.join(files, "LIZARD0.TEX"))[0])["packets"])
            lines = []
            self.assertTrue(ngpgraft.graft(files, "robo-47", source, log=lines.append))
            after = node_ids(os.path.join(files, "LIZARD0.NGP"))
            for i in (4005 + 0x100, 0x11FF + 0x80):
                self.assertNotIn(i, before)
                self.assertIn(i, after)
            self.assertTrue(set(before) <= set(after), "nothing of the Togera is lost")
            ids = [p.texId for p in tex.parse(tex.read_file(os.path.join(files, "LIZARD0.TEX"))[0])["packets"]]
            self.assertGreater(max(ids), top, "the parts' textures come after Togera's")
            self.assertEqual(len(ids), len(set(ids)))
            self.assertTrue(any("locked reticle" in ln for ln in lines))
            data = {e: read(os.path.join(files, "LIZARD0" + e)) for e in (".NGP", ".PTR", ".TEX", ".RTX")}
            self.assertFalse(ngpgraft.graft(files, "robo-47", source, log=lambda *_: None), "a second run changes nothing")
            for e, d in data.items():
                self.assertEqual(read(os.path.join(files, "LIZARD0" + e)), d)
        finally:
            iso.close()
            shutil.rmtree(work)


if __name__ == "__main__":
    unittest.main()
