# ABOUTME: Tests for tools/grow_stuck.py: reading the game's [pos] lines and finding the windows in which a living monster stayed in one place.
# ABOUTME: Pure data, no game: the lines are made here.
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import grow_stuck


def line(frame, slot, x, y, z=0.0, hp=100.0, dead=0):
    return f"[pos] f={frame} s={slot} x={x} y={y} z={z} hp={hp} dead={dead}"


class ParseTests(unittest.TestCase):
    def test_reads_only_pos_lines(self):
        text = "\n".join(["[boot] something", line(30, 1, 1.5, -2.0, 3.0, 80.0, 0), "[world] slot 0 hit volumes at 1500/1000", line(60, 1, 2.0, 0.0)])
        got = grow_stuck.parse(text)
        self.assertEqual(len(got), 2)
        self.assertEqual(got[0], grow_stuck.Sample(frame=30, slot=1, x=1.5, y=-2.0, z=3.0, hp=80.0, dead=0))

    def test_a_malformed_line_is_skipped(self):
        self.assertEqual(grow_stuck.parse("[pos] f=1 s=0 x=oops"), [])


class StuckTests(unittest.TestCase):
    # samples every 30 frames (half a second at 60 fps)
    def walk(self, slot, n, step=40.0, **kw):
        return [grow_stuck.parse(line(30 * i, slot, step * i, 0.0, **kw))[0] for i in range(n)]

    def test_a_monster_that_keeps_moving_is_never_stuck(self):
        r = grow_stuck.analyze(self.walk(0, 40), fps=60, window_s=5, min_move=50)
        self.assertEqual(r[0].stuck_windows, 0)
        self.assertAlmostEqual(r[0].path, 40.0 * 39)

    def test_a_living_monster_in_one_place_for_the_window_is_stuck_once(self):
        samples = self.walk(0, 6) + [grow_stuck.parse(line(30 * (6 + i), 0, 200.0 + (i % 2), 0.0))[0] for i in range(14)]   # 7 s standing
        r = grow_stuck.analyze(samples, fps=60, window_s=5, min_move=50)
        self.assertEqual(r[0].stuck_windows, 1)
        self.assertGreaterEqual(r[0].longest_still_s, 6.5)

    def test_standing_still_for_less_than_the_window_is_not_stuck(self):
        samples = self.walk(0, 4) + [grow_stuck.parse(line(30 * (4 + i), 0, 120.0, 0.0))[0] for i in range(6)] + self.walk(0, 3)
        samples = [grow_stuck.Sample(frame=30 * i, slot=0, x=s.x if i < 10 else s.x + 500 * (i - 9), y=0.0, z=0.0, hp=100.0, dead=0) for i, s in enumerate(samples)]
        r = grow_stuck.analyze(samples, fps=60, window_s=5, min_move=50)
        self.assertEqual(r[0].stuck_windows, 0)

    def test_a_dead_monster_is_not_stuck(self):
        samples = [grow_stuck.parse(line(30 * i, 2, 10.0, 10.0, hp=0.0, dead=1))[0] for i in range(30)]
        r = grow_stuck.analyze(samples, fps=60, window_s=5, min_move=50)
        self.assertEqual(r[2].stuck_windows, 0)
        self.assertEqual(r[2].alive, 0)

    def test_slots_are_judged_apart(self):
        samples = self.walk(0, 30) + [grow_stuck.parse(line(30 * i, 1, 5.0, 5.0))[0] for i in range(30)]
        r = grow_stuck.analyze(samples, fps=60, window_s=5, min_move=50)
        self.assertEqual((r[0].stuck_windows, r[1].stuck_windows > 0), (0, True))



class ClimbTests(unittest.TestCase):
    def test_climb_lines_are_read_with_their_frame_and_slot(self):
        text = "[climb] f=120 s=2\n[pos] f=120 s=2 x=1 y=2 z=3 hp=100 dead=0\n[climb] f=900 s=0\n"
        self.assertEqual(grow_stuck.parse_climbs(text), [(120, 2), (900, 0)])

    def test_a_climb_is_how_high_the_monster_gets_in_the_ten_seconds_after_it_starts(self):
        samples = [grow_stuck.parse(line(30 * i, 1, 0.0, 0.0, z=z))[0] for i, z in enumerate([0, 0, 5, 40, 90, 160, 160, 100, 20, 0, 0])]
        gains = grow_stuck.climb_gains([(30, 1)], samples, fps=60, within_s=10)
        self.assertEqual(gains, [160.0])   # from z 0 at frame 30 to the highest sample in the next 10 s

    def test_a_climb_with_no_samples_after_it_has_no_gain(self):
        self.assertEqual(grow_stuck.climb_gains([(30, 1)], [], fps=60, within_s=10), [None])

    def test_climb_tries_are_read_with_their_check_and_verdict(self):
        # [climbtry] lines: every time the game asks whether a climb may start (ok: StateClimb::transitionOK, feasible:
        # StateClimb::transitionFeasible) and what it answered, so a size at which no climb starts shows whether nobody tried or the
        # game refused
        text = "[climbtry] f=100 s=1 check=ok v=1\n[climbtry] f=100 s=1 check=feasible v=0\n[pos] f=120 s=2 x=1 y=2 z=3 hp=100 dead=0\n"
        self.assertEqual(grow_stuck.parse_climb_tries(text), [(100, 1, "ok", 1), (100, 1, "feasible", 0)])
        self.assertEqual(grow_stuck.climb_tries_summary(grow_stuck.parse_climb_tries(text)), "climb checks: ok 1/1, feasible 0/1")
        self.assertEqual(grow_stuck.climb_tries_summary([]), "climb checks: none")


if __name__ == "__main__":
    unittest.main()
