#!/usr/bin/env python3
# ABOUTME: Parses the wotm_server journal into per-lobby and per-match records.
# ABOUTME: Prints player-name tallies and a per-day table; classification of test traffic is done by name patterns.
import re, sys, collections, json

L = {}  # lobby code -> dict
order = []
pat_ts = re.compile(r'^(\S+) \S+ wotm_server\[\d+\]: \[server\] (.*)$')
for line in open(sys.argv[1]):
    m = pat_ts.match(line)
    if not m:
        continue
    ts, msg = m.groups()
    m2 = re.match(r'lobby (\w{4}) \((.*)\): created by (.*)$', msg)
    if m2:
        c, name, who = m2.groups()
        L[c + ts] = d = dict(code=c, name=name, created=ts, creator=who, players=[], match=None, left=[], end=None)
        L[c] = d
        order.append(d)
        continue
    m2 = re.match(r'lobby (\w{4}): (.*) joined \(monster (\d+)\), (\d+) player', msg)
    if m2 and m2.group(1) in L:
        L[m2.group(1)]['players'].append(m2.group(2))
        continue
    m2 = re.match(r'lobby (\w{4}): match with (\d+) player\(s\) \((.*)\), stage (\d+), (\d+) win\(s\), seed', msg)
    if m2 and m2.group(1) in L:
        c, n, names, stage, wins = m2.groups()
        L[c]['match'] = dict(start=ts, n=int(n), names=names.split(','), stage=int(stage), wins=int(wins))
        continue
    m2 = re.match(r'lobby (\w{4}): (.*) left the match \(neutral from frame (\d+)\)', msg)
    if m2 and m2.group(1) in L:
        L[m2.group(1)]['left'].append((ts, m2.group(2), int(m2.group(3))))
        continue
    m2 = re.match(r'lobby (\w{4}): empty, closed', msg)
    if m2 and m2.group(1) in L:
        L[m2.group(1)]['end'] = ts
json.dump(order, open(sys.argv[2], 'w'), indent=1)
names = collections.Counter()
for d in order:
    for p in set(d['players']):
        names[p] += 1
print(len(order), 'lobbies')
for n, c in names.most_common():
    print(c, n)
