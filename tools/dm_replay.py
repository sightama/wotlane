#!/usr/bin/env python3
# ABOUTME: Prediction spike (scratch branch, not for merge): replays a movement model for each monster from its true state K frames
# ABOUTME: back plus the pad entries since, against a WOTM_MOVELOG log, and reports the position error per monster state.
"""usage: python3 tools/dm_replay.py <movelog> [<movelog>...] --step 1|2 [--ks 2,4] [--csv out.csv]

A WOTM_MOVELOG line (native/runtime/wotm_world.inc, scratch branch) is logged at a Monster::update entry of frame f: the state after
frame f - 1 and the pad entry frame f - 1 moved on. For every frame t and slot, three predictions of the position at t start from the
true state at t - K, which a server would have sent a round trip ago:
  hold    the position at t - K (a thin client with no prediction draws this)
  vel     the position at t - K plus K frames of its velocity then (dead reckoning)
  model   a port of the documented foot movement (include/game/monster_dynamics.h, src/game/MonsterDynamics.cpp: target speed from
          the stick, speed chasing it with footAccel / footDecel, turn rate from the turn input, gravity while falling), fed the pad
          entries of frames t - K + 1 .. t (what the device knows of its own presses) and the tunables of the state at t - K
The error is the horizontal distance to the true position at t, in game units (feet) and in frames of the monster's top run speed.
Windows across a teleport (a respawn: one frame moving more than 10 frames of top speed) are left out and counted.
"""
import argparse
import math
import statistics
from collections import defaultdict

COLS = ('f s pn x y z rz vx vy vz avz motx moty motw speed cfg run strafe accel decel falling st ref fwd back left right jump '
        'gspeed tmax tacc tdrag tzero tmin grav').split()
STATES = {  # embedded state offsets in Monster (comments in src/game and docs/passos/ESPINHA.md)
    0x79AC: 'run', 0x7A90: 'dash', 0x7AD4: 'jump', 0xF0B0: 'flight', 0xEFE0: 'climb', 0x7DA0: 'block', 0x7DD8: 'counter',
    0x7E30: 'hit', 0x11100: 'hit', 0x10714: 'hit', 0x10BA0: 'hit', 0x106E0: 'hit', 0xDDCC: 'held', 0xE990: 'held',
    0xDCE0: 'grab', 0xDD54: 'grab', 0xEF40: 'grab', 0x1074C: 'grab', 0xFD40: 'attack', 0xFA1C: 'attack', 0x10CF0: 'attack',
    0x10E90: 'attack', 0x10D50: 'attack', 0x10D90: 'attack', 0x7980: 'attack', 0x10E70: 'other', 0xFE20: 'other', 0xFE38: 'other',
    0x11114: 'other',
}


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


def state_name(r):
    off = int(r['st'])
    if off == int(r['ref']):
        return 'idle'
    return STATES.get(off, f'state 0x{off & 0xFFFFFFFF:x}')


def forward(theta, sign):
    return sign * math.sin(theta), math.cos(theta)


def heading_sign(slots, dt):
    """+1 or -1: which of (sin, cos) or (-sin, cos) of rot.z the velocity follows while running straight on."""
    score = {1: 0.0, -1: 0.0}
    for rows in slots.values():
        for r in rows.values():
            sp = math.hypot(r['vx'], r['vy'])
            if state_name(r) == 'run' and sp > 1e-3 and abs(r['motx']) < 0.05 and r['moty'] > 0.9:
                for sg in (1, -1):
                    fx, fy = forward(r['rz'], sg)
                    score[sg] += (fx * r['vx'] + fy * r['vy']) / sp
    return 1 if score[1] >= score[-1] else -1


def gravity_fit(slots, dt):
    """Median vertical velocity change per second between two falling frames with no stick-free special state (units/s^2)."""
    vals = []
    for rows in slots.values():
        for f, r in rows.items():
            q = rows.get(f - 1)
            if q and r['falling'] and q['falling'] and state_name(r) in ('jump', 'idle', 'run') and q['vz'] > r['vz']:
                vals.append((r['vz'] - q['vz']) / dt)
    return statistics.median(vals) if vals else -32.0 * 30


def model(start, inputs, dt, sign, grav):
    x, y, z = start['x'], start['y'], start['z']
    th, om, sp = start['rz'], start['avz'], start['speed']
    vz = start['vz']
    pmx, pmy = start['motx'], start['moty']
    falling = start['falling'] != 0
    for r in inputs:
        sx, sy = (r['right'] - r['left']) / 255.0, (r['fwd'] - r['back']) / 255.0
        l2 = sx * sx + sy * sy
        mx, my = (sx / math.sqrt(l2), sy / math.sqrt(l2)) if l2 > 1e-10 else (0.0, 1.0)
        sp = max(0.0, sp * ((mx * pmx + my * pmy) * 0.5 + 0.5))
        pmx, pmy = mx, my
        st, fw = start['strafe'] * abs(sx), start['run'] * abs(sy)
        target = 0.0 if st + fw <= 1e-10 else math.hypot(mx * st, my * fw)
        if not falling:
            if target > 0.0:
                target = max(target, 0.35 * start['run'])
            if target > 0.0 and target - sp > 0.0:
                sp += (start['accel'] - sp * start['accel'] / target) * dt
            elif start['decel'] < 10.0:
                sp += -sp * start['decel'] * dt
            else:
                sp = target
        gs = abs(sp)
        turn = r['motw'] if int(start['cfg']) == 3 else max(start['tmin'], 1.0 - gs / start['tzero']) * r['motw'] if start['tzero'] else 0.0
        if abs(turn) > 1e-10 and start['tmax']:
            a = start['tacc'] * turn
            om += (a - om * abs(a) / start['tmax']) * dt
        else:
            om += -om * start['tdrag'] * dt
        th += om * dt
        fx, fy = forward(th, sign)
        rx, ry = fy, -fx
        vx, vy = (fx * my + rx * mx) * sp, (fy * my + ry * mx) * sp
        if falling:
            vx, vy = start['vx'], start['vy']
            vz += grav * dt
            z += vz * dt
        x += vx * dt
        y += vy * dt
    return x, y, z


def pct(v, q):
    if not v:
        return float('nan')
    v = sorted(v)
    return v[min(len(v) - 1, int(q * len(v)))]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('logs', nargs='+')
    ap.add_argument('--step', type=int, required=True, help='fields per frame: 1 = 60 Hz, 2 = 30 Hz')
    ap.add_argument('--ks', default='2,4')
    ap.add_argument('--skip', type=int, default=120, help='frames left out at the stage start')
    a = ap.parse_args()
    dt = a.step / 60.0
    ks = [int(k) for k in a.ks.split(',')]
    runs = [load(p) for p in a.logs]
    sign = heading_sign(runs[0], dt)
    grav = gravity_fit(runs[0], dt)
    print(f'{len(runs)} log(s), {1 / dt:.0f} Hz, heading forward = ({"+" if sign > 0 else "-"}sin, cos) of rot.z, gravity fit {grav:.1f} u/s2')
    for k in ks:
        errs = defaultdict(lambda: defaultdict(list))   # state -> predictor -> errors in units
        per_run = defaultdict(list)                     # state -> errors in frames of top run speed (model)
        frames = defaultdict(int)
        teleports = 0
        for slots in runs:
            for rows in slots.values():
                fs = sorted(rows)
                lo = fs[0] + a.skip
                for t in fs:
                    if t - k < lo or any((t - j) not in rows for j in range(k + 1)):
                        continue
                    win = [rows[t - j] for j in range(k, -1, -1)]
                    top = max(win[0]['run'], 1e-3)
                    if any(math.hypot(win[i + 1]['x'] - win[i]['x'], win[i + 1]['y'] - win[i]['y']) > 10 * top * dt for i in range(k)):
                        teleports += 1
                        continue
                    s0, s1 = win[0], win[-1]
                    name = state_name(s1)
                    frames[name] += 1
                    px, py, _ = model(s0, win[1:], dt, sign, grav)
                    preds = {'hold': (s0['x'], s0['y']), 'vel': (s0['x'] + s0['vx'] * k * dt, s0['y'] + s0['vy'] * k * dt), 'model': (px, py)}
                    for p, (qx, qy) in preds.items():
                        e = math.hypot(qx - s1['x'], qy - s1['y'])
                        errs[name][p].append(e)
                        errs['all'][p].append(e)
                    e = math.hypot(px - s1['x'], py - s1['y']) / (top * dt)
                    per_run[name].append(e)
                    per_run['all'].append(e)
        total = sum(frames.values())
        print(f'\nK = {k} frames ({k * dt * 1000:.0f} ms); {total} windows, {teleports} across a teleport left out')
        print('state | share of time | hold median / p95 | vel median / p95 | model median / p95 / p99 | model p95 in frames of top run')
        names = sorted(frames, key=lambda n: -frames[n])
        for n in ['all'] + names:
            e = errs[n]
            share = 1.0 if n == 'all' else frames[n] / total
            if n != 'all' and share < 0.005:
                continue
            print(f"{n} | {share:.1%} | {pct(e['hold'], .5):.2f} / {pct(e['hold'], .95):.2f} | {pct(e['vel'], .5):.2f} / "
                  f"{pct(e['vel'], .95):.2f} | {pct(e['model'], .5):.2f} / {pct(e['model'], .95):.2f} / {pct(e['model'], .99):.2f} | "
                  f"{pct(per_run[n], .95):.2f}")


if __name__ == '__main__':
    main()
