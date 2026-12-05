# ABOUTME: Tests of tools/vu0native.py's operand normalization: an operand the program itself produced (an FMAC, max/mini or itof0
# ABOUTME: result, a copy of one, vf0, a loi) is emitted as known normalized (KN); a load, an ftoi0 result or an entry value keeps NV/N.
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vu0native

NOP_UPPER = 0x000002FF
XYZW, X = 0xF, 0x8


def upper_vec(op, fd, fs, ft, mask):
    return op | (fd << 6) | (fs << 11) | (ft << 16) | (mask << 21)


def add_vec(fd, fs, ft, mask=XYZW):
    return upper_vec(0x28, fd, fs, ft, mask)


def add_bc(fd, fs, ft, comp, mask=XYZW):
    return upper_vec(comp, fd, fs, ft, mask)   # add with a broadcast lane: op = form 0 << 2 | comp


def mul_i(fd, fs, mask=XYZW):
    return upper_vec(0x1E, fd, fs, 0, mask)


def ftoi0(ft, fs, mask=XYZW):
    return 0x3C | (0x14 >> 2 << 6) | (fs << 11) | (ft << 16) | (mask << 21)


def lq(ft, vis=0, imm=0, mask=XYZW):
    return (mask << 21) | (ft << 16) | (vis << 11) | (imm & 0x7FF)


def move(ft, fs, mask=XYZW):
    return 0x80000000 | (0x30 >> 2 << 6) | 0x3C | (fs << 11) | (ft << 16) | (mask << 21)


def mr32(ft, fs, mask=XYZW):
    return 0x80000000 | (0x31 >> 2 << 6) | 0x3D | (fs << 11) | (ft << 16) | (mask << 21)


def upper_special(sp, fs, ft, mask=XYZW):
    """an upper with op >= 0x3C: the ACC forms, itof0 and ftoi0, by their special opcode"""
    return 0x3C | (sp & 3) | ((sp >> 2) << 6) | (fs << 11) | (ft << 16) | (mask << 21)


def ibne(vt, vs, off):
    return (0x29 << 25) | (vt << 16) | (vs << 11) | (off & 0x7FF)


W = 0x1


def program(pairs):
    """pairs: (upper, lower) words; the last pair gets the E bit and a nop delay slot follows. Returns the generated lines."""
    code = bytearray(vu0native.CODE_SIZE)
    for k, (up, lo) in enumerate(pairs):
        if k == len(pairs) - 1:
            up |= 0x40000000
        struct.pack_into('<II', code, k * 8, lo, up)
    struct.pack_into('<II', code, len(pairs) * 8, 0, NOP_UPPER)
    return vu0native.Compiler(bytes(code), 0).run()[4]


def operands(lines, pc):
    """the 'const __m128 a = ..., b = ...;' line of the pair at pc"""
    return all_operands(lines, pc)[0]


def all_operands(lines, pc):
    """the operand line of every copy of the pair at pc (a pair reached with different knowledge is emitted once per node)"""
    starts = [i for i, ln in enumerate(lines) if ln.startswith(f'    {{ // {pc:04x}:')]
    return [next(ln.strip() for ln in lines[k:] if ln.strip().startswith('const __m128 a = ')) for k in starts]


def line_with(lines, pc, prefix):
    """the first line of the pair at pc that starts with prefix (after the indentation)"""
    k = next(i for i, ln in enumerate(lines) if ln.startswith(f'    {{ // {pc:04x}:'))
    return next(ln.strip() for ln in lines[k:] if ln.strip().startswith(prefix))


class NormalizationTests(unittest.TestCase):
    def test_vf0_is_known_normalized_and_entry_registers_are_not(self):
        lines = program([(add_vec(4, 0, 3), 0)])
        self.assertEqual(operands(lines, 0), 'const __m128 a = KN(LD(s.vf[0])), b = NV(LD(s.vf[3]));')

    def test_fmac_result_is_known_normalized(self):
        lines = program([(add_vec(1, 2, 3), 0), (add_vec(4, 1, 3), 0)])
        self.assertEqual(operands(lines, 0), 'const __m128 a = NV(LD(s.vf[2])), b = NV(LD(s.vf[3]));')
        self.assertEqual(operands(lines, 8), 'const __m128 a = KN(LD(s.vf[1])), b = NV(LD(s.vf[3]));')

    def test_load_takes_the_knowledge_away(self):
        lines = program([(add_vec(1, 2, 3), 0), (NOP_UPPER, lq(1)), (add_vec(4, 1, 3), 0)])
        self.assertEqual(operands(lines, 16), 'const __m128 a = NV(LD(s.vf[1])), b = NV(LD(s.vf[3]));')

    def test_ftoi0_result_is_not_normalized_and_its_operand_can_be(self):
        lines = program([(add_vec(1, 2, 3), 0), (ftoi0(5, 1), 0), (add_vec(4, 5, 3), 0)])
        self.assertIn('        const int32_t i0 = F2I(KN(s.vf[1][0]));', lines)
        self.assertEqual(operands(lines, 16), 'const __m128 a = NV(LD(s.vf[5])), b = NV(LD(s.vf[3]));')

    def test_only_the_lanes_the_operation_reads_must_be_known(self):
        lines = program([(add_vec(1, 2, 3, X), 0), (add_vec(4, 1, 3), 0), (add_vec(5, 1, 3, X), 0)])
        self.assertEqual(operands(lines, 8), 'const __m128 a = NV(LD(s.vf[1])), b = NV(LD(s.vf[3]));')
        self.assertEqual(operands(lines, 16), 'const __m128 a = KN(LD(s.vf[1])), b = NV(LD(s.vf[3]));')

    def test_move_copies_the_knowledge(self):
        lines = program([(add_vec(1, 2, 3), 0), (NOP_UPPER, move(6, 1)), (add_vec(4, 6, 3), 0)])
        self.assertEqual(operands(lines, 16), 'const __m128 a = KN(LD(s.vf[6])), b = NV(LD(s.vf[3]));')

    def test_broadcast_lane_and_loi(self):
        lines = program([(add_vec(1, 2, 3, X), 0), (add_bc(4, 3, 1, 0), 0), (NOP_UPPER | 0x80000000, 0x3F800000), (mul_i(5, 3), 0)])
        self.assertEqual(operands(lines, 8), 'const __m128 a = NV(LD(s.vf[3])), b = _mm_set1_ps(KN(s.vf[1][0]));')
        self.assertEqual(operands(lines, 24), 'const __m128 a = NV(LD(s.vf[3])), b = _mm_set1_ps(KN(s.i));')

    def test_mr32_rotates_the_knowledge(self):
        # only vf1.x is known; mr32 puts it in vf6.w (lane c takes the source's lane c + 1)
        lines = program([(add_vec(1, 2, 3, X), 0), (NOP_UPPER, mr32(6, 1)), (add_vec(4, 6, 3, W), 0), (add_vec(5, 6, 3, X), 0)])
        self.assertEqual(operands(lines, 16), 'const __m128 a = KN(LD(s.vf[6])), b = NV(LD(s.vf[3]));')
        self.assertEqual(operands(lines, 24), 'const __m128 a = NV(LD(s.vf[6])), b = NV(LD(s.vf[3]));')

    def test_acc_is_unknown_at_entry_and_known_after_an_acc_write(self):
        mula = upper_special(0x2A, 2, 3)
        madd = upper_vec(0x29, 4, 2, 3, XYZW)
        lines = program([(madd, 0), (mula, 0), (upper_vec(0x29, 5, 2, 3, XYZW), 0)])
        self.assertEqual(line_with(lines, 0, 'const __m128 u = '), 'const __m128 u = MADD4<15>(NV(LD(s.acc)), a, b, F[0], false);')
        self.assertEqual(line_with(lines, 16, 'const __m128 u = '), 'const __m128 u = MADD4<15>(KN(LD(s.acc)), a, b, F[2], false);')

    def test_max_mini_and_itof0_results_are_known_normalized(self):
        lines = program([(upper_vec(0x2B, 1, 2, 3, XYZW), 0), (upper_vec(0x2F, 6, 2, 3, XYZW), 0), (upper_special(0x10, 2, 7), 0),
                         (add_vec(4, 1, 6), 0), (add_vec(5, 7, 3), 0)])
        self.assertEqual(operands(lines, 24), 'const __m128 a = KN(LD(s.vf[1])), b = KN(LD(s.vf[6]));')
        self.assertEqual(operands(lines, 32), 'const __m128 a = KN(LD(s.vf[7])), b = NV(LD(s.vf[3]));')

    def test_partial_load_clears_only_its_lanes(self):
        lines = program([(add_vec(1, 2, 3), 0), (NOP_UPPER, lq(1, mask=X)), (add_vec(4, 1, 3, XYZW & ~X), 0), (add_vec(5, 1, 3), 0)])
        self.assertEqual(operands(lines, 16), 'const __m128 a = KN(LD(s.vf[1])), b = NV(LD(s.vf[3]));')
        self.assertEqual(operands(lines, 24), 'const __m128 a = NV(LD(s.vf[1])), b = NV(LD(s.vf[3]));')

    def test_load_into_the_upper_dest_in_the_same_pair_is_suppressed(self):
        # the upper writes vf6 and the lower's lq to vf6 is dropped, so the upper's knowledge stands
        lines = program([(add_vec(1, 2, 3), 0), (add_vec(6, 1, 3), lq(6)), (add_vec(4, 6, 3), 0)])
        self.assertEqual(operands(lines, 16), 'const __m128 a = KN(LD(s.vf[6])), b = NV(LD(s.vf[3]));')

    def test_upper_reads_the_old_value_of_what_its_lower_loads(self):
        lines = program([(add_vec(1, 2, 3), 0), (add_vec(7, 1, 3), lq(1)), (add_vec(5, 1, 3), 0)])
        self.assertEqual(operands(lines, 8), 'const __m128 a = KN(LD(s.vf[1])), b = NV(LD(s.vf[3]));')
        self.assertEqual(operands(lines, 16), 'const __m128 a = NV(LD(s.vf[1])), b = NV(LD(s.vf[3]));')

    def test_a_join_reached_with_different_knowledge_is_emitted_for_each(self):
        # ibne skips to 0x18 with vf8 unknown; the fall-through computes vf8 at 0x10 and reaches 0x18 with it known
        lines = program([(NOP_UPPER, ibne(0, 1, 2)), (NOP_UPPER, 0), (add_vec(8, 2, 3), 0), (add_vec(4, 8, 3), 0)])
        self.assertEqual(sorted(all_operands(lines, 24)), ['const __m128 a = KN(LD(s.vf[8])), b = NV(LD(s.vf[3]));',
                                                           'const __m128 a = NV(LD(s.vf[8])), b = NV(LD(s.vf[3]));'])


if __name__ == '__main__':
    unittest.main()
