#!/usr/bin/env python3
# ABOUTME: Prediction spike (scratch branch, not for merge): replays a movement model for each monster from its true state K frames
# ABOUTME: back plus the pad entries since, against WOTM_MOVELOG logs, and reports the position error per monster state.
"""usage: python3 tools/dm_replay.py <movelog> [<movelog>...] --step 1|2 [--ks 2,4] [--turn model|reckon] [--alpha 1] [--no-wall]
                         [--who all|human|ai] [--bucket end|start]

A WOTM_MOVELOG line (native/runtime/wotm_world.inc, scratch branch) is logged at a Monster::update entry of frame f: the state after
frame f - 1 and the pad entry frame f - 1 moved on; its velocity moves the monster from line f to line f + 1. For every frame t and
slot, four predictions of the position at t start from the true states at t - K - 1 and t - K, which a server would have sent a round
trip ago:
  hold    the position at t - K (a thin client with no prediction draws this)
  vel     the position at t - K plus K frames of its velocity then (dead reckoning, no inputs)
  model   the documented foot movement (include/game/monster_dynamics.h, src/game/MonsterDynamics.cpp): target speed from the stick
          (times the rage or boost speed modifier), speed chasing it with footAccel / footDecel, turn rate from the turn input, and the
          velocity set to speed x (facing, motion vector), which the logs show the game's velocity equals in the run state. It steers
          only from the locomotion states (idle, run) the monster was in at t - K; from any other state it dead-reckons like
          `vel` (with gravity while falling). Fed the pad entries of frames t - K + 1 .. t (what the device knows of its own presses)
          and the tunables of the state at t - K.
  dm      `vel` while the stick holds steady in a state the model steers, `model` once the device's own stick changed in the window
          (stick_changed) and in every other state (dead reckoning with gravity and the turn rate)
`vel`, `model` and `dm` clip their moves against the last known wall (wall(); --no-wall turns it off): collision keeps the game's
velocity at full speed while the monster stands against a building, which a native model would read from the collision volumes.
The error is the distance to the true position at t (3D), in game units and in the monster's heights (Monster::getHeight), and the
heading error in degrees. Each window is filed under the monster's state at t (--bucket start: at t - K). Windows across a teleport
(a respawn: one frame moving more than 10 frames of top speed) are left out and counted.
"""
import argparse
import math
import statistics
import sys
from collections import defaultdict

COLS = ('f s pn x y z rz vx vy vz avz motx moty motw speed cfg run strafe accel decel falling st ref fwd back left right jump '
        'gspeed tmax tacc tdrag tzero tmin grav boost rage bmod rmod height').split()
STATES = {  # embedded state offsets in Monster (include/game/game.h:50, comments in src/game; idle: src/game/MonsterInit.cpp:238)
    0x7984: 'idle', 0x79AC: 'run', 0x7A90: 'dash', 0x7AD4: 'jump', 0xF0B0: 'flight', 0xEFE0: 'climb', 0x7DA0: 'block', 0x7DD8: 'counter',
    0x7E30: 'hit', 0x7EA0: 'hit', 0x11100: 'hit', 0x10714: 'hit', 0x10BA0: 'hit', 0x106E0: 'hit', 0xDDCC: 'held', 0xDE30: 'held',
    0xE3E0: 'held', 0xE990: 'held', 0xDC70: 'grab', 0xDCE0: 'grab', 0xDD54: 'grab', 0xEF40: 'grab', 0x1074C: 'grab', 0xFD40: 'attack',
    0xFA1C: 'attack', 0x10CF0: 'attack', 0x10E90: 'attack', 0x10D50: 'attack', 0x10D90: 'attack', 0xF3F0: 'attack', 0x7980: 'attack', 0x8450: 'dead',
    0x10E70: 'other', 0xFE20: 'other', 0xFE38: 'other', 0x11114: 'other',
}
LOCOMOTION = ('idle', 'run')   # dash has its own sub-states (src/game/MovementStates.cpp:228), not ported: it dead-reckons
MOVEMENT = LOCOMOTION + ('dash', 'jump', 'flight')   # the states a movement model covers (steered or dead-reckoned)
PINNED = 'run, pinned on a wall (AI)'   # run windows that start pinned (mark_pinned), reported apart from free running
PASS, PASS_PINNED = 'walk, run and dash', 'walk, run and dash, with pinned AI'   # the pass bar's states (run includes walking)


def load(path):
    by_slot = defaultdict(dict)
    with open(path) as fh:
        for line in fh:
            p = line.split()
            if len(p) != len(COLS):
                continue
            r = dict(zip(COLS, (float(v) for v in p)))
            by_slot[int(r['s'])][int(r['f'])] = r
    return by_slot


def mark_pinned(slots, dt):
    """Sets 'pinned' on every line whose monster has run against a wall for the last second: its net move over that second is under
    20% of what its velocities said. The AI does this for seconds at a time with 8 monsters (stuck in a corner, jittering)."""
    n = round(1 / dt)
    for rows in slots.values():
        for f, r in rows.items():
            back = [rows.get(f - j) for j in range(n + 1)]
            r['pinned'] = False
            if all(back) and all(state_name(q) == 'run' for q in back):
                said = sum(math.hypot(q['vx'], q['vy']) * dt for q in back[1:])
                r['pinned'] = said > 0 and math.hypot(r['x'] - back[-1]['x'], r['y'] - back[-1]['y']) < 0.2 * said


def state_name(r):
    off = int(r['st'])
    if off in STATES:
        return STATES[off]
    if 0x8470 <= off < 0xDCE0:   # the combo attack states: 0x8470 + group * 0x420 + step * 0xB0 (src/game/AiReflex.cpp:482)
        return 'attack'
    return f'state 0x{off & 0xFFFFFFFF:x}'


def forward(theta):
    """The facing on the ground plane: rot.z = atan2(dx, dy) (src/game/Grapple.cpp:258)."""
    return math.sin(theta), math.cos(theta)


def gravity_fit(slots, dt):
    """Median vertical velocity change per second between two falling frames in a jump (units/s^2)."""
    vals = []
    for rows in slots.values():
        for f, r in rows.items():
            q = rows.get(f - 1)
            if q and r['falling'] and q['falling'] and state_name(r) == 'jump' and q['vz'] > r['vz']:
                vals.append((r['vz'] - q['vz']) / dt)
    return statistics.median(vals) if vals else 0.0


def wall(prev, start, dt):
    """The wall the monster pushed into on its last known frame: the unit direction of the part of its velocity at prev the game did
    not move it by, or None when it moved freely (under 30% or 2 units short)."""
    bx, by = prev['vx'] * dt - (start['x'] - prev['x']), prev['vy'] * dt - (start['y'] - prev['y'])
    b = math.hypot(bx, by)
    if b < max(2.0, 0.3 * math.hypot(prev['vx'], prev['vy']) * dt):
        return None
    return bx / b, by / b


def clip(dx, dy, n):
    """A move with its part into the wall n taken out (sliding along it)."""
    p = dx * n[0] + dy * n[1] if n else 0.0
    return (dx - p * n[0], dy - p * n[1]) if p > 0.0 else (dx, dy)


def angle_diff(a, b):
    return abs((a - b + math.pi) % (2 * math.pi) - math.pi)


def model(start, inputs, dt, grav, alpha, turn_model=True, n=None):
    """Position and heading after stepping the inputs from start, clipped against the wall n."""
    x, y, z = start['x'], start['y'], start['z']
    vx, vy, vz = start['vx'], start['vy'], start['vz']
    th, om, sp = start['rz'], start['avz'], start['speed']
    pmx, pmy = start['motx'], start['moty']
    falling = start['falling'] != 0
    steer = steers(start)
    for r in inputs:
        dx, dy = clip(vx * dt, vy * dt, n)   # a frame moves the monster by the velocity of the line before it, then steers
        x += dx
        y += dy
        z += vz * dt
        if steer:
            sx, sy = (r['right'] - r['left']) / 255.0, (r['fwd'] - r['back']) / 255.0
            l2 = sx * sx + sy * sy
            mx, my = (sx / math.sqrt(l2), sy / math.sqrt(l2)) if l2 > 1e-10 else (0.0, 1.0)
            sp = max(0.0, sp * ((mx * pmx + my * pmy) * 0.5 + 0.5))
            pmx, pmy = mx, my
            st, fw = start['strafe'] * abs(sx), start['run'] * abs(sy)
            target = 0.0 if st + fw <= 1e-10 else math.hypot(mx * st, my * fw)
            mod = start['rmod'] if start['rage'] else start['bmod'] if start['boost'] else 0.0
            if mod > 0.0:   # raging or boost full (updateFootMotion)
                target *= mod
            if target > 0.0:
                target = max(target, 0.35 * start['run'])
            if target > 0.0 and target - sp > 0.0:
                sp += (start['accel'] - sp * start['accel'] / target) * dt
            elif start['decel'] < 10.0:
                sp += -sp * start['decel'] * dt
            else:
                sp = target
            gs = math.hypot(vx, vy)
            turn = 0.0
            if int(start['cfg']) == 3:
                turn = r['motw']
            elif start['tzero']:
                turn = max(start['tmin'], 1.0 - gs / start['tzero']) * r['motw']
            if not turn_model:
                pass
            elif abs(turn) > 1e-10 and start['tmax']:
                a = start['tacc'] * turn
                om += (a - om * abs(a) / start['tmax']) * dt
            else:
                om += -om * start['tdrag'] * dt
            th += om * dt
            fx, fy = forward(th)
            tvx, tvy = (fx * my + fy * mx) * sp, (fy * my - fx * mx) * sp
            vx += alpha * (tvx - vx)
            vy += alpha * (tvy - vy)
        else:
            th += om * dt
            if falling:
                vz += grav * dt
    return x, y, z, th


def steers(r):
    """Whether the model steers from this state (on the ground in a locomotion state) or dead-reckons it."""
    return state_name(r) in LOCOMOTION and not r['falling']


def windows(slots, k, dt, skip):
    """(the state before the start, start state, the k states after it) for every slot and frame, and the number left out across a
    teleport."""
    out, teleports = [], 0
    for rows in slots.values():
        fs = sorted(rows)
        lo = fs[0] + skip
        for t in fs:
            if t - k - 1 < lo or any((t - j) not in rows for j in range(k + 2)):
                continue
            win = [rows[t - j] for j in range(k + 1, -1, -1)]
            top = max(win[1]['run'], 1e-3)
            if any(math.hypot(win[i + 1]['x'] - win[i]['x'], win[i + 1]['y'] - win[i]['y']) > 10 * top * dt for i in range(k + 1)):
                teleports += 1
                continue
            out.append(win)
    return out, teleports


def stick(r):
    return (r['right'] - r['left']) / 255.0, (r['fwd'] - r['back']) / 255.0


def stick_changed(a, b):
    """A press the player made: the stick pushed or let go (past 0.2), turned more than 30 degrees, or the jump button changed.
    The AI's analog values drift a little every frame, which is not a decision."""
    (ax, ay), (bx, by) = stick(a), stick(b)
    la, lb = math.hypot(ax, ay), math.hypot(bx, by)
    if (la > 0.2) != (lb > 0.2) or (a['jump'] > 0) != (b['jump'] > 0):
        return True
    return la > 0.2 and lb > 0.2 and (ax * bx + ay * by) / (la * lb) < math.cos(math.radians(30))


def pct(v, q):
    if not v:
        return float('nan')
    v = sorted(v)
    return v[max(0, math.ceil(q * len(v)) - 1)]   # nearest rank


HEADER = ('state | share of time | hold p95 | vel p95 | model p95 | dm median / p95 / p99 | dm p95 in heights | dm over 1/10 height | '
          'dm heading p95 (deg)')


def row(name, share, e):
    over = sum(v > 0.1 for v in e['rel']) / len(e['rel'])
    return (f"{name} | {share:.1%} | {pct(e['hold'], .95):.1f} | {pct(e['vel'], .95):.1f} | {pct(e['model'], .95):.1f} | "
            f"{pct(e['dm'], .5):.1f} / {pct(e['dm'], .95):.1f} / {pct(e['dm'], .99):.1f} | {pct(e['rel'], .95):.3f} | {over:.1%} | "
            f"{pct(e['head'], .95):.1f}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('logs', nargs='+')
    ap.add_argument('--step', type=int, required=True, help='fields per frame: 1 = 60 Hz, 2 = 30 Hz')
    ap.add_argument('--ks', default='2,4')
    ap.add_argument('--skip', type=int, default=120, help='frames left out at the stage start')
    ap.add_argument('--alpha', type=float, default=1.0, help='share of the way the velocity moves to speed x direction per frame')
    ap.add_argument('--turn', choices=('model', 'reckon'), default='model', help='heading from the turn input, or its rate at t - K held')
    ap.add_argument('--no-wall', action='store_true', help='do not clip moves against the last known wall')
    ap.add_argument('--who', choices=('all', 'human', 'ai'), default='all', help='only the pad-driven monsters (playerNum 1) or the AI (2)')
    ap.add_argument('--bucket', choices=('end', 'start'), default='end',
                    help='file each window under the state at t (drawn) or at t - K (known to the device)')
    a = ap.parse_args()
    dt = a.step / 60.0
    pn = {'all': None, 'human': 1, 'ai': 2}[a.who]
    runs = [{s: rows for s, rows in load(p).items() if pn is None or next(iter(rows.values()))['pn'] == pn} for p in a.logs]
    if not any(runs):
        sys.exit(f'dm_replay: no monster in the logs matches --who {a.who} (playerNum 1 is a pad, 2 the AI)')
    for slots in runs:
        mark_pinned(slots, dt)
    grav = gravity_fit(runs[0], dt)
    alpha = a.alpha
    test = runs
    top = statistics.median(r['run'] for s in test for rows in s.values() for r in rows.values())
    height = statistics.median(r['height'] for s in test for rows in s.values() for r in rows.values())
    print(f'{len(runs)} log(s), {1 / dt:.0f} Hz; gravity (fitted on the first log) {grav:.0f} u/s2, alpha {alpha:.2f}, turn {a.turn}, '
          f'wall {"off" if a.no_wall else "last known"}; median top run speed {top:.0f} u/s ({top * dt:.1f} u per frame), median '
          f'monster height {height:.0f} u')
    for k in [int(v) for v in a.ks.split(',')]:
        errs = defaultdict(lambda: defaultdict(list))
        frames = defaultdict(int)
        teleports = 0
        for slots in test:
            wins, tp = windows(slots, k, dt, a.skip)
            teleports += tp
            for win in wins:
                prev, s0, s1 = win[0], win[1], win[-1]
                name = state_name(s1 if a.bucket == 'end' else s0)
                if name == 'run' and s0['pinned']:
                    name = PINNED
                frames[name] += 1
                n = None if a.no_wall else wall(prev, s0, dt)
                px, py, pz, pth = model(s0, win[2:], dt, grav, alpha, a.turn == 'model', n)
                dx, dy = clip(s0['vx'] * k * dt, s0['vy'] * k * dt, n)
                vel = (s0['x'] + dx, s0['y'] + dy, s0['z'] + s0['vz'] * k * dt)
                changed = any(stick_changed(s0, r) for r in win[2:])
                use_model = changed or not steers(s0)
                preds = {'hold': (s0['x'], s0['y'], s0['z']), 'vel': vel, 'model': (px, py, pz),
                         'dm': (px, py, pz) if use_model else vel}
                heading = pth if use_model else s0['rz'] + s0['avz'] * k * dt
                loco = state_name(s0) in LOCOMOTION and name in LOCOMOTION
                keys = ['all', name]
                if loco:
                    keys.append('walking, stick changed' if changed else 'walking, stick steady')
                if name in ('run', 'dash'):
                    keys.append(PASS)
                if name in ('run', 'dash', PINNED):
                    keys.append(PASS_PINNED)
                for key in keys:
                    for p, q in preds.items():
                        errs[key][p].append(math.dist(q, (s1['x'], s1['y'], s1['z'])))
                    errs[key]['rel'].append(errs[key]['dm'][-1] / s1['height'])
                    errs[key]['head'].append(math.degrees(angle_diff(heading, s1['rz'])))
        total = sum(frames.values())
        print(f'\nK = {k} frames ({k * dt * 1000:.0f} ms); {total} windows, {teleports} across a teleport left out. Units; one frame of '
              f'top run is {top * dt:.1f}, a tenth of the median height {height / 10:.1f}')
        print(HEADER)
        print(row('all', 1.0, errs['all']))
        for name in sorted(frames, key=lambda v: -frames[v]):
            if frames[name] / total >= 0.005:
                print(row(name, frames[name] / total, errs[name]))
        for key in ('walking, stick steady', 'walking, stick changed', PASS, PASS_PINNED):
            if errs[key]['model']:
                print(row(key, len(errs[key]['model']) / total, errs[key]))
        steered = sum(v for name, v in frames.items() if name in LOCOMOTION + (PINNED,)) / total
        reckoned = sum(v for name, v in frames.items() if name in MOVEMENT and name not in LOCOMOTION) / total
        bar = ', '.join(f'{key} {pct(errs[key]["rel"], .95):.3f}' for key in (PASS, PASS_PINNED) if errs[key]['rel'])
        print(f'pass bar at K = {k} (the bar is set at K = 2): dm p95 in heights (under 0.1): {bar}; time in states the model steers '
              f'({", ".join(LOCOMOTION)}): {steered:.1%}, only dead-reckons ({", ".join(m for m in MOVEMENT if m not in LOCOMOTION)}): '
              f'{reckoned:.1%}, does not know: {1 - steered - reckoned:.1%} (under about 15%)')


if __name__ == '__main__':
    main()
