# ABOUTME: Reads one online match's diagnostics file (a *-match.log of wotm_server --diag-dir) as a timeline: each member's 5 s rows with
# ABOUTME: flags (starved device, stalls, behind the clock, hidden tab), deaths, delay changes and rotations; --replay models the delay.
"""Usage: python3 tools/match_timeline.py [--replay] <match.log>

Timeline (default): one line per member per diag row, in time order, with the server's events between them. A page row (C) gives
gfps, ee_busy_ms (the game thread's time per frame), the long frames (fr_len past the first bucket), late animation frames, dropped
audio buffers, the delay and the input latency; a server row (S) gives the delay the server advised, clock_lag, behind_avg and the
slack of the member's proposals. Flags: STARVED (the game thread over 80% of the frame time while the game ran), STALLS (frames
over 2.25 periods or more than 5 dropped audio buffers), BEHIND (clock_lag over 10 frames or behind_avg over 3), HIDDEN (a hidden
tab, or focus under 50%), PRESSURE (the browser's CPU pressure serious or critical). Deaths are read from event=score (slots named
by the server's rows).

--replay: for each member on the server clock, the delay the server advised (time mean over its rows), the same delay modeled with
the one-frame decay (wotm_net_clock.hpp before the decay by spare frames), modeled with the decay by every frame the window had to
spare, and how many rows the second model would have seen a late proposal in. The model works from the rows only: a row's
slack_min_ms, seen at the real delay, moves by a frame period for each frame the model's delay differs; a negative slack raises the
modeled delay by the frames it lacks; a decay needs 10 s since the last change (the 8 s window after the 2 s hold).

Get a match's file with `sh scripts/match_diag.sh <code> --raw` (private coord repo) or from the server's /var/log/wotlane.
Exit status 1 when the log can't be read, 2 on a bad option."""
import math
import sys

MARGIN_MS = 5.0   # wotm_net_clock.hpp kMarginMs
HOLD_S = 10.0     # Slack::kWindow less kRecent plus kHold: the soonest a decay can follow a change


def fields(line):
    out = {}
    for tok in line.split()[1:]:
        if '=' in tok:
            k, v = tok.split('=', 1)
            out[k] = v
    return out


def num(d, k):
    try:
        return float(d[k])
    except (KeyError, ValueError):
        return None


def seconds(stamp):
    """2026-12-07T23:16:21Z -> seconds of the day."""
    hms = stamp[11:19].split(':')
    return int(hms[0]) * 3600 + int(hms[1]) * 60 + int(hms[2])


def read(path):
    rows = []
    with open(path) as f:
        for line in f:
            if len(line) > 20 and line[4] == '-' and line[10] == 'T':
                rows.append((line[11:19], seconds(line), fields(line)))
    return rows


def flags(kind, d):
    out = []
    if kind == 'C':
        hz, busy, gfps = num(d, 'hz') or 60.0, num(d, 'ee_busy_ms'), num(d, 'gfps')
        if busy is not None and gfps and busy > 0.8 * 1000.0 / hz:
            out.append('STARVED')
        lens = [int(x) for x in d.get('fr_len', '').split(',') if x.isdigit()]
        if (len(lens) == 4 and lens[3] > 0) or (num(d, 'au_gaps') or 0) > 5:
            out.append('STALLS')
        if 'hid_s' in d or (num(d, 'focus_pct') is not None and num(d, 'focus_pct') < 50):
            out.append('HIDDEN')
        if d.get('cpu_pressure') in ('serious', 'critical'):
            out.append('PRESSURE')
    else:
        if (num(d, 'clock_lag') or 0) > 10 or (num(d, 'behind_avg') or 0) > 3:
            out.append('BEHIND')
    return out


def show(d, keys):
    return ' '.join('%s=%s' % (k, d[k]) for k in keys if k in d)


def timeline(rows):
    slots = {}
    for _, _, d in rows:
        if d.get('src') == 'server' and 'slot' in d and 'player' in d and 'event' not in d:
            slots[d['slot']] = d['player']
    deaths, kills = [], []   # the score so far (a fight starts at 0)
    for t, _, d in rows:
        ev = d.get('event')
        if ev == 'score':
            now = [int(x) for x in d.get('deaths', '').split(',') if x.isdigit()]
            now_kills = [int(x) for x in d.get('kills', '').split(',') if x.isdigit()]
            before = lambda xs, i: xs[i] if i < len(xs) else 0
            for i, n in enumerate(now):
                if n > before(deaths, i):
                    killer = [slots.get(str(k), 'slot %d' % k) for k in range(len(now_kills)) if k != i and now_kills[k] > before(kills, k)]
                    print('%s -- %s died%s (frame %s)' % (t, slots.get(str(i), 'slot %d' % i),
                                                         ' (killed by %s)' % ', '.join(killer) if killer else '', d.get('frame', '?')))
            deaths, kills = now, now_kills
        elif ev == 'delay':
            print('%s -- %s delay %s -> %s (slack %+d)' % (t, d.get('player'), d.get('from'), d.get('to'), int(num(d, 'slack') or 0)))
        elif ev == 'world_rotate':
            print('%s -- world rotates to stage %s' % (t, d.get('next')))
        elif ev in ('match_start', 'dropped', 'left', 'join', 'desync', 'desync_out', 'drop_in_reserved', 'match_over'):
            print('%s -- %s' % (t, show(d, ['event', 'player', 'players', 'stage', 'hz', 'reason', 'behind_s', 'frame'])))
        elif ev is None and d.get('why') == 'periodic':
            print('%s C %s %s %s' % (t, d.get('player'), show(d, ['gfps', 'ee_busy_ms', 'fr_len', 'late', 'au_gaps', 'delay', 'lat_ms',
                                                                   'cpu_pressure', 'ee_busy_max_ms', 'ee_busy_max_frame']),
                                    ' '.join(flags('C', d))))
        elif ev is None and d.get('src') == 'server' and 'slot' in d:
            print('%s S %s %s %s' % (t, d.get('player'), show(d, ['delay', 'rtt_ms', 'clock_lag', 'behind_avg', 'slack_min_ms',
                                                                   'slack_p10_ms', 'slack_late', 'slack_n']),
                                    ' '.join(flags('S', d))))


def model(items, spare_decay):
    """The modeled delay at each row and how many rows saw a late proposal. items, in time order: ('row', t, real delay, slack_min or
    None, frame ms) and ('rise', t, from, to): a rise the server made. A rise is lateness the model sees too, less the frames its own
    delay already had over the real one"""
    delay, last, out, late = None, None, [], 0
    for item in items:
        if item[0] == 'rise':
            _, t, was, to = item
            if delay is not None:
                delay += max(0, (to - was) - max(0, delay - was))
            last = t
            continue
        _, t, real, least, frame = item
        if delay is None:
            delay = real
        if last is None:
            last = t
        if least is not None:
            sim = least + (delay - real) * frame
            if sim < 0 and least >= 0:   # late only at the model's lower delay (lateness at the real one came as a rise)
                delay += int(math.ceil(-sim / frame))
                last, late = t, late + 1
            elif t - last >= HOLD_S and sim > frame + MARGIN_MS:
                delay = max(1, delay - (int(math.floor((sim - MARGIN_MS) / frame)) if spare_decay else 1))
                last = t
        out.append(delay)
    return out, late


def replay(rows):
    members = {}
    for _, s, d in rows:
        if d.get('event') == 'delay' and 'player' in d and (num(d, 'to') or 0) > (num(d, 'from') or 0):
            members.setdefault(d['player'], []).append(('rise', s, int(num(d, 'from')), int(num(d, 'to'))))
        if d.get('src') == 'server' and 'slot' in d and 'event' not in d and 'clock_lag' in d:
            frame = 1000.0 / (num(d, 'hz') or 60.0)
            members.setdefault(d['player'], []).append(('row', s, int(num(d, 'delay') or 0), num(d, 'slack_min_ms'), frame))
    print('%-12s %8s %8s %8s %6s' % ('member', 'real', 'old', 'spare', 'lates'))
    mean = lambda xs: sum(xs) / len(xs)
    for name, items in members.items():
        real = [item[2] for item in items if item[0] == 'row']
        if not real:
            continue
        old, _ = model(items, False)
        new, lates = model(items, True)
        print('%-12s %8.2f %8.2f %8.2f %6d' % (name, mean(real), mean(old), mean(new), lates))


def main(argv):
    args = argv[1:]
    do_replay = '--replay' in args
    args = [a for a in args if a != '--replay']
    if len(args) != 1 or args[0].startswith('-'):
        print(__doc__, file=sys.stderr)
        return 2
    try:
        rows = read(args[0])
    except OSError as e:
        print('error: cannot read %s: %s' % (args[0], e), file=sys.stderr)
        return 1
    replay(rows) if do_replay else timeline(rows)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
