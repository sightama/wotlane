# ABOUTME: Tests tools/bigmap_sites.py: the scan finds the instructions that form an address in a super map table from made-up
# ABOUTME: snippets, the windows move each table onto its place in native/wotm_bigmap.hpp, and (with the translated game) the list holds.
import os
import subprocess
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bigmap_sites  # noqa: E402

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "bigmap_sites.py")
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TABLES = [bigmap_sites.Table("interactives", 0x7D3620, 0x1000, 0x7E01000, 0x2000),
          bigmap_sites.Table("pedgroups", 0x7CFFB0, 0x50, 0x7E05000, 0x100)]


STAGE = bigmap_sites.Table("stage", 0xA00000, 1, 0x4000000, 1, gate="g_wotmBigStage",
                           lui_functions={"LoadLevelDB__5Shell"})


def scan(*lines, function="f", tables=TABLES):
    """The hits of a function written as 'op operands' lines, one instruction each, at 0x1000 + 4 * line"""
    text = "\n".join(f"// 0x{0x1000 + 4 * i:x}: 0x00000000  {line}" for i, line in enumerate(lines))
    return [(addr, table, kind) for addr, table, kind, _ in bigmap_sites.scan_text(text, tables, function)]


class Scan(unittest.TestCase):
    def test_lui_addiu_of_a_table_base_is_a_value_site(self):
        self.assertEqual(scan("lui         $v1, 0x7D", "addiu       $v1, $v1, 0x3620"), [(0x1004, "interactives", "V")])

    def test_a_negative_offset_reaches_a_table_under_the_lui(self):
        self.assertEqual(scan("lui         $v0, 0x7D", "addiu       $s2, $v0, -0x50"), [(0x1004, "pedgroups", "V")])

    def test_a_load_through_the_lui_is_an_address_site(self):
        self.assertEqual(scan("lui         $v1, 0x7D", "lw          $v0, 0x3620($v1)"), [(0x1004, "interactives", "A")])

    def test_an_index_added_to_the_lui_keeps_its_table_for_the_access(self):
        # texInfo[id].field as the compiler folds it: lui hi, sll id, addu, lw lo+field(reg)
        self.assertEqual(scan("lui         $v1, 0x7D", "sll         $v0, $a0, 2", "addu        $v0, $v0, $v1",
                              "lw          $a1, 0x3620($v0)"), [(0x100C, "interactives", "A")])
        self.assertEqual(scan("lui         $v1, 0x7D", "sll         $v0, $a0, 2", "addu        $v0, $v1, $v0",
                              "sh          $a1, 0x3622($v0)"), [(0x100C, "interactives", "?")])

    def test_an_index_added_to_the_index_register_is_still_indexed(self):
        self.assertEqual(scan("lui         $v1, 0x7D", "addu        $v0, $a0, $v1", "addu        $v0, $v0, $a2",
                              "sw          $a1, 0x3620($v0)"), [(0x100C, "interactives", "A")])

    def test_a_lui_in_a_delay_slot_reaches_the_branch_target(self):
        # texmGetTextureAddrs: bnez with lui in its delay slot; the fall-through overwrites the register, the target uses it
        self.assertEqual(scan("bnez        $t2, . + 4 + (0x4 << 2)",
                              "lui         $v1, 0x7D (Delay Slot)",
                              "lui         $v1, 0x70",
                              "b           . + 4 + (0x2 << 2)",
                              "nop (Delay Slot)",
                              "addiu       $v1, $v1, 0x3620"), [(0x1014, "interactives", "V")])

    def test_a_register_move_carries_the_lui(self):
        # texmFindVramSpace: daddu $t4, $v0, $zero right after the lui, then addiu on $t4 forms the base
        self.assertEqual(scan("lui         $v0, 0x7D", "daddu       $t4, $v0, $zero", "lui         $v0, 0x70",
                              "addiu       $a1, $t4, 0x3620"), [(0x100C, "interactives", "V")])

    def test_a_lui_spilled_to_the_stack_comes_back_with_its_reload(self):
        self.assertEqual(scan("lui         $t4, 0x7D", "sq          $t4, 0x40($sp)", "jal         func_1471E0", "nop (Delay Slot)",
                              "lq          $t4, 0x40($sp)", "addiu       $a1, $t4, 0x3620"), [(0x1014, "interactives", "V")])

    def test_a_call_leaves_the_caller_saved_registers_unknown(self):
        self.assertEqual(scan("lui         $v0, 0x7D", "jal         func_1471E0", "nop (Delay Slot)", "lw          $v1, 0x3620($v0)"), [])
        self.assertEqual(scan("lui         $s0, 0x7D", "jal         func_1471E0", "nop (Delay Slot)", "lw          $v1, 0x3620($s0)"),
                         [(0x100C, "interactives", "A")])

    def test_a_register_written_after_the_lui_no_longer_holds_it(self):
        self.assertEqual(scan("lui         $v1, 0x7D", "daddu       $v1, $a0, $zero", "addiu       $v1, $v1, 0x3620"), [])

    def test_a_store_does_not_overwrite_its_first_register(self):
        self.assertEqual(scan("lui         $v1, 0x7D", "sw          $v1, 0x0($sp)", "addiu       $v1, $v1, 0x3620"),
                         [(0x1008, "interactives", "V")])

    def test_addresses_outside_every_table_are_not_sites(self):
        self.assertEqual(scan("lui         $v1, 0x7D", "addiu       $v1, $v1, 0x4620", "lui         $a0, 0x7D",
                              "addiu       $a0, $a0, -0x51"), [])

    def test_the_stage_base_is_a_lui_site_only_in_the_stage_loaders(self):
        self.assertEqual(scan("lui         $a1, 0xA0", function="LoadLevelDB__5Shell", tables=[STAGE]), [(0x1000, "stage", "U")])
        self.assertEqual(scan("lui         $a1, 0xA0", function="LoadUserintDB__5Shell", tables=[STAGE]), [])   # the menus stay put
        self.assertEqual(scan("lui         $a1, 0xA1", function="LoadLevelDB__5Shell", tables=[STAGE]), [])

    def test_an_instruction_the_recompiler_cannot_move_is_reported_as_such(self):
        self.assertEqual(scan("lui         $v1, 0x7D", "lh          $v0, 0x3620($v1)"), [(0x1004, "interactives", "?")])


class Windows(unittest.TestCase):
    def test_a_value_site_moves_the_retail_table_and_an_address_site_the_whole_moved_one(self):
        t = TABLES[0]
        self.assertEqual(bigmap_sites.window("V", t), (0x7D3620, 0x1000, 0x7E01000 - 0x7D3620))
        self.assertEqual(bigmap_sites.window("A", t), (0x7D3620, 0x2000, 0x7E01000 - 0x7D3620))

    def test_the_toml_runs_every_site_under_the_big_map_gate(self):
        toml = bigmap_sites.remap_toml([("init__12Interactives", 0x147168, "interactives", "V")], TABLES)
        self.assertIn('[[remap]]  # init__12Interactives interactives V\naddress = 0x147168\ngate = "g_wotmBigMap"\n'
                      'windows = [[0x7D3620, 0x1000, 0x762D9E0]]\n', toml)

    def test_the_stage_site_runs_under_its_own_gate(self):
        toml = bigmap_sites.remap_toml([("LoadLevelDB__5Shell", 0x1A9B98, "stage", "U")], [STAGE])
        self.assertIn('address = 0x1A9B98\ngate = "g_wotmBigStage"\nwindows = [[0xA00000, 0x1, 0x3600000]]\n', toml)

    def test_the_tables_come_from_the_header(self):
        tables = {t.name: t for t in bigmap_sites.read_tables()}
        self.assertEqual(set(tables), {"interactives", "pedgroups", "texinfo", "monsternet", "foddernet", "pednet", "stage"})
        self.assertEqual((tables["stage"].stock, tables["stage"].moved, tables["stage"].gate), (0xA00000, 0x4000000, "g_wotmBigStage"))
        self.assertEqual(tables["stage"].lui_functions, {"LoadLevelDB__5Shell", "LoadLevelFiles__5Shell"})
        self.assertEqual((tables["texinfo"].stock, tables["texinfo"].stock_bytes), (0x50F100, 0x3E80))
        self.assertEqual((tables["texinfo"].moved, tables["texinfo"].moved_bytes), (0x7E06000, 0x10000))


class Data(unittest.TestCase):
    def test_aligned_data_words_holding_a_table_address_are_listed_and_code_is_skipped(self):
        import struct
        data = struct.pack('<4I', 0x12345678, 0x7D3620, 0x7D3624, 0x7CFFB0)
        code = struct.pack('<I', 0x7D3620)
        segs = [(0x6F7900, data, False), (0x100000, code, True)]
        self.assertEqual(bigmap_sites.data_refs(segs, TABLES),
                         [(0x6F7904, 'interactives', 0x7D3620), (0x6F7908, 'interactives', 0x7D3624), (0x6F790C, 'pedgroups', 0x7CFFB0)])

    def test_the_game_data_holds_only_the_known_pointers(self):
        elf = os.path.join(REPO, 'disc', 'SCUS_971.97')
        if not os.path.exists(elf):
            self.skipTest('no disc/SCUS_971.97')
        refs = bigmap_sites.data_refs(bigmap_sites.elf_segments(elf), bigmap_sites.read_tables())
        self.assertEqual([(a, t) for a, t, _ in refs], [(0x6F7918, 'monsternet'), (0x6F7A14, 'monsternet')])


class List(unittest.TestCase):
    def test_the_scan_of_the_translated_game_equals_the_list(self):
        r = subprocess.run([sys.executable, TOOL, "--check"], capture_output=True, text=True, cwd=REPO)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
