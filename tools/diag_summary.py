#!/usr/bin/env python3
# ABOUTME: Summarizes the server's per-player match summaries (summary-*.log in wotm_server's --diag-dir) by country over the last
# ABOUTME: days: ping, main-thread lag, network waits, delay. Decides where a second server region would pay. No names, no addresses.
"""Usage: python3 tools/diag_summary.py [--days 14] [--split-path] [--json] [--now ISO] <diag dir>

Reads <diag dir>/summary-*.log (one line per player per match: `event=summary slot= country= transport= hz= players= secs= rtt_med_ms=
... lag_med_ms= waits= wait_ms= ua=`; wotm_server writes them when a match ends, docs/ONLINE.md "Diagnostics") and prints, per country, most
players first: players (player-matches), the median of their median ping and the 90th percentile of it, the worst ping seen, the median
input delay in frames, the share of players whose page main thread lagged over 5 ms (lag_med_ms; the match WebSocket waits in that
queue), the median share of play time spent waiting for the other players (wait_ms over secs), and the commonest browser.
--json prints the same as a JSON list. --now pins the clock (a test). Copy the live folder first (the deploy owner's
`scp` of /var/log/wotlane/summary-*.log); this script only reads files. Exit status 1 when the folder can't be read, 2 on a bad option."""
import collections
import glob
import json
import math
import os
import statistics
import sys
from datetime import datetime, timedelta, timezone

NUMBERS = ('slot', 'hz', 'players', 'secs', 'rtt_med_ms', 'rtt_p95_ms', 'rtt_max_ms', 'delay_min', 'delay_max', 'reports', 'lag_med_ms',
           'lag_max_ms', 'waits', 'wait_ms')


def parse(text):
    """One summary line as a dict (numbers as floats, `time` as an aware datetime), or None for any other line."""
    words = text.split()
    if len(words) < 2 or 'event=summary' not in words:
        return None
    try:
        row = {'time': datetime.strptime(words[0], '%Y-%m-%dT%H:%M:%SZ').replace(tzinfo=timezone.utc)}
    except ValueError:
        return None
    for w in words[1:]:
        key, eq, value = w.partition('=')
        if not eq:
            continue
        if key in NUMBERS:
            try:
                number = float(value)
            except ValueError:
                continue
            if math.isfinite(number) and number >= 0:   # nan, inf and negatives are noise, never a measurement
                row[key] = number
        else:
            row[key] = value
    row.setdefault('country', '-')
    return row


def read_dir(path):
    rows = []
    for name in sorted(glob.glob(os.path.join(path, 'summary-*.log'))):
        with open(name, encoding='utf-8', errors='replace') as f:
            rows.extend(r for r in map(parse, f) if r)
    return rows


def within(rows, now, days):
    cutoff = now - timedelta(days=days)
    return [r for r in rows if r['time'] >= cutoff]


def percentile(values, pct):
    values = sorted(values)
    return values[min(len(values) - 1, len(values) * pct // 100)]


def by_country(rows, split_path=False):
    """Groups by country, or by (country, via) with split_path: via is the path the connection took (direct, proxied, fallback, - for none)."""
    groups = collections.defaultdict(list)
    for r in rows:
        groups[(r['country'], (r.get('via') or '-') if split_path else None)].append(r)
    out = []
    for (country, via), rs in groups.items():
        rtts = [r['rtt_med_ms'] for r in rs if 'rtt_med_ms' in r]
        lags = [r['lag_med_ms'] for r in rs if 'lag_med_ms' in r]
        waits = [100.0 * r['wait_ms'] / (r['secs'] * 1000) for r in rs if 'wait_ms' in r and r.get('secs', 0) > 0]
        delays = [r['delay_max'] for r in rs if 'delay_max' in r]
        browsers = collections.Counter(r['ua'] for r in rs if 'ua' in r)
        group = {
            'country': country,
            'players': len(rs),
            'rtt_med_ms': statistics.median(rtts) if rtts else None,
            'rtt_p90_ms': percentile(rtts, 90) if rtts else None,
            'rtt_worst_ms': max((r['rtt_max_ms'] for r in rs if 'rtt_max_ms' in r), default=None),
            'delay_frames': statistics.median(delays) if delays else None,
            'lag_over_5ms_pct': round(100.0 * sum(1 for v in lags if v > 5) / len(lags)) if lags else None,
            'wait_pct': statistics.median(waits) if waits else None,
            'ua': browsers.most_common(1)[0][0] if browsers else '-',
        }
        if split_path:
            group['via'] = via
        out.append(group)
    return sorted(out, key=lambda g: (-g['players'], g['country'], g.get('via') or ''))


def table(groups):
    if not groups:
        return 'no summaries in range'
    cell = lambda v, f='{:g}': '-' if v is None else f.format(v)
    split = any('via' in g for g in groups)
    head = ['country'] + (['via'] if split else []) + ['players', 'ping med', 'ping p90', 'ping worst', 'delay fr', 'lag>5ms %', 'wait %', 'browser']
    rows = [[g['country']] + ([g['via']] if split else []) + [str(g['players']), cell(g['rtt_med_ms']), cell(g['rtt_p90_ms']), cell(g['rtt_worst_ms']), cell(g['delay_frames']),
             cell(g['lag_over_5ms_pct']), cell(g['wait_pct'], '{:.1f}'), g['ua']] for g in groups]
    widths = [max(len(r[i]) for r in [head] + rows) for i in range(len(head))]
    return '\n'.join('  '.join(c.ljust(w) for c, w in zip(r, widths)).rstrip() for r in [head] + rows)


def main(argv):
    split_path = False
    days, as_json, now, path = 14, False, datetime.now(timezone.utc), None
    args = list(argv)
    while args:
        a = args.pop(0)
        try:
            if a == '--days':
                days = int(args.pop(0))
            elif a == '--json':
                as_json = True
            elif a == '--split-path':
                split_path = True
            elif a == '--now':
                now = datetime.strptime(args.pop(0), '%Y-%m-%dT%H:%M:%SZ').replace(tzinfo=timezone.utc)
            elif a.startswith('-'):
                raise ValueError(a)
            else:
                path = a
        except (IndexError, ValueError):
            print(__doc__.split('\n\n')[0], file=sys.stderr)
            return 2
    if not path:
        print(__doc__.split('\n\n')[0], file=sys.stderr)
        return 2
    if not os.path.isdir(path):
        print(f'error: {path} is not a folder', file=sys.stderr)
        return 1
    groups = by_country(within(read_dir(path), now, days), split_path)
    print(json.dumps(groups, indent=1) if as_json else table(groups))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
