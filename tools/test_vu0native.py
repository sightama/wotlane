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
    k = next(i for i, ln in enumerate(lines) if ln.startswith(f'    {{ // {pc:04x}:'))
    return next(ln.strip() for ln in lines[k:] if ln.strip().startswith('const __m128 a = '))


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


if __name__ == '__main__':
    unittest.main()
