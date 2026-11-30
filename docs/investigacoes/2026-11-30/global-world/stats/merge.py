#!/usr/bin/env python3
# ABOUTME: Joins the per-day lobby counts (lobbies.json) with the VM's daily network and CPU numbers (mon.py output) into a markdown table.
# ABOUTME: Usage: merge.py lobbies.json mon.txt. Harness traffic is told apart by player-name patterns (same list as daily.py).
import json, re, sys, collections

L = json.load(open(sys.argv[1]))
mon = {}
for line in open(sys.argv[2]):
    p = line.split()
    if p and re.match(r'\d{4}-\d\d-\d\d$', p[0]):
        mon[p[0]] = (float(p[1]), float(p[2]), float(p[3]))
test = re.compile(r'^(P\d(-[0-9a-f]{4})?|Spare|Remember|Invitee|Lister|Probe[AB]|Ana|Bia|Cai|Dan|Bo|Host|Guest|MeasureP\d|Member|Owner|Cap\d|IdleProbe|CaddyAna|CaddyBia|Vm|SmokeTest|Claude|Bot|Fast|Slow|Mac|Browser|test|Lanetest)$')
rows = collections.defaultdict(collections.Counter)
people = collections.defaultdict(set)
for d in L:
    day = d['created'][:10]
    pl = set(d['players'])
    human = {p for p in pl if not test.match(p)}
    r = rows[day]
    r['lobbies'] += 1
    r['matches'] += 1 if d['match'] else 0
    if human:
        r['h_matches'] += 1 if d['match'] else 0
        people[day] |= human
print('| UTC day | lobbies | matches started | matches with a human-looking name | distinct human-looking names | VM sent MB | VM received MB |')
print('|---|---|---|---|---|---|---|')
days = sorted(set(mon) | set(rows))
for day in days:
    if day < '2026-11-01' or day > '2026-11-30':
        continue
    r = rows[day]
    m = mon.get(day, (0, 0, 0))
    print(f"| {day} | {r['lobbies']} | {r['matches']} | {r['h_matches']} | {len(people[day])} | {m[1]:.0f} | {m[2]:.0f} |")
