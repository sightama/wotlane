#!/usr/bin/env python3
# ABOUTME: Tests for tools/diag_summary.py, the per-country summary of the server's per-player match summaries (summary-*.log).
# ABOUTME: Run: python3 tools/test_diag_summary.py
import sys
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import diag_summary  # noqa: E402

NOW = datetime(2026, 12, 15, 12, 0, 0, tzinfo=timezone.utc)


def line(days_ago, country='US', slot=0, rtt=40, delay=3, lag=0.5, waits_ms=500, secs=100, extra='', lobby='ABCD'):
    t = (NOW - timedelta(days=days_ago)).strftime('%Y-%m-%dT%H:%M:%SZ')
    return (f'{t} src=server lobby={lobby} event=summary slot={slot} country={country} transport=ws hz=60 players=2 secs={secs} '
            f'rtt_med_ms={rtt} rtt_p95_ms={rtt + 10} rtt_max_ms={rtt + 60} delay_min={delay} delay_max={delay} reports=10 '
            f'lag_med_ms={lag} lag_max_ms=9 waits=4 wait_ms={waits_ms} ua=Chrome-131{extra}')


class ParseTest(unittest.TestCase):
    def test_a_summary_line_becomes_a_row(self):
        row = diag_summary.parse(line(1, country='BR', rtt=120, lag=7.5))
        self.assertEqual((row['country'], row['rtt_med_ms'], row['lag_med_ms'], row['secs']), ('BR', 120.0, 7.5, 100.0))
        self.assertEqual(row['time'], NOW - timedelta(days=1))

    def test_other_lines_and_missing_numbers(self):
        self.assertIsNone(diag_summary.parse('2026-12-15T12:00:00Z src=server lobby=ABCD event=match_over members=2'))
        self.assertIsNone(diag_summary.parse('(truncated: this file reached its size cap)'))
        row = diag_summary.parse('2026-12-15T12:00:00Z src=server lobby=ABCD event=summary slot=1 country=- transport=enet secs=5')
        self.assertEqual(row['country'], '-')
        self.assertNotIn('lag_med_ms', row)


class HostileValuesTest(unittest.TestCase):
    def test_non_finite_and_negative_numbers_are_dropped(self):
        row = diag_summary.parse('2026-12-15T12:00:00Z src=server lobby=ABCD event=summary slot=0 country=US secs=nan rtt_med_ms=inf lag_med_ms=-3 wait_ms=1e999 hz=60')
        self.assertEqual(row['hz'], 60.0)
        for key in ('secs', 'rtt_med_ms', 'lag_med_ms', 'wait_ms'):
            self.assertNotIn(key, row)

    def test_rows_without_a_ping_are_not_counted_as_zero_ms(self):
        rows = [diag_summary.parse('2026-12-14T12:00:00Z src=server lobby=ABCD event=summary slot=0 country=US secs=100 delay_min=2 delay_max=2')]
        g = diag_summary.by_country(rows)[0]
        self.assertIsNone(g['rtt_med_ms'])
        self.assertIsNone(g['rtt_worst_ms'])


class JsonShapeTest(unittest.TestCase):
    def test_via_is_only_in_the_groups_when_the_paths_are_split(self):
        rows = [diag_summary.parse(line(1))]
        self.assertNotIn('via', diag_summary.by_country(rows)[0])
        self.assertIn('via', diag_summary.by_country(rows, split_path=True)[0])


class SummarizeTest(unittest.TestCase):
    def rows(self, lines):
        return [diag_summary.parse(x) for x in lines]

    def test_rows_older_than_the_window_are_left_out(self):
        rows = self.rows([line(1), line(13), line(15)])
        self.assertEqual(len(diag_summary.within(rows, NOW, 14)), 2)

    def test_per_country_groups_count_players_and_take_medians(self):
        rows = self.rows([line(1, 'US', rtt=30), line(2, 'US', rtt=50), line(3, 'US', rtt=70), line(1, 'DE', rtt=110, lag=8, waits_ms=5000)])
        out = {g['country']: g for g in diag_summary.by_country(rows)}
        self.assertEqual(out['US']['players'], 3)
        self.assertEqual(out['US']['rtt_med_ms'], 50)
        self.assertEqual(out['DE']['rtt_med_ms'], 110)
        self.assertEqual(out['DE']['lag_over_5ms_pct'], 100)
        self.assertEqual(out['US']['lag_over_5ms_pct'], 0)
        self.assertAlmostEqual(out['DE']['wait_pct'], 5.0)   # 5000 ms of 100 s
        self.assertEqual(out['US']['ua'], 'Chrome-131')

    def test_countries_are_listed_most_players_first(self):
        rows = self.rows([line(1, 'DE'), line(1, 'US'), line(2, 'US')])
        self.assertEqual([g['country'] for g in diag_summary.by_country(rows)], ['US', 'DE'])

    def test_a_row_without_a_wait_count_does_not_count_in_wait_share(self):
        rows = self.rows([line(1, 'US', waits_ms=1000), '2026-12-14T12:00:00Z src=server lobby=ABCD event=summary slot=1 country=US transport=ws secs=100 rtt_med_ms=10'])
        self.assertAlmostEqual(diag_summary.by_country(rows)[0]['wait_pct'], 1.0)


    def test_split_path_compares_direct_and_proxied_inside_a_country(self):
        rows = self.rows([line(1, 'US', rtt=30, extra=' via=direct'), line(2, 'US', rtt=40, extra=' via=direct'), line(3, 'US', rtt=48, extra=' via=proxied'),
                          line(1, 'US', rtt=52)])
        out = {(g['country'], g['via']): g for g in diag_summary.by_country(rows, split_path=True)}
        self.assertEqual(out[('US', 'direct')]['players'], 2)
        self.assertEqual(out[('US', 'direct')]['rtt_med_ms'], 35)
        self.assertEqual(out[('US', 'proxied')]['rtt_med_ms'], 48)
        self.assertEqual(out[('US', '-')]['rtt_med_ms'], 52)
        self.assertIn('direct', diag_summary.table(list(out.values())))


class EmptyViaTest(unittest.TestCase):
    def test_a_row_with_an_empty_via_counts_as_no_path_and_the_table_still_splits(self):
        rows = [diag_summary.parse(line(1, 'US', extra=' via=')), diag_summary.parse(line(2, 'US', extra=' via=direct'))]
        groups = diag_summary.by_country(rows, split_path=True)
        self.assertEqual({g['via'] for g in groups}, {'-', 'direct'})
        self.assertIn('via', diag_summary.table(groups).split('\n')[0])


class FilesTest(unittest.TestCase):
    def test_reads_summary_files_only_and_prints_a_table(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'summary-20261214.log').write_text(line(1, 'US') + '\n' + line(2, 'JP', rtt=150) + '\n')
            (Path(d) / 'ABC-match.log').write_text(line(1, 'XX') + '\n')
            rows = diag_summary.read_dir(d)
            self.assertEqual({r['country'] for r in rows}, {'US', 'JP'})
            text = diag_summary.table(diag_summary.by_country(rows))
            self.assertIn('US', text)
            self.assertIn('JP', text)
            self.assertNotIn('XX', text)

    def test_empty_folder_says_so(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(diag_summary.read_dir(d), [])
            self.assertIn('no summaries', diag_summary.table([]))


if __name__ == '__main__':
    unittest.main()
