#!/usr/bin/env python3
# ABOUTME: Tests for tools/scene_bytes.py, which sizes a scene stream from WOTM_SCENEBYTES records (raw, compressed, delta).
# ABOUTME: Run: python3 tools/test_scene_bytes.py
import contextlib
import io
import random
import shutil
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import scene_bytes  # noqa: E402


def section(tag, count, body):
    return struct.pack('<BII', tag, count, len(body)) + body


def record(g, sections):
    body = b''.join(sections)
    return b'SCNB' + struct.pack('<II', g, len(body)) + body


def items(n, seed, moved=0):
    """n fake draw items of 124 bytes; the first `moved` get a new matrix (the rest are the same every frame)"""
    rnd = random.Random(seed)
    still = random.Random(1)
    out = b''
    for i in range(n):
        src = rnd if i < moved else still
        out += struct.pack('<I', 0x100000 + i) + bytes(src.getrandbits(8) for _ in range(120))
    return section(1, n, out)


def zlib_compress(data, dictionary=None):
    if dictionary is None:
        return zlib.compress(data, 6)
    c = zlib.compressobj(6, zdict=dictionary)
    return c.compress(data) + c.flush()


class ParseTest(unittest.TestCase):
    def test_records_and_sections_come_back(self):
        data = record(7, [items(2, 1), section(15, 1, b'\x01' * 40)]) + record(8, [items(3, 2)])
        frames = scene_bytes.parse(data)
        self.assertEqual([f.g for f in frames], [7, 8])
        self.assertEqual(frames[0].size, len(record(7, [items(2, 1), section(15, 1, b'\x01' * 40)])))
        self.assertEqual(sorted(frames[0].sections), [1, 15])
        self.assertEqual(frames[0].sections[1].count, 2)
        self.assertEqual(len(frames[0].sections[1].body), 2 * 124)
        self.assertEqual(frames[1].sections[1].count, 3)

    def test_a_cut_off_last_record_is_dropped(self):
        whole = record(1, [items(2, 1)])
        frames = scene_bytes.parse(whole + whole[:-10])
        self.assertEqual(len(frames), 1)

    def test_garbage_is_an_error(self):
        with self.assertRaises(ValueError):
            scene_bytes.parse(b'NOPE' + b'\x00' * 20)

    def test_nested_view_sections_count_toward_the_frame(self):
        inner = record(5, [items(1, 3)])
        frames = scene_bytes.parse(record(5, [items(1, 3), section(20, 1, inner)]))
        self.assertEqual(frames[0].size, 12 + 9 + 124 + 9 + len(inner))
        self.assertIn(20, frames[0].sections)


class DeltaTest(unittest.TestCase):
    def test_xor_delta_of_an_unchanged_section_is_all_zero(self):
        a = scene_bytes.parse(record(1, [items(4, 9)]))[0]
        b = scene_bytes.parse(record(2, [items(4, 9)]))[0]
        d = scene_bytes.xor_delta(a, b)
        self.assertEqual(len(d), b.size)
        self.assertEqual(d[:21], scene_bytes.raw_record(b)[:21])   # record and section headers stay as they are
        self.assertFalse(any(d[21:]))

    def test_xor_delta_keeps_new_bytes_when_a_section_grows(self):
        a = scene_bytes.parse(record(1, [items(1, 9)]))[0]
        b = scene_bytes.parse(record(2, [items(2, 9)]))[0]
        d = scene_bytes.xor_delta(a, b)
        self.assertEqual(len(d), b.size)
        self.assertTrue(any(d[-124:]))   # the second item had nothing to XOR with
        self.assertFalse(any(d[12 + 9:12 + 9 + 124]))   # the first is the same


class MeasureTest(unittest.TestCase):
    def frames(self, n=30, items_per=200, moved=10):
        return scene_bytes.parse(b''.join(record(g, [items(items_per, g, moved)]) for g in range(n)))

    def test_raw_is_the_record_size(self):
        frames = self.frames()
        rows = scene_bytes.measure(frames, {'zlib': zlib_compress})
        self.assertEqual(rows[0]['raw'], frames[0].size)

    def test_delta_compresses_a_mostly_still_scene_far_below_raw_and_below_plain_compression(self):
        rows = scene_bytes.measure(self.frames(), {'zlib': zlib_compress})
        steady = rows[1:]
        raw = sum(r['raw'] for r in steady) / len(steady)
        plain = sum(r['zlib'] for r in steady) / len(steady)
        delta = sum(r['zlib_xor'] for r in steady) / len(steady)
        prev = sum(r['zlib_prev'] for r in steady) / len(steady)
        self.assertLess(plain, raw)
        self.assertLess(delta, plain / 3)
        self.assertLess(prev, plain / 3)

    def test_the_first_frame_has_no_previous_one(self):
        rows = scene_bytes.measure(self.frames(n=2), {'zlib': zlib_compress})
        self.assertEqual(rows[0]['zlib_xor'], rows[0]['zlib'])
        self.assertEqual(rows[0]['zlib_prev'], rows[0]['zlib'])


class SummaryTest(unittest.TestCase):
    def test_percentiles_and_rates(self):
        rows = [{'g': i, 'raw': 1000 + i, 'zlib': 100} for i in range(100)]
        s = scene_bytes.summarize(rows, ['raw', 'zlib'], hz=60)
        self.assertEqual(s['raw']['median'], 1049.5)
        self.assertEqual(s['raw']['max'], 1099)
        self.assertAlmostEqual(s['zlib']['kbit_s'], 100 * 60 * 8 / 1000)
        self.assertEqual(s['frames'], 100)

    def test_the_breakdown_names_each_section(self):
        frames = scene_bytes.parse(record(1, [items(2, 1), section(7, 1, b'\x00' * 2052)]))
        table = scene_bytes.breakdown(frames)
        self.assertEqual(table['items'], 9 + 2 * 124)
        self.assertEqual(table['palettes'], 9 + 2052)


class CompressorsTest(unittest.TestCase):
    def test_the_available_compressors_round_trip_their_sizes(self):
        comps = scene_bytes.compressors()
        self.assertIn('zlib', comps)
        data = bytes(range(256)) * 40
        for name, fn in comps.items():
            self.assertLess(len(fn(data)), len(data), name)
            self.assertLess(len(fn(data, data)), len(fn(data)), name)

    @unittest.skipUnless(shutil.which('brotli'), 'no brotli command')
    def test_brotli_command(self):
        self.assertLess(scene_bytes.brotli_size(b'a' * 5000), 100)


class CommandLineTest(unittest.TestCase):
    def test_runs_on_a_file_and_prints_the_table(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'scene.bin'
            p.write_bytes(b''.join(record(g, [items(50, g, 5)]) for g in range(10)))
            with contextlib.redirect_stdout(io.StringIO()):
                out = scene_bytes.main([str(p), '--hz', '30', '--no-brotli'])
        self.assertIn('raw', out)
        self.assertIn('frames 10', out)


if __name__ == '__main__':
    unittest.main()
