# ABOUTME: Tests tools/d8_sites.py: its dataflow finds the slot remap sites in made-up instruction snippets, and (when the translated
# ABOUTME: game is present) the scan of recomp/retail still equals config/d8_sites.csv, so a lost or a new site fails.
import os
import subprocess
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import d8_sites  # noqa: E402

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "d8_sites.py")
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def sites(*lines):
    """The sites of a function written as 'op operands' lines, one instruction each, at 0x1000 + 4 * line"""
    text = "\n".join(f"// 0x{0x1000 + 4 * i:x}: 0x00000000  {line}" for i, line in enumerate(lines))
    return d8_sites.scan_function(d8_sites.parse_text(text))


STRIDE = ("lui         $v0, 0x1", "addiu       $v0, $v0, 0x1190")


class Scan(unittest.TestCase):
    def test_this_plus_index_times_stride_is_a_value_site(self):
        found = sites(*STRIDE,
                      "mult        $v1, $a1, $v0",
                      "addu        $v1, $a0, $v1",
                      "addiu       $v1, $v1, 0xB80")
        self.assertEqual(found, [(0x100C, "S", 0)])

    def test_a_pointer_stepped_by_the_stride_is_a_value_site_with_its_field(self):
        found = sites("addiu       $s0, $a0, 0xB80",
                      *STRIDE,
                      "addu        $s0, $s0, $v0")
        self.assertEqual(found, [(0x100C, "S", 0xB80)])

    def test_the_stride_constant_is_not_a_loop_counter(self):
        found = sites(*STRIDE,
                      "addu        $s0, $a0, $v0")
        self.assertEqual(found, [(0x1008, "S", 0)])

    def test_m_monsters_indexed_through_a_loaded_game_pointer_is_an_address_site(self):
        found = sites("daddu       $s2, $zero, $zero",
                      "lui         $s4, 0x12",
                      "lw          $v0, 0x10($gp)",
                      "sll         $v1, $s2, 2",
                      "addu        $v0, $v0, $s4",
                      "addu        $v0, $v0, $v1",
                      "lw          $s1, 0x390($v0)",
                      "addiu       $s2, $s2, 0x1")
        self.assertEqual(found, [(0x1018, "M", 0)])

    def test_m_slot_interactive_indexed_from_this_is_an_address_site(self):
        found = sites("sll         $v1, $a1, 2",
                      "lui         $v0, 0x12",
                      "addu        $v0, $a0, $v0",
                      "addu        $v0, $v0, $v1",
                      "sw          $a2, 0x3FC($v0)")
        self.assertEqual(found, [(0x1010, "I", 0)])

    def test_a_scalar_field_after_the_arrays_is_no_site(self):
        found = sites("lui         $v1, 0x12",
                      "addu        $a1, $a0, $v1",
                      "lw          $v0, 0x3C8($a1)",
                      "lw          $v0, 0x3D8($a1)")
        self.assertEqual(found, [])

    def test_a_fixed_entry_of_m_monsters_is_no_site(self):
        found = sites("lui         $v1, 0x12",
                      "addu        $a1, $a0, $v1",
                      "lw          $v0, 0x380($a1)")
        self.assertEqual(found, [])


class Drift(unittest.TestCase):
    def test_the_scan_of_the_translated_game_equals_the_list(self):
        done = subprocess.run([sys.executable, TOOL, "--check"], capture_output=True, text=True, cwd=REPO)
        self.assertEqual(done.returncode, 0, "the remap sites changed; review and run tools/d8_sites.py --write:\n" + done.stdout + done.stderr)


if __name__ == "__main__":
    unittest.main()
