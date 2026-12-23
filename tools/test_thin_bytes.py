#!/usr/bin/env python3
# ABOUTME: Tests for tools/thin_bytes.py, which reads the round trip's WOTM_THIN_BYTESLOG (one row per seat's frame) into the median and
# ABOUTME: 95th percentile of each part's packed bytes, the frames sent alone, and the wire with its message framing. Run: python3 tools/test_thin_bytes.py
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import thin_bytes  # noqa: E402

PARTS = ['palettes', 'items', 'sprites', 'shadows', 'rects', 'polys', 'text', 'particles', 'sound', 'rest']
HEADER = 'frame,seat,alone,raw,packed,' + ','.join(f'{p}_raw,{p}_packed,{p}_n' for p in PARTS)


def row(frame, seat, packed, alone=0, palettes=0, particles=0, n=0):
    parts = {p: (0, 0, 0) for p in PARTS}
    parts['palettes'] = (palettes * 3, palettes, n)
    parts['particles'] = (particles * 2, particles, 0)
    return f'{frame},{seat},{alone},{packed * 4},{packed},' + ','.join(f'{r},{k},{c}' for r, k, c in parts.values())


def log(rows):
    return '\n'.join([HEADER] + rows) + '\n'


class Parse(unittest.TestCase):
    def test_rows_read_as_numbers_by_column(self):
        rows = thin_bytes.parse(log([row(7, 5, 1000, palettes=600, particles=300, n=11)]))
        self.assertEqual(len(rows), 1)
        r = rows[0]
        self.assertEqual((r['frame'], r['seat'], r['alone'], r['raw'], r['packed']), (7, 5, 0, 4000, 1000))
        self.assertEqual((r['palettes_raw'], r['palettes_packed'], r['palettes_n']), (1800, 600, 11))

    def test_a_row_cut_off_at_the_end_is_dropped(self):
        text = log([row(1, 1, 100), row(2, 1, 100)]) + '3,1,0,40'
        self.assertEqual([r['frame'] for r in thin_bytes.parse(text)], [1, 2])

    def test_a_last_row_cut_in_its_last_column_is_dropped(self):
        whole = row(3, 1, 100)
        for cut in (whole[:-1], whole.rsplit(',', 1)[0] + ','):   # mid-number, and right after the last comma
            text = log([row(1, 1, 100), row(2, 1, 100)]) + cut
            self.assertEqual([r['frame'] for r in thin_bytes.parse(text)], [1, 2])

    def test_a_log_without_its_header_is_refused(self):
        with self.assertRaises(ValueError):
            thin_bytes.parse(row(1, 1, 100) + '\n')


class Groups(unittest.TestCase):
    def test_seats_fall_into_the_copys_view_its_game_views_and_the_chase_seats(self):
        self.assertEqual(thin_bytes.group_of(1), 'seat 1')
        self.assertEqual(thin_bytes.group_of(2), 'seats 2-4')
        self.assertEqual(thin_bytes.group_of(4), 'seats 2-4')
        self.assertEqual(thin_bytes.group_of(5), 'chase seats')
        self.assertEqual(thin_bytes.group_of(30), 'chase seats')


class Percentiles(unittest.TestCase):
    def test_median_and_nearest_rank_p95(self):
        values = list(range(1, 101))   # 1..100
        self.assertEqual(thin_bytes.median(values), 50.5)
        self.assertEqual(thin_bytes.p95(values), 95)
        self.assertEqual(thin_bytes.p95([3]), 3)


class Framing(unittest.TestCase):
    def test_a_frame_pays_a_scene_part_header_and_a_websocket_header_per_part(self):
        # ScenePart: type, seat, frame, total, offset, size (1 + 1 + 4 * 4 = 18); WebSocket: 2 bytes to 125, 4 to 65535, 10 past
        self.assertEqual(thin_bytes.framing(100), 18 + 2)

    def test_framing_counts_each_32_KB_part(self):
        self.assertEqual(thin_bytes.framing(50), 18 + 2)
        self.assertEqual(thin_bytes.framing(20000), 18 + 4)
        self.assertEqual(thin_bytes.framing(32768), 18 + 4)
        self.assertEqual(thin_bytes.framing(32769), (18 + 4) + (18 + 2))   # the second part is 1 byte: a 2-byte header


class Summary(unittest.TestCase):
    def setUp(self):
        rows = []
        for f in range(1, 21):   # seat 5: 19 deltas of 1000 to 1900, frame 1 alone at 9000
            alone = f == 1
            rows.append(row(f, 5, 9000 if alone else 900 + 100 * (f - 1), alone=int(alone), palettes=500 if not alone else 6000,
                            particles=200))
            rows.append(row(f, 1, 3000, palettes=1000))
        self.rows = thin_bytes.parse(log(rows))

    def test_skip_drops_the_first_frames(self):
        s = thin_bytes.summarize(self.rows, skip=10, hz=30)
        self.assertEqual(s['chase seats']['frames'], 10)

    def test_whole_frame_median_p95_and_the_alone_frames_apart(self):
        s = thin_bytes.summarize(self.rows, skip=0, hz=30)['chase seats']
        self.assertEqual(s['frames'], 20)
        self.assertEqual(s['alone'], 1)
        self.assertEqual(s['alone_median'], 9000)
        deltas = [900 + 100 * (f - 1) for f in range(2, 21)]
        self.assertEqual(s['delta_median'], thin_bytes.median(deltas))
        self.assertEqual(s['packed_median'], thin_bytes.median([9000] + deltas))
        self.assertEqual(s['packed_p95'], thin_bytes.p95([9000] + deltas))

    def test_each_part_median_and_p95(self):
        s = thin_bytes.summarize(self.rows, skip=0, hz=30)['chase seats']
        self.assertEqual(s['parts']['palettes']['median'], 500)
        self.assertEqual(s['parts']['palettes']['p95'], 500)   # the one frame alone is past the 95th of 20
        self.assertEqual(s['parts']['particles']['median'], 200)
        self.assertEqual(s['parts']['palettes']['raw_median'], 1500)

    def test_the_wire_is_the_mean_frame_with_its_framing_at_the_rate(self):
        s = thin_bytes.summarize(self.rows, skip=0, hz=30)['seat 1']
        self.assertAlmostEqual(s['mbit_mean'], (3000 + 18 + 4) * 8 * 30 / 1e6)
        self.assertAlmostEqual(s['mbit_median'], (3000 + 18 + 4) * 8 * 30 / 1e6)

    def test_seat_filter(self):
        s = thin_bytes.summarize(self.rows, skip=0, hz=30, seats={1})
        self.assertEqual(list(s), ['seat 1'])


class Report(unittest.TestCase):
    def test_the_table_names_every_part_and_the_rates(self):
        rows = thin_bytes.parse(log([row(f, 5, 1000, palettes=600, particles=300) for f in range(1, 5)]))
        text = thin_bytes.report(thin_bytes.summarize(rows, skip=0, hz=30), hz=30)
        for p in PARTS:
            self.assertIn(thin_bytes.LABELS[p], text)
        self.assertIn('chase seats', text)
        self.assertIn('Mbit/s', text)


if __name__ == '__main__':
    unittest.main()
