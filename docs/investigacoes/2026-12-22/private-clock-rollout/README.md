# Turning on the private clock in prod (rollout plan)

The private clock (`wotm_server --server-clock --private-clock`, #525/#582; coord switch `WOTLANE_PRIVATE_CLOCK`, coord #44) runs a
private lobby's match on the server's frames, so one friend's bad link or slow device lags only that friend. It has been off in prod since
it was built. This note says what is proven, what blocks turning it on, the checks still missing (with their pass marks written before any
run), the first step in prod, and how to turn it off.

**Recommendation: wait for #124 (#599 server, #602 game: a running private match drops to 30 Hz when a member cannot hold 60). Then
turn it on for all private matches in one release with #602.** Without #124, a 2-player private match (60 Hz) with one device at 75 to
100% of 60 fps gets worse than today. In lockstep the holdback takes a slow member out only under 75% of the match's rate over 15 s
(`wotm_net_holdback.hpp` `kSlowShare`, `kSlowWindowSec`): a device at 50 fps keeps playing, with everyone slowed to 83%. On the clock
the same device falls behind the server's frames and is taken out after about 25 s (`clockBehindMs` 5 s, then `clockLoadMs` 20 s). With
#124 it stays in, at 30 Hz. Matches of 3 or more already run at 30 Hz, so the risk is the 2-player match. Turning it on earlier for 3+
players only would need a new server switch (about 20 lines, not built).

## 1. What is proven, and what is only argued

Proven:
- **Server tests** (`wotm_net_test`, CI green on Linux and Windows at #599 a5cbf22f and #602 cf9a30f8): `private_clock_` 131 checks.
  - A far friend (600 ms round trip) raises only its own delay, at 30 Hz and at 60 Hz.
  - A member stopped 18 s with the prod allowances keeps its seat and catches up about 1,000 frames.
  - A taken-out seat plays neutral; no bot takes it.
  - A member reloading the stage keeps its seat for `clockLoadMs`.
  - With #124: `step_switch_` 119 checks. The switch frame lies past every rollback window (`kMaxClockWindow`), and a stop never switches the match.
- **Native 2-PC checks** on `--server-clock --private-clock` (#598). In every passing run each frame's state was the same on both PCs, and the longest gap in a member's inputs was 1.26 s.
  - `pause_screen`, `quit_match`, `pause_3p`, `rollback_pause`: 1 of 1 each.
  - `rebuild_level`: 3 of 3.
  - `wins_target` (PLAY AGAIN): 3 of 4. The failure was this Mac's load: both games at about 50 fps, clock lag growing to 636 frames, both taken out. That is the 2-player risk above.
- **Browser A/B, Chrome only** (`tools/browser_mp_test/private_clock_ab.sh`): 3 players, round trips 40/40/1500 ms, 60 s, shared slots on a busy Mac, one "on" run.

  | | lockstep (2 runs) | private clock (1 run) |
  |---|---|---|
  | clean players' delay | 15, until the far friend was dropped | 11 in the first window, then 1 |
  | first window input latency | 975-1098 ms | 564-581 ms |
  | network waits, whole match | 10.8-11.6 s | 3.5-4.0 s |
  | the far friend | dropped `reason=slow` after about 25 s | kept, at delay 15 |
- **Coord switch** (coord #44, 262 checks).
  - `WOTLANE_PRIVATE_CLOCK=on|off`, refused with the server clock off.
  - Turning the server clock off, or the copy off when its line carries `--server-clock`, also takes the private clock out.

Only argued (code reading, no run):
- A shared pause longer than the take-out time: dialog frames still step and propose (`docs/ONLINE.md` "Lockstep points").
- Firefox, Brave and phones. The repo's rule asks for Chrome, Firefox and Brave before a speed claim.
- #602 on the real game: only server and unit tests so far. The rollback across the switch frame is reasoned from the step being a function of the frame index and a rollback piece.

## 2. Open findings and issues that touch it

| Finding or issue | Blocks turning it on? |
|---|---|
| #124: no drop to 30 Hz without #599 and #602 (both in review) | **Yes**: 2-player matches with a 75-100% device (above) |
| #599 and #602 review findings, still coming in | **Yes**, as part of #124 |
| Stale pages (wire 15) after the release: their matches get the clock but no switch | No, if page and server ship together (stale-wasm guard). The risk is #124's, for those matches only |
| 60 Hz delay cap 250 ms (`clock::kMaxDelayFrames`): a friend past about 300 ms round trip has late inputs | No: only that friend's controls lag; lockstep lags everyone |
| REBUILD LEVEL logs "second level load ... will desync" in a net match | No: 3 of 3 identical on the clock, the same as lockstep |
| A 2-member desync ends the match (no copy, no referee) | No: the same as lockstep |
| #597, #608 (copy restart, thin watchdog) | No: world fights only |
| Native lobby clients send no wire level | No: they stay in lockstep, as today |
| A client below wire 16 coming into a match after its switch | No: #599 refuses it on every way in (watch, drop-in, the match's Welcome), with the reason |

## 3. Checks still missing (pass marks fixed now)

All run after #602 is merged, on its build, through `heavy-run`.

1. **Synctest across the switch**, headless, about 3 min, one slot (no quiet Mac needed): `sh tools/synctest.sh --back 8 --step 1 --seconds 120 WOTM_STEP_AT=1200`.
   Pass: no `MISMATCH` line, and the log has `[net] the match runs at 30 Hz from frame 1200`.
2. **Determinism across the switch**, about 4 min, one slot: `python3 tools/determinism_check.py --secs 60 --env "WOTM_STEP_AT=900"`.
   Pass: exit 0 (equal hashes) and the switch line in both logs.
3. **Native switch with rollbacks across it**, hidden windows, about 2 min, one slot: `python3 tools/net_checks.py --port 7911 --only step_switch`.
   Pass: exit 0 (states equal on every frame), `[net] the match runs at 30 Hz` and at least one rollback on both PCs.
4. **The six native checks again on #602's build**, about 12 min, **quiet Mac** (a loaded Mac made the false `wins_target` failure):
   `python3 tools/net_checks.py --port 7911 --server-arg=--server-clock --server-arg=--private-clock --only <check>` for `pause_screen`,
   `quit_match`, `pause_3p`, `rollback_pause`, `rebuild_level` and `wins_target` (`wins_target` 3 times).
   Pass: every run exits 0.
5. **Browser A/B in Chrome, Firefox and Brave**, about 15 min a browser (2 rounds), **quiet Mac** (timing); the tabs are headless (no
   `--headed`). `sh tools/browser_mp_test/private_clock_ab.sh --site runtime/web_dist --data runtime/web_data --rounds 2 --exclusive`
   with `--browser chrome`, then `--browser brave`, then `--firefox 3` (every tab in Firefox: no Chromium starts; #618).
   Pass in each browser:
   - the clean players' network waits on the clock are at most half of lockstep's;
   - the far friend is not dropped on the clock;
   - no `event=desync`.
6. **2-player slow device in a browser**, about 5 min, quiet Mac, headless. One page normal, one a slow device: the second page in
   Playwright's Chromium drawing with software GL (#618). The baseline first, with the clock off:
   `node tools/browser_mp_test/latency.mjs --players 2 --software-gl 1 --secs 120 --browser chrome --site runtime/web_dist --data runtime/web_data`,
   then the same with `--server-arg --server-clock --server-arg --private-clock`.
   - **Valid run:** the slow page must hold above 30 and below 60 game frames a second. That is the median `gfps` of its periodic diag
     reports over the fight (`src=client player=P2 why=periodic`, frame above 0, in `<run>/diag/*.log`), in the clock-on run before the
     switch and in the baseline run. A run outside that band
     is void, not failed: repeat it, or slow the page with `--player-env 2:WOTM_FRAMESPIN=<ms>` until it falls inside.
   - **Baseline, expected:** both pages run at about the slow page's rate (lockstep waits for it). Nobody is taken out while the slow page
     holds 75% of 60 (45 or more); under that the holdback takes it out (`reason=slow`).
   - **Pass, clock on:**
     - `event=step_switch` within 15 s of the slow page's first fight frame;
     - no `event=dropped` for that page;
     - both pages reach the end;
     - the normal page keeps 30 game frames a second after the switch.

## 4. First step in prod, and what we watch

The smallest step there is: `WOTLANE_PRIVATE_CLOCK=on` in the release that carries #602 (page and server together). Prod already runs
`--server-clock` for the world. That turns it on for every private match whose members are all at wire level 6 or more. World fights do
not change.

In the first hour, from the server's diag files (`wotm_server --diag-dir`, coord `match_diag.sh`), per private lobby:
- `event=match_start` (count, `hz`), and an `event=clock_start` after each (members at wire 6 or more);
- `event=step_switch` (count, which player);
- `event=dropped reason=behind_clock` and `reason=no_first_frame` (count);
- `event=desync`;
- `event=summary` `delay_max`.

For the baseline, use the same lines from the last 7 days of private matches in lockstep (`reason=slow` take-outs, desyncs).

Turn it off again if any of these happens:
- one `event=desync` in a private match on the clock;
- `reason=behind_clock` and `reason=no_first_frame` take-outs, together, in more than 1 of 10 private matches;
- a private match of wire-6-or-later members with no `clock_start`;
- a player report of a private match that ended or froze.

## 5. Turning it off

`WOTLANE_PRIVATE_CLOCK=off sh scripts/deploy_server.sh <the deployed ref>` (coord). The deploy restarts `wotm_server`
(`systemctl restart wotlane-server`), and **every running match ends at that moment**, private and world alike. The pages go back to the
lobby; there is no live switch. For a turn-off that is not urgent, wait until no match of any kind runs (the lobby list and the world's
fight); a desync forces it at once.

- `WOTLANE_SERVER_CLOCK=off` takes `--private-clock` out with it (coord #44): `wotm_server` refuses `--private-clock` without
  `--server-clock`.
- A pin move to a `wotm_server` older than #599 needs `WOTLANE_PRIVATE_CLOCK=off` in the same or an earlier deploy: such a server runs
  the clock without the drop to 30 Hz, so the 2-player risk is back. One older than #582 would not even start with the flag: it refuses
  any flag it does not know (`wotm_server.cpp` `usage()`), and the deploy would put the previous binary back.
