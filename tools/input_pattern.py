#!/usr/bin/env python3
# ABOUTME: Writes an input recording (WOTM_INPUTPLAY, native/net/wotm_inputfile.hpp) that drives chosen controllers with a walk-and-attack
# ABOUTME: pattern, so an offline fight can show that seats with no local pad (players 9 to 16) move their monsters. No game data.
"""Write a WOTM_INPUTPLAY recording with a pattern on some controllers.

Each driven controller holds the left stick in a direction of its own (it turns every 120 frames) and taps square every 30 frames, from
--start to --end (frames since the level load). The other controllers stay neutral. The file has a version-2 header (no gameplay
modifiers byte), so the replaying PC applies its own modifiers.

Use it for offline proofs of seats without a local pad, e.g. 16 players with players 9 to 16 driven:
  python3 tools/input_pattern.py --out runtime/scale/pattern16.inp --controllers 8-15
  WOTM_INPUTPLAY=runtime/scale/pattern16.inp WOTM_PLAYERS=16 WOTM_MATCH=... sh tools/synctest.sh ...
"""
import argparse
import math
import struct
import sys

MAGIC = b'WOTMINP'
VERSION = 2            # no modifiers byte: the replaying PC applies its own
SQUARE = 0x8000        # PS2 pad button bits, active low (0xFFFF = nothing pressed)
NEUTRAL = 0xFFFF
CONTROLLERS = 16       # wotm_sync.inc kControllers


def controllers(spec):
    out = set()
    for part in spec.split(','):
        part = part.strip()
        if not part:
            continue
        a, _, b = part.partition('-')
        lo, hi = int(a), int(b or a)
        if not (0 <= lo <= hi < CONTROLLERS):
            raise ValueError(f'controller range {part!r}: controllers are 0 to {CONTROLLERS - 1} (player = controller + 1)')
        out.update(range(lo, hi + 1))
    return sorted(out)


def record(frame, controller, buttons, lx, ly):
    # {u32 index, u32 controller, u16 buttons, u8 rx, ry, lx, ly, i16 mouseX, mouseY, u16 cam}
    return struct.pack('<IIHBBBBhhH', frame, controller, buttons, 0x80, 0x80, lx, ly, 0, 0, 0)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', required=True, help='the recording to write')
    ap.add_argument('--controllers', required=True, help='driven controllers, 0-based: "8-15" or "4,9,12"')
    ap.add_argument('--start', type=int, default=300, help='first driven frame since the level load (default 300)')
    ap.add_argument('--end', type=int, default=6000, help='frames recorded (default 6000)')
    a = ap.parse_args()
    try:
        driven = controllers(a.controllers)
    except ValueError as e:
        print(f'input_pattern: {e}', file=sys.stderr)
        return 2
    if a.start < 0 or a.end <= a.start:
        print('input_pattern: --end must be past --start, both 0 or more', file=sys.stderr)
        return 2
    n = 0
    with open(a.out, 'wb') as f:
        f.write(MAGIC + bytes([VERSION]))
        for frame in range(a.end):
            for c in range(CONTROLLERS):
                buttons, lx, ly = NEUTRAL, 0x80, 0x80
                if c in driven and frame >= a.start:
                    t = frame - a.start
                    angle = 2 * math.pi * ((c * 5 + t // 120) % 16) / 16
                    lx = max(0, min(255, round(0x80 + 127 * math.cos(angle))))
                    ly = max(0, min(255, round(0x80 + 127 * math.sin(angle))))
                    if t % 30 < 3:
                        buttons &= ~SQUARE & 0xFFFF
                f.write(record(frame, c, buttons, lx, ly))
                n += 1
    print(f'input_pattern: {a.out}: {n} records, controllers {",".join(map(str, driven))} driven from frame {a.start} to {a.end}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
