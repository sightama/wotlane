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
modeled delay by the frames it lacks; a decay needs 10 s since the last change (the 8 s window after the 2 s hold). Then slack410 and
lates410: the delay with the slack of PR #410 and its follow-ups (model_slack: the path from the row's round trip level and window
plus at most 2 frames, a rise only when more than a twentieth of a window's frames came late and the member was not behind the
sealed frames, a fall by the window's 5th percentile), and the rows where it counted a late proposal.

Get a match's file with `sh scripts/match_diag.sh <code> --raw` (private coord repo) or from the server's /var/log/wotlane.
Exit status 1 when the log can't be read, 2 on a bad option."""
import math
import sys

MARGIN_MS = 5.0         # wotm_net_clock.hpp kMarginMs
HOLD_S = 10.0           # Slack::kWindow less kRecent plus kHold: the soonest a decay can follow a change
WINDOW_MS = 8000.0      # Slack::kWindow
LATE_SHARE = 0.05       # Slack::kLateShare: a rise needs more than this share of a window's frames late
MAX_SLACK_FRAMES = 2    # kMaxSlackFrames: the most the slack adds to the path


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
        _, t, real, least, frame = item[:5]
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


def advise(rtt_ms, window, frame):
    """wotm_net_clock.hpp adviseDelay: the member's own path in frames, less its rollback window, between 1 and 15"""
    need = 1 + math.ceil((rtt_ms + MARGIN_MS) / frame - 1e-9) - window
    return max(1, min(15, need))


def model_slack(items):
    """The delay with the slack of wotm_net_clock.hpp after PR #410 and its follow-ups, from the rows only (the server's own rises are
    left out): the path from the row's round trip level and window, plus a bias of 2 frames at most; a rise when more than a twentieth
    of a window's frames came late at the model's delay and the member was not behind (clock_lag past its delay plus its window); a fall
    by every frame the window's 5th percentile (else 10th) had to spare beyond the margin, HOLD_S after the last change. Returns the
    delay at each row and how many rows had a late proposal it counted"""
    bias, last, out, late = 0, None, [], 0
    for item in items:
        if item[0] != 'row':
            continue
        _, t, real, least, frame, d = item
        path = advise(num(d, 'rtt_level_ms') or 0, int(num(d, 'rb_budget') or 0), frame)
        delay = max(1, min(15, path + bias))
        last = t if last is None else last
        behind = (num(d, 'clock_lag') or 0) > real + (num(d, 'rb_budget') or 0)
        sim = None if least is None else least + (delay - real) * frame
        tail = num(d, 'slack_p5_ms') if 'slack_p5_ms' in d else num(d, 'slack_p10_ms')
        if sim is not None and sim < 0 and not behind:
            late += 1
            if (num(d, 'slack_late') or 0) > round(LATE_SHARE * WINDOW_MS / frame) and bias < MAX_SLACK_FRAMES:
                bias, last = bias + 1, t
        elif tail is not None and t - last >= HOLD_S and tail + (delay - real) * frame > frame + MARGIN_MS:
            bias = max(1 - path, bias - int(math.floor((tail + (delay - real) * frame - MARGIN_MS) / frame)))
            last = t
        out.append(max(1, min(15, path + bias)))
    return out, late


def replay(rows):
    members = {}
    for _, s, d in rows:
        if d.get('event') == 'delay' and 'player' in d and (num(d, 'to') or 0) > (num(d, 'from') or 0):
            members.setdefault(d['player'], []).append(('rise', s, int(num(d, 'from')), int(num(d, 'to'))))
        if d.get('src') == 'server' and 'slot' in d and 'event' not in d and 'clock_lag' in d:
            frame = 1000.0 / (num(d, 'hz') or 60.0)
            members.setdefault(d['player'], []).append(('row', s, int(num(d, 'delay') or 0), num(d, 'slack_min_ms'), frame, d))
    print('%-12s %8s %8s %8s %6s %8s %8s' % ('member', 'real', 'old', 'spare', 'lates', 'slack410', 'lates410'))
    mean = lambda xs: sum(xs) / len(xs)
    uncounted = False   # a row with a slack but no slack_late: a server before PR #393, whose rows cannot show a rise of slack410
    for name, items in members.items():
        real = [item[2] for item in items if item[0] == 'row']
        if not real:
            continue
        old, _ = model(items, False)
        new, lates = model(items, True)
        rules, rule_lates = model_slack(items)
        uncounted = uncounted or any(item[0] == 'row' and item[3] is not None and 'slack_late' not in item[5] for item in items)
        print('%-12s %8.2f %8.2f %8.2f %6d %8.2f %8d' % (name, mean(real), mean(old), mean(new), lates, mean(rules), rule_lates))
    if uncounted:
        print('slack410: rows with no slack_late (a server before PR #393) cannot show a rise; their late rows are in lates410')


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
