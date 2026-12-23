# ABOUTME: Tests tools/net_test_shards.sh against a stand-in for wotm_net_test: N shards run every listed test once, and a shard that
# ABOUTME: crashes, hangs or runs a different number of tests than the list fails the run, naming the shard and the test.
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SCRIPT = REPO / 'tools' / 'net_test_shards.sh'

# the stand-in: tests t1..t7 in list order; --shard K/N keeps those whose place (from 0) is K-1 modulo N. FAKE_CRASH=<name> ends the
# process (status 139, no totals) when that test starts; FAKE_HANG=<name> prints the hung line and ends with status 3, as
# WOTM_NET_TEST_LIMIT_S does; FAKE_DROP=<name> leaves that test out of the run while --list still names it; FAKE_CRLF=1 ends every
# line with CR LF, as a Windows build prints; FAKE_EARLY=1 prints a stray "99 test(s) run" line before the tests (a test's own output)
FAKE = r'''#!/bin/sh
out() { if [ -n "${FAKE_CRLF:-}" ]; then printf '%s\r\n' "$1"; else printf '%s\n' "$1"; fi; }
list=0 k=1 n=1 only=
while [ $# -gt 0 ]; do
    case $1 in
        --list) list=1 ;;
        --shard) shift; k=${1%/*}; n=${1#*/} ;;
        *) only=$1 ;;
    esac
    shift
done
i=0 ran=0
[ $list = 0 ] && [ -n "${FAKE_EARLY:-}" ] && out "99 test(s) run"
for t in t1 t2 t3 t4 t5 t6 t7; do
    place=$i; i=$((i + 1))
    [ $((place % n)) -eq $((k - 1)) ] || continue
    case $t in *"$only"*) ;; *) continue ;; esac
    if [ $list = 1 ]; then out "$t"; continue; fi
    [ "$t" = "${FAKE_DROP:-}" ] && continue
    [ "$t" = "${FAKE_CRASH:-}" ] && exit 139
    if [ "$t" = "${FAKE_HANG:-}" ]; then out "FAILED  $t (still running after 1 s: hung; WOTM_NET_TEST_LIMIT_S)"; exit 3; fi
    out "ok      $t"; ran=$((ran + 1))
done
[ $list = 1 ] && exit 0
out "$ran test(s) run"
out "$ran checks, 0 failure(s)"
'''


class NetTestShards(unittest.TestCase):
    def run_shards(self, shards, env=None, only=None, before=None):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        d = tmp.name
        if before:
            before(Path(d))
        exe = Path(d) / 'fake_test'
        exe.write_text(FAKE, newline='\n')   # LF on any machine: sh reads CR as part of each line
        exe.chmod(0o755)
        e = {k: v for k, v in os.environ.items() if not k.startswith('FAKE_')}
        if shards is None:
            e.pop('WOTM_NET_TEST_SHARDS', None)
        else:
            e['WOTM_NET_TEST_SHARDS'] = str(shards)
        e.update(env or {})
        args = ['sh', str(SCRIPT), str(exe), d] + ([only] if only else [])
        p = subprocess.run(args, capture_output=True, text=True, env=e, timeout=60)
        return p.returncode, p.stdout + p.stderr, Path(d)

    def test_one_shard_by_default_runs_the_list_as_before(self):
        status, out, d = self.run_shards(None)
        self.assertEqual(status, 0, out)
        self.assertIn('7 checks, 0 failure(s)', out)
        self.assertFalse(list(d.glob('test.*.log')), 'no shard logs: the run is the single process it always was')

    def test_shards_together_run_every_test_once(self):
        for n in (2, 3, 4):
            status, out, d = self.run_shards(n)
            self.assertEqual(status, 0, out)
            ran = sorted(line.split()[1] for k in range(1, n + 1) for line in (d / f'test.{k}.log').read_text().splitlines()
                         if line.startswith('ok '))
            self.assertEqual(ran, ['t1', 't2', 't3', 't4', 't5', 't6', 't7'])
            self.assertIn(f'7 tests in {n} shards', out)
            for k in range(1, n + 1):   # each shard's own time: the slowest one says how even the split is
                self.assertRegex(out, rf'shard {k}/{n} took \d+ s')

    def test_a_name_filter_goes_to_every_shard(self):
        status, out, _ = self.run_shards(2, only='t2')
        self.assertEqual(status, 0, out)
        self.assertIn('1 tests in 2 shards', out)

    def test_a_shard_that_runs_fewer_tests_than_the_list_fails_the_run(self):
        status, out, _ = self.run_shards(2, env={'FAKE_DROP': 't4'})
        self.assertNotEqual(status, 0)
        self.assertIn('the shards ran 6 tests, the list has 7', out)

    def test_a_crashed_shard_fails_the_run_and_names_its_test(self):
        status, out, _ = self.run_shards(3, env={'FAKE_CRASH': 't5'})
        self.assertNotEqual(status, 0)
        self.assertIn('shard 2/3 printed no result (status 139); it stopped in t5', out)

    def test_a_hung_shard_fails_the_run_and_names_its_test(self):
        status, out, _ = self.run_shards(2, env={'FAKE_HANG': 't3'})
        self.assertNotEqual(status, 0)
        self.assertIn('shard 1/2 printed no result (status 3); it stopped in t3', out)
        self.assertIn('[shard 1/2] FAILED  t3 (still running after 1 s: hung', out)

    def test_windows_line_ends_change_nothing(self):
        status, out, _ = self.run_shards(2, env={'FAKE_CRLF': '1'})
        self.assertEqual(status, 0, out)
        self.assertIn('7 tests in 2 shards', out)
        status, out, _ = self.run_shards(3, env={'FAKE_CRLF': '1', 'FAKE_CRASH': 't5'})
        self.assertNotEqual(status, 0)
        self.assertIn('shard 2/3 printed no result (status 139); it stopped in t5 (log:', out)

    def test_the_last_tests_run_line_counts(self):
        status, out, _ = self.run_shards(2, env={'FAKE_EARLY': '1'})
        self.assertEqual(status, 0, out)
        self.assertIn('7 tests in 2 shards', out)

    def test_a_crash_after_a_stray_tests_run_line_still_names_its_test(self):
        # a test printed its own "99 test(s) run", then the shard crashed: no summary of its own ends the log, so the test is named
        status, out, _ = self.run_shards(3, env={'FAKE_EARLY': '1', 'FAKE_CRASH': 't5'})
        self.assertNotEqual(status, 0)
        self.assertIn('shard 2/3 printed no result (status 139); it stopped in t5 (log:', out)

    def test_an_earlier_runs_end_files_go_before_the_shards_start(self):
        # a 4-shard run left test.3.end and test.4.end: a 2-shard run in the same folder must not keep them
        def leftovers(d):
            for k in (3, 4):
                (d / f'test.{k}.end').write_text('1\n')
        status, out, d = self.run_shards(2, before=leftovers)
        self.assertEqual(status, 0, out)
        self.assertEqual(sorted(p.name for p in d.glob('test.*.end')), ['test.1.end', 'test.2.end'])

    def test_a_bad_shard_count_is_refused(self):
        for bad in ('0', 'x', '17'):
            status, out, _ = self.run_shards(bad)
            self.assertEqual(status, 2, out)
            self.assertIn('WOTM_NET_TEST_SHARDS', out)


if __name__ == '__main__':
    unittest.main()
