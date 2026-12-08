# ABOUTME: Tests tools/match_timeline.py on small synthetic match logs: the timeline's rows, events and flags per member, and the
# ABOUTME: replay of the server clock's delay with the one-frame decay against the decay by every frame the window had to spare.
import io
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import match_timeline  # noqa: E402


def client(t, player, gfps=30.0, busy=11.0, fr_len='150,0,0,0', delay=3, extra=''):
    return ('2026-12-07T23:%sZ src=client lobby=WRLD player=%s v=1 why=periodic seq=1 hz=30 fps=60.0 gfps=%s ee_busy_ms=%s '
            'fr_len=%s waits=10 wait_ms=100 delay=%d late=0 au_gaps=0 lat_ms=120.0%s\n' % (t, player, gfps, busy, fr_len, delay, extra))


def server(t, player, slot, delay, slack_min=None, clock_lag=1, behind=0.0):
    slack = '' if slack_min is None else ' slack_min_ms=%d slack_med_ms=%d' % (slack_min, slack_min + 40)
    return ('2026-12-07T23:%sZ src=server lobby=WRLD player=%s slot=%d transport=ws hz=30 delay=%d rtt_ms=40 rtt_high_ms=40 '
            'rtt_level_ms=40 in_pkts=150 in_gap_avg_ms=33 in_gap_max_ms=50 behind_max=1 behind_avg=%.1f away=0 rb_budget=0 '
            'clock_lag=%d%s\n' % (t, player, slot, delay, behind, clock_lag, slack))


def event(t, body):
    return '2026-12-07T23:%sZ src=server lobby=WRLD %s\n' % (t, body)


class MatchTimelineTest(unittest.TestCase):
    def run_tool(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            status = match_timeline.main(['match_timeline.py'] + list(args))
        return status, out.getvalue(), err.getvalue()

    def write_log(self, lines):
        d = tempfile.mkdtemp()
        path = os.path.join(d, '20261207-231433-WRLD-match.log')
        with open(path, 'w') as f:
            f.writelines(lines)
        return path

    def test_timeline_names_the_death_and_flags_the_starved_member_and_its_delay_climb(self):
        path = self.write_log([
            event('14:33', 'event=match_start players=2 hz=30 half_rate_member=1 stage=9 wins=0 mods=glass,grow,kills'),
            server('16:16', 'lane', 0, 3, 40), server('16:16', 'Shambo', 1, 7, 110),
            client('16:18', 'lane'), client('16:18', 'Shambo', busy=22.0, delay=7),
            event('16:21', 'event=score frame=3132 kills=1,0 deaths=0,1'),
            event('16:24', 'event=delay player=lane from=6 to=7 rtt_level_ms=43 window=0 slack=4 clock=1'),
            server('16:26', 'lane', 0, 7, -280, clock_lag=16, behind=4.5), server('16:26', 'Shambo', 1, 7, 110),
            client('16:26', 'lane', gfps=26.8, busy=29.0, fr_len='118,13,4,3', delay=7, extra=' au_gaps=11'),
            client('16:26', 'Shambo', busy=24.0, delay=7),
            event('17:33', 'event=world_rotate stage=9 next=1'),
        ])
        status, out, err = self.run_tool(path)
        self.assertEqual(status, 0, err)
        self.assertIn('Shambo died (killed by lane)', out)
        self.assertIn('lane delay 6 -> 7 (slack +4)', out)
        self.assertIn('world rotates to stage 1', out)
        starved = [' '.join(l for l in out.splitlines() if l.startswith('23:16:26') and ' lane ' in l)]
        self.assertTrue(starved and 'STARVED' in starved[0] and 'BEHIND' in starved[0] and 'STALLS' in starved[0], out)
        calm = [' '.join(l for l in out.splitlines() if l.startswith('23:16:26') and ' Shambo ' in l)]
        self.assertTrue(calm and 'STARVED' not in calm[0] and 'BEHIND' not in calm[0], out)

    def test_replay_brings_a_stalled_members_delay_back_in_one_step(self):
        lines = [server('16:00', 'lane', 0, 3, 40)]
        lines.append(event('16:20', 'event=delay player=lane from=3 to=11 rtt_level_ms=45 window=0 slack=8 clock=1'))
        for k, t in enumerate(['17:01', '17:06', '17:11', '17:16', '17:21', '17:26', '17:31', '17:36', '17:41', '17:46']):
            real = 11 - (k + 1) // 2               # the one-frame decay: a frame about every 10 s
            lines.append(server(t, 'lane', 0, real, 265 - (11 - real) * 33))   # the same proposals, seen at the real delay
        status, out, err = self.run_tool('--replay', self.write_log(lines))
        self.assertEqual(status, 0, err)
        row = [l for l in out.splitlines() if l.startswith('lane')]
        self.assertTrue(row, out)
        cols = row[0].split()
        real, old, new = float(cols[1]), float(cols[2]), float(cols[3])
        self.assertLess(abs(old - real), 1.5, out)   # the model of today's rule follows what the server did
        self.assertLess(new, old - 2.0, out)          # the decay by every spare frame comes down much sooner
        self.assertEqual(int(cols[4]), 0, out)        # and no proposal it models came late

    def test_no_log_is_an_error(self):
        status, _, err = self.run_tool('/no/such/file.log')
        self.assertEqual(status, 1)
        self.assertIn('cannot read', err)


if __name__ == '__main__':
    unittest.main()
