#!/usr/bin/env python3
# ABOUTME: Tests for tools/fplint.py: float self-comparisons in native/ and fast-math compiler flags in the port's build files
# ABOUTME: (CMake, the runtime patch's CMake hunks, build scripts). Run: python tools/test_fplint.py
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fplint  # noqa: E402


class SelfCompares(unittest.TestCase):
    def test_finds_equal_and_not_equal(self):
        text = "bool a = f != f;\nif (!(e == e)) bad = true;\n"
        self.assertEqual(fplint.self_compares(text), [(1, "f != f"), (2, "e == e")])

    def test_finds_members_indexes_and_calls(self):
        text = "x = p->m.v[i] != p->m.v[i];\ny = s.get() == s.get();\n"
        self.assertEqual(fplint.self_compares(text), [(1, "p->m.v[i] != p->m.v[i]"), (2, "s.get() == s.get()")])

    def test_ignores_different_operands(self):
        text = "a == b; a.x == a.y; v[i] == v[j]; ab == a; a == ab; x->a == x; f(a) == f(a);\n"
        self.assertEqual(fplint.self_compares(text), [])

    def test_ignores_comments_and_strings(self):
        text = '// f != f is a NaN test\nputs("x == x");\n'
        self.assertEqual(fplint.self_compares(text), [])

    def test_opt_out_comment(self):
        self.assertEqual(fplint.self_compares("ok = a == a;   // fplint: ok\n"), [])


class FastMathFlags(unittest.TestCase):
    def test_finds_each_flag(self):
        for flag in ("/fp:fast", "-ffast-math", "-Ofast", "-funsafe-math-optimizations", "-ffinite-math-only",
                     "-fno-honor-nans", "-ffp-model=fast", "-ffp-model=aggressive", "-ffp-contract=fast",
                     "-ffp-contract=on", "/fp:contract", "-fassociative-math", "-freciprocal-math"):
            with self.subTest(flag=flag):
                self.assertEqual(fplint.fast_math_flags("target_compile_options(t PRIVATE /O2 %s)\n" % flag), [(1, flag)])

    def test_strict_flags_pass(self):
        text = "set(o /fp:precise /fp:strict -ffp-contract=off -fno-fast-math -ffp-model=precise -fno-finite-math-only)\n"
        self.assertEqual(fplint.fast_math_flags(text), [])

    def test_ignores_comments(self):
        text = "# MSVC /fp:fast contracts a*b+c\nset(x /O2) # not -ffast-math\n"
        self.assertEqual(fplint.fast_math_flags(text), [])

    def test_batch_comments(self):
        text = "REM /fp:fast here\n:: -ffast-math there\ncl /O2 /fp:fast x.cpp\n"
        self.assertEqual(fplint.fast_math_flags(text, batch=True), [(3, "/fp:fast")])


PATCH = """diff --git a/ps2xRuntime/cmake/ReleaseMode.cmake b/ps2xRuntime/cmake/ReleaseMode.cmake
--- a/ps2xRuntime/cmake/ReleaseMode.cmake
+++ b/ps2xRuntime/cmake/ReleaseMode.cmake
@@ -1,3 +1,3 @@
     /O2
-    /fp:fast # fast math
+    /fp:precise # each operation rounded on its own
     /Oi /fp:fast
diff --git a/ps2xRuntime/src/lib/ps2_runtime.cpp b/ps2xRuntime/src/lib/ps2_runtime.cpp
--- a/ps2xRuntime/src/lib/ps2_runtime.cpp
+++ b/ps2xRuntime/src/lib/ps2_runtime.cpp
@@ -1,1 +1,2 @@
+// built with /fp:fast elsewhere
+int a = 1;
diff --git a/ps2xRuntime/CMakeLists.txt b/ps2xRuntime/CMakeLists.txt
--- a/ps2xRuntime/CMakeLists.txt
+++ b/ps2xRuntime/CMakeLists.txt
@@ -1,1 +1,2 @@
+target_compile_options(x PRIVATE -ffast-math)
"""


class PatchHunks(unittest.TestCase):
    def test_reads_kept_lines_of_cmake_files_only(self):
        # the removed line and the C++ file's comment are not flagged; the kept context line and the added CMake line are
        self.assertEqual(fplint.patch_fast_math_flags(PATCH), [
            ("ps2xRuntime/cmake/ReleaseMode.cmake", 8, "/fp:fast"),
            ("ps2xRuntime/CMakeLists.txt", 19, "-ffast-math"),
        ])


class Findings(unittest.TestCase):
    def make(self, files):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        for rel, text in files.items():
            p = root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(text)
        return root

    def test_clean_tree(self):
        root = self.make({
            "native/a.hpp": "bool n = std::isnan(f);\n",
            "native/tests/CMakeLists.txt": "target_compile_options(t PRIVATE /fp:precise)\n",
            "tools/runtime_patch/wotm-runtime.patch": "",
            "tools/build_x.sh": "cc -O2 -ffp-contract=off -fno-fast-math x.c\n",
        })
        self.assertEqual(fplint.findings(root), [])

    def test_reports_every_kind(self):
        root = self.make({
            "native/runtime/b.inc": "if (x != x) return;\n",
            "native/net/CMakeLists.txt": "add_compile_options(-ffast-math)\n",
            "tools/runtime_patch/wotm-runtime.patch": PATCH,
            "tools/build_y.bat": "cl /fp:fast y.cpp\n",
            "build_z.sh": "clang -Ofast z.c\n",
        })
        got = sorted((f["file"], f["line"]) for f in fplint.findings(root))
        self.assertEqual(got, [
            ("build_z.sh", 1),
            ("native/net/CMakeLists.txt", 1),
            ("native/runtime/b.inc", 1),
            ("tools/build_y.bat", 1),
            ("tools/runtime_patch/wotm-runtime.patch", 8),
            ("tools/runtime_patch/wotm-runtime.patch", 19),
        ])

    def test_skips_third_party_and_decomp_build(self):
        # native/third_party is vendored code; tools/wsl and config/ build the PS2 decompilation with ee-gcc, not the port
        root = self.make({
            "native/third_party/lib/x.h": "bool n = v != v;\n",
            "native/third_party/lib/CMakeLists.txt": "add_compile_options(-ffast-math)\n",
            "tools/wsl/build.sh": "ee-gcc -ffast-math a.c\n",
            "config/tu_flags.txt": "game/Ai -ffast-math\n",
        })
        self.assertEqual(fplint.findings(root), [])

    def test_this_repo_is_clean(self):
        self.assertEqual(fplint.findings(fplint.ROOT), [])


if __name__ == "__main__":
    unittest.main()
