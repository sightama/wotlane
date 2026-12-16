# Lane's laggy global world fight on prod (2026-12-15, 22:45 to 22:46 UTC)

Lane and a friend (`boob`) fought in the global world (lobby `WRLD`) on playwotm.com and it was very laggy for Lane. Read only:
the small VM `wotlane-small` journal for `wotlane-server` (the server's `[diag]` lines and the pages' own `DIAG` reports), the copy
VM `wotlane-server` journal for `wotlane-copyhost`, the running server's arguments, and the code the prod binary was built from.
Nothing on prod was changed.

## Cause, in plain words

The fight ran in the old lockstep instead of on the server clock, because the copy VM was asleep when the fight started. In
lockstep every member's input delay covers half its own round trip plus half the slowest other member's, so when boob's connection
went bad (round trip up to 1.5 to 2 s), Lane's delay climbed with it to the 15 frame cap (500 ms at 30 Hz) and Lane's game kept
stopping to wait for boob's inputs. On the clock this does not happen: each member's delay comes from its own round trip and
nobody waits for anybody.

The clock is switched on only when a copy host is connected at the moment the fight starts:

```
// native/net/wotm_net_server.cpp, Server::startMatch (prod binary and today's wip/browser)
const bool clockWanted = cfg_.serverClock && l.world && copyAvailable();
// copyAvailable(): cfg_.simStart || !cfg_.simExe.empty() || copyHost_ >= 0
```

The clock commit (`bac4fbb4`) gated it on the copy being configured (`!cfg_.simExe.empty()`), which was always true on the old
single VM. The copy host commit (`5d9d5805`) changed the gate to `copyAvailable()`, which with a remote copy means "a host is
connected right now". Since the cost cutover (2026-12-14) the copy VM sleeps 15 minutes after the last press and boots only on real
input, so the first world fight after any quiet spell starts with `copyHost_ == -1`: no copy and no clock for that whole fight.
`docs/ONLINE.md` documents this ("No host ... lockstep even with `--server-clock` ... A host that connects mid-fight takes the next
fight"), but the server clock design says the clock itself does not depend on the copy ("The copy is out: the clock does not depend
on it: sealing goes on", `docs/investigacoes/2026-12-06/server-clock/README.md`).

## Evidence

**The fight had no copy.** `22:45:10.360 [server] lobby WRLD: the server's copy of the fight did not start (no-host): the fight goes
on without it` and `event=sim_failed why=no-host`. The copy VM's boots (`journalctl --list-boots`) show it off from 2026-12-14
06:41 until 22:45:41 today.

**The fight ran in lockstep.** Every delay line uses the lockstep format, `lane's delay 14 -> 15 frame(s) (round trip the delay
covers: 61 ms, rollback cut 0)`, and its `event=delay` lines carry `cut=` and no `clock=1`. A clock fight logs `(own round trip ..
ms, window ..: .., slack ..)` and `clock=1`. The prod binary has both strings; the server runs with `--server-clock` (checked in
the running process's arguments).

**The shared delay followed boob, not Lane.** Every delay change hits both members in the same millisecond with the same values.
The lockstep rule (`proto::pathFrames`) is `((own rtt + slowest other rtt) / 2 + 3 ms) / frame`, clamped to 1..15. At
22:45:59, boob's 279 ms level gives Lane `(49 + 279) / 2 + 3 = 167 ms`, 5.03 frames, so 6: the log says `lane's delay 5 -> 6`. At
22:46:12, boob's 1030 ms level gives 549 ms, 17 frames, capped at 15.

**Boob's link, not the server.** The server measured boob's round trip at 268 ms on joining, around 60 ms through 22:45:47, then
202, 262, 279, 363, 401, 594, 801, 1030 and 1542 ms (levels) by 22:46:17, `rtt_max_ms=2035`. Lane's stayed at 35 to 68 ms on the
same server the whole time (`rtt_max_ms=68`). While boob's round trip was 1.2 to 1.7 s, boob's inputs still reached the server
evenly (`in_gap_avg_ms=14`, `in_gap_max_ms=88`), so the extra time was on the path from the server to boob (boob's download side,
most likely the home network: queueing or Wi-Fi retransmits under TCP). The small VM was idle (load 0.08), coturn relayed no voice,
and neither page fetched disc data during the fight (no `disc_net_mb`).

**Both devices kept up.** With no waits both pages ran the match at 30 frames a second (`gfps=29.8` to `30.0`); Lane's
`ee_busy_ms` was 19 to 25 and boob's 13 to 17 per 33 ms frame. One hitch on boob's machine (`ee_busy_max_ms=500.9 vbl_slow=28` at
22:45:52) also stalled Lane in that window, as lockstep does.

## Timeline (UTC, 2026-12-15)

| Time | What | Evidence |
|---|---|---|
| 22:39:26 | Release deploy starts on the Mac: `heavy-run --exclusive -- ... sh scripts/deploy_copy_vm.sh 3db52c31` | Mac process list |
| 22:44:55 | Lane joins `WRLD` (Firefox 161, macOS, M1, 10 cores); the world is Lane alone | `event=join player=lane` |
| 22:45:10 | Fight starts: 8 seats (Lane and 7 bots), stage 9, 30 Hz; copy fails `no-host`, so lockstep | `event=match_start`, `event=sim_failed why=no-host` |
| 22:45:11 | boob joins (Firefox 162, macOS, M1, 6 cores), gets seat 6 (a bot's) | `event=drop_in_reserved` |
| 22:45:12 | Start delay 2 frames (Lane's round trip 50 ms) | `event=start delay=2` |
| 22:45:13 to 15 | Lane donates the fight's state at frame 10: 1,705,996 bytes in 2158 ms (Lane's `raf_max_ms=492`) | `event=drop_in_state` |
| 22:45:15 to 25 | Lane waits 184 times, 3.2 s in all, while boob loads and catches up (Lane's `gfps` 24.8 and 22.4) | Lane's `seq=2`, `seq=3` |
| 22:45:24 | First real input wakes the copy VM (`copy_vm.sh start` ok in 1.1 s) | `event=copy_wake`, `copy_wake_ok` |
| 22:45:25 | boob takes seat 6 at frame 261, 13.5 s after joining; both delays go to 5 (boob's stale 268 ms level) | `event=drop_in_takeover`, `event=delay` |
| 22:45:28 to 47 | Calm: delays 5, 4, 3; both round trips 40 to 70 ms; no waits; Lane's press to screen 187 to 226 ms | `[diag]` per player |
| 22:45:44 | The copy host connects; it takes only the next fight, so it runs nothing | `a copy host connected` |
| 22:45:50 to 55 | boob's device hitches 500 ms; Lane waits 47 times, 1.9 s | boob's `seq=8`, Lane's `seq=8`, `seq=9` |
| 22:45:56 to 22:46:12 | boob's round trip rises 202 to 1030 ms; the shared delay goes 3, 4, 5, 6, 5, 6, 7, 8, 10, 14 | `event=delay` lines |
| 22:46:12 to 17 | Delay 15 (cap, 500 ms); boob's round trip 1250 to 1697 ms, `behind_max=16`; Lane waits 27 times, 3.0 s in 5 s; Lane's press to screen 765 ms (max 865) | Lane's `seq=13`, server `[diag]` |
| 22:46:21 | Lane leaves (frame 1720) | `event=left player=lane` |
| 22:46:25 | boob leaves (frame 1808); match over | `event=match_over` |

Totals (`event=summary`): Lane 69 s, round trip median 49 ms (p95 61, max 68), delay 1 to 15, 290 waits, 12.7 s waited (18% of
the fight). boob 59 s, round trip median 91 ms (p95 1425, max 2035), delay 3 to 15, 31 waits, 7.1 s.

Not in this fight: no take-out, no demotion (both need things lockstep without a copy does not have), no server restart (the small
VM's `wotm_server` has run since 2026-12-13 23:33:20, pid 4807), no copy frame times (the copy host ran no copy).

**The deploy did not overlap.** The 22:39 deploy (`deploy_copy_vm.sh 3db52c31`) was still waiting for the Mac's `heavy-run
--exclusive` slot at 22:48 (its shell in a `sleep 2` loop). The copy VM's only boot today is 22:45:41, which the fight's own wake
started at 22:45:24. The small VM's binary and `server.env` are dated 2026-12-13 and 2026-12-14.

**How often.** Since the cutover every world fight that started with the copy VM asleep ran in lockstep: six on 2026-12-14
between 04:06 and 04:16 (no human input, so no wake) and Lane's fight today. The next fight after a wake gets the copy and the clock
(04:19 on 2026-12-14). With the VM sleeping 15 minutes after the last press, a group's first fight of a session is nearly always a
lockstep fight.

## Fixes

### 1. The clock for every world fight, copy or not (server only)

Gate the clock on the copy being configured again, not on a host being connected now:

```
const bool clockWanted = cfg_.serverClock && l.world;
```

(or keep a configuration check, `cfg_.simStart || !cfg_.simExe.empty() || <a --copy-listen is set>`, if a server without any copy
should stay in lockstep). Nothing in the clock's own path needs the copy: `tickClock` starts the frames on the members' first
proposals or `clockStartWaitMs`; the thin stream already checks `refereeOf(m)` itself; drop-in uses member donors when there is
no copy (as it did in this lockstep fight).

Expected effect: in this fight Lane's delay would have stayed at Lane's own path (2 to 3 frames, at most 2 more of slack), and
Lane would have waited only for Lane's own sealed inputs, so boob's 1.5 s round trip and hitch would have lagged only boob. Without
a copy boob cannot be demoted to a thin player: once boob's game is more than `clockBehindMs` (5 s) behind the sealed frames, and
still is `clockBehindMs` later, boob is taken out (`event=dropped reason=behind_clock`), as on the clock today when the copy is out.

Size: one line plus tests in `wotm_net_test`: a clock fight with no copy host where a far member's round trip rises leaves the near
member's delay at its own path and the near member never waits; a joiner seated from a member donor on the clock with no copy. To
check before shipping: a donor's state on the clock with rollback on (`WOTM_ROLLBACK`) is taken at a sealed frame, not a predicted
one (today rollback is off in prod, so donors' states are sealed states).

### 2. The cold copy: give a running world fight its copy when the host connects

Today a host that connects mid-fight waits for the next fight (up to the 180 s rotation). Start a copy for every running world fight
that has none when a host connects: ask a member for the fight's state as drop-in does (`drop_in_state_asked`, here 1.7 MB in
2.2 s), start the copy on the host from that state, let it catch up on the recorded inputs, then make it the referee, donor and
thin stream source.

Expected effect: the copy (referee, copy donor, demotion to a thin player instead of a drop) is there about 25 s after the first
press (20 s boot, 2 s state, catch up) instead of at the next fight. Size: about 150 to 250 lines (est) in `wotm_net_server.cpp`
and the copy host, plus tests. With fix 1 in place this matters less: the clock already protects the near members; fix 2 restores
the rescue path for the far one.

A cheaper alternative is to wake the copy on a human's world `JOIN` instead of the first press. Here that is 29 s earlier (join
22:44:55, first press 22:45:24), but with a 20 s boot the host would still connect around 22:45:16, after the 22:45:10 start. It
does not fix the first fight and it undoes part of #411's budget protection, so it is not recommended.

### 3. Still open after both: private lobbies

Private lobbies never use the clock (it is world only), so a friend with a bad link still lags everyone in a private match the same
way. Lane's goal (one laggy client never lags the others) needs the clock there too; that is a design step of its own (the clock
without the world's drop-in and rotation), not part of this fix.

## What came of it (2026-12-16)

- **Fix 1** merged in #484: `clockWanted = cfg_.serverClock && l.world`, so a world fight with no copy runs on the clock (members
  donate, the members' quorum judges, a member that falls behind is taken out). The rollback donor check above was not done; rollback
  is still off in prod.
- **Fix 2** merged in #485 (and its game fix for the late copy's `Playing` phase): a host that connects mid-fight starts the copy of a
  running drop-in fight from a member's state. It referees only from a trusted state (two donors alike, or its one donor the only
  member voting), and its Score is never heard. The native proof had it refereeing 4 s after the host connected.
- **Donors behind the clock**, seen on prod after #484 (#492): a member whose share of a joiner's state is still on its way is not
  counted behind; a donor that misses `snapshotTimeoutMs` is never asked again that fight, and a member already past the limit is
  asked only when no other member can send the state (#511).
- **Fix 3** (the clock in private lobbies) is still open.

## Commands used

```
gcloud compute ssh wotlane-small --zone us-east1-b --project heylane-c6002 --tunnel-through-iap \
  --command 'sudo journalctl -u wotlane-server --since "2026-12-15 21:00:00 UTC" --until "2026-12-15 23:10:00 UTC" -o short-iso-precise'
gcloud compute ssh wotlane-server --zone us-east1-b --project heylane-c6002 --tunnel-through-iap \
  --command 'sudo journalctl --list-boots; sudo journalctl -u wotlane-copyhost -b'
```

Coord's `scripts/match_diag.sh` still reads the VM `wotlane-server`, which is now the copy VM; it needs the small VM as its target
(its `vm=` is fixed in the script) before it can summarize a prod match again.
