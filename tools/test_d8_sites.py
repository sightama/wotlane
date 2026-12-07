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

    def test_a_pointer_stepped_down_by_the_stride_is_a_value_site(self):
        found = sites("addiu       $s0, $a0, 0xB80",
                      "lui         $s2, 0xFFFE",
                      "ori         $s2, $s2, 0xEE70",
                      "addu        $s0, $s0, $s2")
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
                      "addiu       $s2, $s2, 0x1",
                      "bnez        $s1, . + 4 + (-0x6 << 2)",
                      "nop")
        self.assertEqual(found, [(0x1018, "M", 0)])

    def test_a_counter_without_a_loop_is_a_fixed_entry(self):
        found = sites("daddu       $s2, $zero, $zero",
                      "lui         $s4, 0x12",
                      "lw          $v0, 0x10($gp)",
                      "sll         $v1, $s2, 2",
                      "addu        $v0, $v0, $s4",
                      "addu        $v0, $v0, $v1",
                      "lw          $s1, 0x390($v0)",
                      "addiu       $s2, $s2, 0x1")
        self.assertEqual(found, [])

    def test_an_index_spilled_to_the_stack_and_reloaded_is_still_an_index(self):
        found = sites("daddu       $s2, $a0, $zero",
                      "sll         $v0, $a1, 2",
                      "sw          $v0, 0xC($sp)",
                      "jal         func_100000",
                      "nop",
                      "lw          $a2, 0xC($sp)",
                      "lui         $v0, 0x12",
                      "addu        $s2, $s2, $v0",
                      "addu        $v0, $s2, $a2",
                      "sw          $s3, 0x390($v0)")
        self.assertEqual(found, [(0x1024, "M", 0)])

    def test_a_stride_clobbered_only_on_a_path_that_returns_still_steps_the_slots(self):
        found = sites("addiu       $s0, $a0, 0xB80",
                      *STRIDE,
                      "bnez        $a1, . + 4 + (0x4 << 2)",
                      "nop",
                      "lw          $v0, 0x0($a2)",
                      "jr          $ra",
                      "nop",
                      "addu        $s0, $s0, $v0")
        self.assertEqual(found, [(0x1020, "S", 0xB80)])

    def test_a_likely_branch_runs_its_delay_slot_only_when_taken(self):
        found = sites("addiu       $s0, $a0, 0xB80",
                      *STRIDE,
                      "beqzl       $a1, . + 4 + (0x2 << 2)",
                      "lw          $v0, 0x0($a2)",
                      "addu        $s0, $s0, $v0",
                      "jr          $ra",
                      "nop")
        self.assertEqual(found, [(0x1014, "S", 0xB80)])

    def test_moves_carry_a_slot_pointer(self):
        for move in ("por         $s1, $s0, $zero", "or          $s1, $s0, $zero", "move        $s1, $s0", "movn        $s1, $s0, $a1",
                     "add         $s1, $s0, $zero", "addi        $s1, $s0, 0x0"):
            with self.subTest(move=move):
                found = sites("addiu       $s0, $a0, 0xB80",
                              move,
                              *STRIDE,
                              "addu        $s1, $s1, $v0")
                self.assertEqual(found, [(0x1010, "S", 0xB80)])

    def test_a_sign_extension_keeps_an_index(self):
        found = sites("lw          $v1, 0x10($gp)",
                      "dsll32      $v1, $v1, 0",
                      "dsra32      $v1, $v1, 0",
                      "sll         $v1, $v1, 2",
                      "lui         $v0, 0x12",
                      "addu        $v0, $a0, $v0",
                      "addu        $v0, $v0, $v1",
                      "lw          $v0, 0x380($v0)")
        self.assertEqual(found, [(0x101C, "M", 0)])

    def test_a_nop_delay_slot_the_translator_leaves_out_runs_nothing(self):
        text = "\n".join([
            "// 0x1000: 0x00000000  addiu       $s0, $a0, 0xB80",
            "// 0x1004: 0x00000000  lui         $v0, 0x1",
            "// 0x1008: 0x00000000  addiu       $v0, $v0, 0x1190",
            "// 0x100c: 0x00000000  beqz        $a1, . + 4 + (0x4 << 2)",
            "// 0x1014: 0x00000000  lw          $v0, 0x0($a2)",
            "// 0x1018: 0x00000000  jr          $ra",
            "// 0x1020: 0x00000000  addu        $s0, $s0, $v0"])
        self.assertEqual(d8_sites.scan_text(text), [(0x1020, "S", 0xB80)])

    def test_a_call_clobbers_a_temporary_holding_the_stride(self):
        found = sites("addiu       $s0, $a0, 0xB80",
                      "lui         $t0, 0x1",
                      "addiu       $t0, $t0, 0x1190",
                      "jal         func_100000",
                      "nop",
                      "addu        $s0, $s0, $t0")
        self.assertEqual(found, [])

    def test_a_site_reached_with_two_fields_fails_the_scan(self):
        with self.assertRaises(ValueError):
            sites(*STRIDE,
                  "bnez        $a2, . + 4 + (0x3 << 2)",
                  "addiu       $s0, $a0, 0x10",
                  "addiu       $s0, $s0, 0xB70",
                  "b           . + 4 + (0x2 << 2)",
                  "addu        $s1, $s0, $v0",
                  "nop",
                  "jr          $ra",
                  "nop")

    def test_a_jump_through_a_register_with_no_cases_is_reported(self):
        text = "\n".join([
            "// 0x1000: 0x00000000  jr          $a3",
            "// 0x1004: 0x00000000  jr          $v0",
            "        switch (jumpTarget) {",
            "            case 0x1010u: goto label_1010;",
            "            default: break;",
            "        }",
            "// 0x1008: 0x00000000  jr          $ra"])
        self.assertEqual(d8_sites.unresolved_jumps(text), [0x1000])

    def test_a_jump_table_reaches_its_cases(self):
        text = "\n".join([
            "// 0x1000: 0x00000000  addiu       $s0, $a0, 0xB80",
            "// 0x1004: 0x00000000  lui         $v0, 0x1",
            "// 0x1008: 0x00000000  addiu       $v0, $v0, 0x1190",
            "// 0x100c: 0x00000000  jr          $a3",
            "        switch (jumpTarget) {",
            "            case 0x1018u: goto label_1018;",
            "            default: break;",
            "        }",
            "// 0x1010: 0x00000000  nop",
            "// 0x1014: 0x00000000  lw          $v0, 0x0($a2)",
            "// 0x1018: 0x00000000  addu        $s0, $s0, $v0"])
        self.assertEqual(d8_sites.scan_text(text), [(0x1018, "S", 0xB80)])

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


GAME, STRIDE_BYTES = 0x2B35A0, 0x11190
SLOT0 = GAME + 0xB80


def moved(v, windows):
    """What the translated code does at a site: the first window holding v moves it (32-bit wrap)"""
    for lo, span, delta in windows:
        if (v - lo) & 0xFFFFFFFF < span:
            return (v + delta) & 0xFFFFFFFF
    return v


class Windows(unittest.TestCase):
    def setUp(self):
        self.table = d8_sites.read_table()

    def test_the_table_comes_from_the_native_header(self):
        self.assertEqual(self.table.monsters, self.table.slots + 8 * STRIDE_BYTES)
        self.assertEqual(self.table.interactives, self.table.monsters + 0x20)
        self.assertGreaterEqual(self.table.slots, 0x4000000, "above the 64 MB layout")

    def test_a_slot_past_15_moves_onto_the_table_with_its_field(self):
        t = self.table
        for k in (0, 0xB80, 0xBBC):
            w = d8_sites.windows("S", k, t)
            with self.subTest(k=k):
                self.assertEqual(moved(GAME + k + 16 * STRIDE_BYTES, w), t.slots + k - 0xB80)
                self.assertEqual(moved(GAME + k + 23 * STRIDE_BYTES, w), t.slots + k - 0xB80 + 7 * STRIDE_BYTES)
                self.assertEqual(moved(GAME + k + 15 * STRIDE_BYTES, w), GAME + k + 15 * STRIDE_BYTES, "slot 15 stays")
                self.assertEqual(moved(GAME + k + 24 * STRIDE_BYTES, w), GAME + k + 24 * STRIDE_BYTES, "past 23 stays")

    def test_a_step_down_from_the_tables_first_slot_lands_on_slot_15(self):
        w = d8_sites.windows("S", 0xB80, self.table)
        self.assertEqual(moved(self.table.slots - STRIDE_BYTES, w), SLOT0 + 15 * STRIDE_BYTES)
        self.assertEqual(moved(self.table.slots, w), self.table.slots, "a pointer already on the table stays")

    def test_entries_16_to_23_of_the_arrays_move_onto_the_table(self):
        t = self.table
        m, i = d8_sites.windows("M", 0, t), d8_sites.windows("I", 0, t)
        self.assertEqual(moved(GAME + 0x120380 + 4 * 16, m), t.monsters)
        self.assertEqual(moved(GAME + 0x120380 + 4 * 23, m), t.monsters + 4 * 7)
        self.assertEqual(moved(GAME + 0x120380 + 4 * 15, m), GAME + 0x120380 + 4 * 15)
        self.assertEqual(moved(GAME + 0x1203FC + 4 * 16, i), t.interactives)
        self.assertEqual(moved(GAME + 0x1203FC + 4 * 24, i), GAME + 0x1203FC + 4 * 24)

    def test_the_toml_lists_each_site_with_its_windows(self):
        text = d8_sites.remap_toml([("AddMonster", 0x13784C, "S", 0xB80), ("AddMonster", 0x137888, "I", 0)], self.table)
        self.assertEqual(text.count("[[remap]]"), 2)
        self.assertIn("address = 0x13784C", text)
        lo, span, delta = d8_sites.windows("I", 0, self.table)[0]
        self.assertIn(f"windows = [[0x{lo:X}, 0x{span:X}, 0x{delta:X}]]", text)


class Drift(unittest.TestCase):
    def test_the_scan_of_the_translated_game_equals_the_list(self):
        if not os.path.isfile(os.path.join(REPO, "recomp", "retail", "register_functions.cpp")):
            self.skipTest("no translated game in recomp/retail (game code, not in the repo)")
        done = subprocess.run([sys.executable, TOOL, "--check"], capture_output=True, text=True, cwd=REPO)
        self.assertEqual(done.returncode, 0, "the remap sites changed; review and run tools/d8_sites.py --write:\n" + done.stdout + done.stderr)


if __name__ == "__main__":
    unittest.main()
