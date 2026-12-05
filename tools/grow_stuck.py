#!/usr/bin/env python3
# ABOUTME: Reads the game's [pos] lines (WOTM_POSLOG) of a headless AI fight and reports, per monster, the path it walked and the windows in which a
# ABOUTME: living monster stayed in one place (stuck against a building or a wall, the thing Grow's bigger hit volumes could cause).
"""Usage: python3 tools/grow_stuck.py <game log> [--fps 60] [--window 5] [--min-move 50]

A monster is "still" while every sample is within --min-move units of the first sample of the run; a run of at least --window seconds
is one stuck window. Only samples of a living monster (health above 0, not dead) count. Prints one line per slot and a total.
Compare the totals of runs at different sizes on the same stage and seed (tools/grow_stuck.sh).
"""
import argparse
import math
import re
import sys
from dataclasses import dataclass

POS = re.compile(r"\[pos\] f=(\d+) s=(\d+) x=(\S+) y=(\S+) z=(\S+) hp=(\S+) dead=(\d+)")
CLIMB = re.compile(r"\[climb\] f=(\d+) s=(\d+)")
CLIMB_TRY = re.compile(r"\[climbtry\] f=(\d+) s=(\d+) check=(\w+) v=(\d+)")


@dataclass(frozen=True)
class Sample:
    frame: int
    slot: int
    x: float
    y: float
    z: float
    hp: float
    dead: int


@dataclass
class Result:
    slot: int
    samples: int = 0
    alive: int = 0
    path: float = 0.0
    stuck_windows: int = 0
    longest_still_s: float = 0.0


def parse(text):
    out = []
    for m in POS.finditer(text):
        try:
            out.append(Sample(int(m[1]), int(m[2]), float(m[3]), float(m[4]), float(m[5]), float(m[6]), int(m[7])))
        except ValueError:
            continue
    return out


def parse_climbs(text):
    """[(frame, slot)] of every climb the game started (the [climb] lines)"""
    return [(int(m[1]), int(m[2])) for m in CLIMB.finditer(text)]


def parse_climb_tries(text):
    """[(frame, slot, check, verdict)] of every time the game asked whether a climb may start (the [climbtry] lines: check is "ok" for
    StateClimb::transitionOK and "feasible" for StateClimb::transitionFeasible, verdict 1 when it allowed the climb)"""
    return [(int(m[1]), int(m[2]), m[3], int(m[4])) for m in CLIMB_TRY.finditer(text)]


def climb_tries_summary(tries):
    """One line per check: how many of its answers allowed the climb; "climb checks: none" when nothing asked"""
    if not tries:
        return "climb checks: none"
    checks = []
    for check in dict.fromkeys(t[2] for t in tries):
        asked = [t for t in tries if t[2] == check]
        checks.append(f"{check} {sum(t[3] for t in asked)}/{len(asked)}")
    return "climb checks: " + ", ".join(checks)


def climb_gains(climbs, samples, fps=60, within_s=10.0):
    """For each climb (frame, slot): how much higher the monster gets, at its highest sample in the next `within_s` seconds, than at the first sample
    from the climb on; None when there is no sample after the climb started."""
    by_slot = {}
    for s in samples:
        by_slot.setdefault(s.slot, []).append(s)
    out = []
    for frame, slot in climbs:
        after = sorted((s for s in by_slot.get(slot, []) if s.frame >= frame), key=lambda s: s.frame)
        if not after:
            out.append(None)
            continue
        window = [s for s in after if s.frame - frame <= within_s * fps]
        out.append(max(s.z for s in window) - after[0].z)
    return out


def distance(a, b):
    return math.sqrt((a.x - b.x) ** 2 + (a.y - b.y) ** 2 + (a.z - b.z) ** 2)


def analyze(samples, fps=60, window_s=5.0, min_move=50.0):
    """{slot: Result}"""
    results = {}
    by_slot = {}
    for s in samples:
        by_slot.setdefault(s.slot, []).append(s)
    for slot, items in sorted(by_slot.items()):
        r = results[slot] = Result(slot=slot, samples=len(items))
        alive = sorted((s for s in items if s.hp > 0 and not s.dead), key=lambda s: s.frame)
        r.alive = len(alive)
        for a, b in zip(alive, alive[1:]):
            r.path += distance(a, b)
        anchor = None
        last = None
        for s in alive + [None]:
            if s is not None and anchor is not None and distance(anchor, s) <= min_move:
                last = s
                continue
            if anchor is not None:   # the run ended (or the samples did)
                still = (last.frame - anchor.frame) / fps
                r.longest_still_s = max(r.longest_still_s, still)
                if still >= window_s:
                    r.stuck_windows += 1
            anchor = last = s
    return results


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("log")
    ap.add_argument("--fps", type=float, default=60.0)
    ap.add_argument("--window", type=float, default=5.0, help="seconds a living monster must stay in one place to count as stuck")
    ap.add_argument("--min-move", type=float, default=50.0, help="units from where a still run began that still count as the same place")
    args = ap.parse_args(argv)
    with open(args.log, errors="replace") as f:
        samples = parse(f.read())
    if not samples:
        print(f"no [pos] lines in {args.log} (WOTM_POSLOG=<frames> logs them)", file=sys.stderr)
        return 2
    results = analyze(samples, args.fps, args.window, args.min_move)
    for slot, r in results.items():
        print(f"slot {slot}: {r.alive}/{r.samples} samples alive, path {r.path:.0f}, stuck windows {r.stuck_windows}, longest still {r.longest_still_s:.1f} s")
    total = sum(r.stuck_windows for r in results.values())
    print(f"total: stuck windows {total}, path {sum(r.path for r in results.values()):.0f}")
    with open(args.log, errors="replace") as f:
        text = f.read()
    climbs = parse_climbs(text)
    if climbs:
        gains = [g for g in climb_gains(climbs, samples, args.fps) if g is not None]
        print(f"climbs: {len(climbs)} started, highest gain {max(gains, default=0):.0f}, climbs that gained over 200: {sum(1 for g in gains if g > 200)}")
    print(climb_tries_summary(parse_climb_tries(text)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
