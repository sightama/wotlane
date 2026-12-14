# The page that sometimes stops at boot under heavy load (2026-12-08 to 13)

The report: a headless page sometimes never reaches the fight at boot (`drawbench.mjs` "no fight after 180 s"), on a loaded machine,
on builds before #416 too. Phones are often slow devices, so a boot that stops under load could be a boot that stops on a phone.

## Method

- `tools/browser_mp_test/bootstall.mjs` (new): boots the built page into an offline AI vs AI fight again and again in one headless,
  muted browser (Chrome, Firefox or WebKit), each boot a fresh context, and times it to the first fight frame, with the machine's
  1-minute load average. It records every request (sent, answered, failed) and, for a boot past `--stall` seconds, writes
  `stall_<n>.txt`: the page's state twice, 2 s apart (`wotmFrames`: whether the render loop still presents), each thread's call stack
  (Chrome: a DevTools pause of the main thread and of every worker, reached through the page's session), the requests still
  unanswered, the last 20 answered and the page's log.
- Runs in a shared `heavy-run` slot, so beside other agents' builds and browser runs: the load the report describes. Desktop context
  and the phone profile (844 x 390, DPR 3, `isMobile`, main thread slowed 4x).
- Every "no fight" was checked against the Mac's power log (`pmset -g log`: `Sleep`, `DarkWake`, `Wake`). While the Mac sleeps it
  wakes "in the dark" every 5 to 17 minutes for a few seconds: the harness's timeout fires at one of those, long after the page got
  its last moment of CPU.
- `tools/browser_mp_test/lib/sleepclock.mjs` (new) tells the two apart in the harnesses: a sleeping Mac freezes every process, so a
  1 s timer in the harness misses its ticks, and a gap of more than 10 s between two ticks is time slept. Node's `process.hrtime`
  can't do it: it kept counting through a sleep (Node 26, libuv 1.53), like `Date.now()`. `bootstall.mjs` reports a boot during
  which the machine slept apart, not as a stall; drawbench's "no fight after 180 s" says how long the machine slept.

## The stalls seen

| when | what | the Mac |
|---|---|---|
| 2026-12-03 12:34 | a smoke run's page: its log stops at 3.81 s, after `[snd] bank GAMB loaded` | awake (during a network outage) |
| 2026-12-08 13:10 | the 8-monster desktop timing | asleep: failed at a `DarkWake` |
| 2026-12-08 15:30 to 17:08 | another timing run | asleep |
| 2026-12-10 18:13, 19:11, 21:06 | the desktop timing, the Firefox check, the WebKit check | asleep: each failed at a `DarkWake` |
| 2026-12-10 21:23 to 2026-12-11 01:58 | an overnight `bootstall.mjs` run, phone profile: 18 boots in 20 | asleep: the dumps are 15 to 17 minutes apart, each at a `DarkWake` (21:23, 21:39, 21:56, ...) |
| 2026-12-13 15:49 | `bootstall.mjs`, desktop context, boot 1 | awake |
| 2026-12-13 15:58 | `bootstall.mjs`, phone profile, boot 1 | awake |
| 2026-12-13 18:06 | the Firefox check | asleep: failed at a `DarkWake` |

The sleeping ones say nothing about the page. One request in the overnight dumps took "991 s" to answer: the machine stopped, not
the page. The WebKit log of 2026-12-10 shows what a sleep does to a boot: the game's own clock went on (`... still in "disc: LSN
294147, 26 sectors" for 1004.2 s`) while the vblank count stood at 72 and the page's clock at 2.76 s.

Three ran awake. The 2026-12-03 one kept no dump. The two of 2026-12-13 hit a bug in the dump itself (Playwright opens DevTools sessions
on pages and frames only, not on workers), which ended both runs before they wrote anything; `bootstall.mjs` now reaches the workers
through the page's session. All three are unexplained.

## Awake boots

| | boots | stalls | to the fight | load average |
|---|---|---|---|---|
| Chrome, desktop context | 20 | 0 | 9.3 to 10.0 s | |
| Chrome, phone profile, 4x throttle | 5 | 0 | 10.9 to 13.8 s | |
| Chrome, phone profile, 4x throttle | 10 | 0 | 10.3 to 12.6 s | 53 to 91 |
| Chrome, desktop context | 10 | 0 | 9.2 to 10.1 s | 29 to 50 |
| Firefox, desktop context | 20 | 0 | 9.0 to 10.6 s | 10 to 15 |
| Chrome, desktop context | 20 | 0 | 9.1 to 10.8 s | 9 to 22 |
| WebKit, desktop context | 10 | 0 | 8.9 to 10.2 s | 14 to 18 |

The slowest step of every boot is the same: 1.1 s after the stage's disc read `disc: LSN 294147, 26 sectors`, where the game runs a
fade (`Shell::FadeScreen`, waiting on vblanks) before it loads the monsters.

## Open

The two awake stalls of 2026-12-13 were each the first boot of a run, and none of the 70 boots after them stalled, in three browsers,
under loads up to 91. If one comes back, `bootstall.mjs` keeps its dump: in a test dump of a page mid-boot, the main thread is in `PS2Runtime::run` (the
render loop), one worker in the vblank clock's timed wait (`EeScheduler::run`'s timer thread), one in the game (`rtMain`).
