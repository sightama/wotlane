#!/usr/bin/env python3
# ABOUTME: Prediction spike (scratch branch, not for merge): prints a seeded PS2X_PAD script for player 1: D-pad directions and
# ABOUTME: diagonals held 0.3 to 2.5 s from second 20, pauses, a cross tap on one segment in eight. Usage: dm_padscript.py <seed> <until s>
import random
import sys

seed, until = int(sys.argv[1]), float(sys.argv[2])
rng = random.Random(seed)
moves = [('up',), ('up',), ('up', 'left'), ('up', 'right'), ('left',), ('right',), ('down',), ()]
t, steps = 20.0, []
while t < until:
    dur = round(rng.uniform(0.3, 2.5), 2)
    for b in rng.choice(moves):
        steps.append(f'{t:.2f}:{dur}:{b}')
    if rng.random() < 0.125:
        steps.append(f'{t + rng.uniform(0, dur):.2f}:0.2:cross')
    t += dur
print(';'.join(steps))
