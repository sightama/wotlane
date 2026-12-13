# The page that sometimes stops at boot under heavy load (2026-12-08 to 13)

The report: a headless page sometimes never reaches the fight at boot (`drawbench.mjs` "no fight after 180 s"), on a loaded machine,
on builds before #416 too. Phones are often slow devices, so a boot that stops under load could be a boot that stops on a phone.

## Method

- `tools/browser_mp_test/bootstall.mjs` (new): boots the built page into an offline AI vs AI fight again and again in one headless,
  muted Chrome, each boot a fresh context, and times it to the first fight frame. It records every request (sent, answered, failed)
  and, for a boot past `--stall` seconds, writes `stall_<n>.txt`: the page's state, each thread's call stack (a DevTools pause on the
  main thread and on every worker), the requests still unanswered, the last 20 answered and the page's log. Each line carries the
  machine's 1-minute load average.
- Runs in a shared `heavy-run` slot, so beside other agents' builds and browser runs: the load the report describes. Desktop context
  and the phone profile (844 x 390, DPR 3, `isMobile`, main thread slowed 4x).
- Every "no fight" was checked against the Mac's power log (`pmset -g log`: `Sleep`, `DarkWake`, `Wake`).

## What the stalls were

Seven boots without a fight were seen while working on #416, #440 and the VAO-bind change. Six of them ran while the Mac was asleep:

- The 8-monster desktop timing on 2026-12-08 failed at 13:10, at a `DarkWake` in the power log; another run failed across the sleep
  from 15:30 to 17:08.
- The chain of 2026-12-10 (from 17:48 the Mac slept, woken in the dark every 5 to 17 minutes): the desktop timing, the Firefox and the
  WebKit checks each failed, and an overnight `bootstall.mjs` run on the phone profile "stalled" 18 boots in 20. Its stall dumps are 15
  to 17 minutes apart and their times match `DarkWake` entries to the minute (21:23, 21:39, 21:56, ...). One request in them took
  "991 s" to answer: the page did not stop, the machine did, and only a dark wake let the timers run for a few seconds.

Asleep, `Date.now()` keeps counting and the harness's timeout fires on the next wake, while the page itself got no time at all. The
monotonic clock (`process.hrtime`, `mach_absolute_time`) stops during sleep, so the difference between the two is the time slept:
`tools/browser_mp_test/lib/sleepclock.mjs`. `bootstall.mjs` reports a boot that saw more than 5 s of sleep apart and doesn't count it as
a stall; drawbench's "no fight after 180 s" says how long the machine slept.

The seventh, on 2026-12-03 at 12:34, has no sleep in the power log. It ran during a network outage; the page's log stops at 3.81 s
after `[snd] bank GAMB loaded`. Its dump wasn't kept and it isn't explained. (The watchdog's "SLOW: 0.5 game frames/s (g_frame=1)" just
before it is printed by every boot, fights that start included.)

## Awake boots

| | boots | stalls | to the fight |
|---|---|---|---|
| desktop context, shared slot | 20 | 0 | 9.3 to 10.0 s |
| phone profile, 4x throttle, shared slot | 5 | 0 | 10.9 to 13.8 s |
| BOOTS_UNDER_LOAD | | | |

The slowest step of a boot is the same everywhere: 1.1 s after the first disc read of the stage (`disc: LSN 294147, 26 sectors`), and
up to 1.9 s after "ready: stage on screen" on the phone profile.

## Open

No awake boot has stalled, under the load of the shared machine. If a stall comes back, `bootstall.mjs` keeps its dump with each
thread's stack and the requests left unanswered: what the 2026-12-03 stall lacked.
