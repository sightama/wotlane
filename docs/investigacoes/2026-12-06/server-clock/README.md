# The server clock (D3): the server's frames are the timeline, and nobody waits for anybody (2026-12-06)

Step D3 of the architecture report (`sightama/architecture-report:docs/investigacoes/2026-12-05/architecture/README.md`, section D3),
built on the server's own copy of every world fight (D4, `docs/investigacoes/2026-12-05/server-sim/README.md`, merged in #310 and #311)
and the tier-1 plan of the prediction spike (`sightama/prediction-spike:docs/investigacoes/2026-12-05/prediction/README.md`, design A).
This is the design and the plan of the PR series; the measurements come with the PRs.

## Summary

- **What changes.** Today a frame runs on every PC once every player's input for it has arrived, each player picks the frame its own
  input applies on (its sample frame plus its delay), and that delay covers the path to the *slowest other* player. With the server
  clock, the server runs a frame clock in real time and **seals** each frame at its deadline with whatever inputs it has: an input that
  came in time applies on the frame its player proposed, a late one on the server's next unsealed frame, a missing one repeats that
  player's previous input. The sealed stream goes to everyone, the sender included, and is the only truth.
- **What it buys.** Nobody waits for anybody: the match runs at real time whatever a member's device or link does. Each member's delay
  covers **its own** round trip to the server only, so a far player no longer raises everyone's delay, and a slow device falls behind
  alone instead of slowing the match.
- **What it costs.** A player's own input is no longer final on its own PC: the server may stamp it a frame or more later than proposed
  (a late packet). A PC without rollback waits for its own inputs to come back sealed, so its felt delay is its own round trip and a
  frame (today: the average of its round trip and the slowest other player's). A far player therefore feels more delay than today, and
  a near one less. A PC with rollback runs its own input at once on its proposed frame and corrects when the stamp differs: its felt
  delay is that less its window (section 3).
- **Where.** Only world fights on a server with `--server-clock` and its copy (`--sim-exe`), and only when every member's build knows it
  (wire level 6). Everything else plays today's lockstep.

## Not the discarded time sync

The time sync (`TODO.md` "Discarded"; `docs/investigacoes/2026-11-24/time-sync/README.md`) kept today's timeline, where every frame
waits for every input, and made the *leading* PC stretch its frames toward the slowest one. Its own conclusion: the leader pays the
slowest device's rate gap as waits or as stretch, and the match runs at the slowest device's pace whatever the leader does.

The server clock removes the wait itself: the server does not wait for an input before sealing a frame, so no PC waits for another's.
No frame is stretched. A PC slower than real time falls behind the server's frames, its own inputs reach the server late and land on
later frames, and it runs the sealed frames as fast as it can to catch up; the others never see its pace. A PC that cannot keep real
time at all is dropped (section 6), as today's holdback drops one that holds the match back, but without the match first running slow.

## 1. The server's frames

- **The clock.** The match's frame period is `proto::frameMs(step)` (33.3 ms at the 30 Hz of a world fight). The server's frame F is
  due at `T0 + F x period` and sealed at its **deadline** `T0 + (F + 1) x period`. `T0` is set when the fight starts moving: the moment
  every member's first proposed input (for the first frame after the neutral start frames) has arrived, or 20 s after the match started
  if some member's game never gets there (a page still loading; it joins the clock late and catches up). Before `T0` nothing is sealed
  past the neutral start frames, as today.
- **Sealing.** On each poll the server seals every frame whose deadline has passed, in order. `wotm_server`'s busy poll waits at most
  5 ms (`Server::kBusyWaitMs`), so a frame is sealed at most a few ms after its deadline; the wait is cut to the next deadline in a
  clock fight.
- **One timeline.** `Match::inputs` (the `InputTimeline` every receiver is fed from) holds sealed frames only. What members send goes
  into a new per-seat **proposal** buffer first. The copy, the watchers, drop-in, the hash check and the summaries read `Match::inputs`
  as today: they see only sealed frames, so none of them changes.

## 2. Stamping

At the seal of frame F, each seat's input for F is:

| The seat | Its input for F |
|---|---|
| A member whose proposal for F arrived by the deadline, and no older one is pending | That proposal |
| A member with proposals for frames before F that arrived after their own deadline (late), with or without one for F | Those proposals merged into one: a button pressed in any of them is pressed (a tap is never lost), the mouse motion summed (none is lost), the sticks and camera settings of the newest. They are consumed |
| A member with no proposal for F or before | Its previous sealed input repeated, with no mouse motion (what every PC predicts anyway) |
| A bot seat, or a joiner's seat before its takeover frame | `PadState::botInput()` |
| A seat that left | Neutral from its drop frame (`InputTimeline::drop`, as today) |

Proposals for frames after F wait for their own seal. A proposal for a frame more than `kMaxProposalLead` (2 s) after the newest sealed
frame is refused (a broken or hostile client cannot make the server hold the future). Each sealed frame goes to every receiver, each
member's own seat included: a member learns from the sealed stream whether its input applied where it proposed it.

## 3. Each member's delay

A member still samples its input at the start of each frame and proposes it for that frame plus its delay (`LocalSchedule`, unchanged:
the delay moves one frame at a time, on a frame whose buttons did not change). The server advises the delay (`proto::Pace`), but from the
member's own figures only:

- **Its own path.** A proposal for frame I sent while the member runs frame G reaches the server half a round trip later. A PC without
  rollback runs G once the server's G came back to it and samples its input at G's end, a frame later, so its proposal is on time when
  `I - G >= 1 + (round trip + margin) / period`. A PC with rollback runs up to its window W frames past its newest sealed frame, so W
  frames less. The advice: `delay = clamp(1 + ceil((rtt + kClockMarginMs) / period) - W, 1, 15)`, with the member's own round trip
  level (`RttWindow`, as today) and its own window (`proto::Window`, as today). `proto::delayCut`, which cut each delay by the
  *others'* windows, does not apply. As today, the advice waits for every member's first second of the fight (what each proposed, since
  every seat is sealed whether its member runs or not).
- **Its measured slack.** The server also measures, for every proposal, how long before its deadline it arrived. A member whose
  proposals arrive late more than once in the last 8 s is advised one frame more at once, unless its round trip rose at the same time
  (the path's part covers that); one whose proposals all arrived with more than a frame plus the margin to spare in the last 8 s (at
  least a quarter of its frames' proposals) is advised one frame less. After its delay moves, the next 2 s of proposals (made before
  the move) do not count. This corrects the formula for what it does not see (the member's own frame time, its send loop, jitter on its
  uplink), and it is the member's own figure too.

**Felt delay** (netcode only, 30 Hz, a frame is 33.3 ms; the local sampling and drawing come on top in both):

| Members' round trips | Today (each: half its own plus half the slowest other's, + 3 ms) | Server clock, no rollback (own round trip and a frame) | Server clock, window 2 |
|---|---|---|---|
| all 60 ms | 2 frames each (67 ms) | 3 each (100 ms) | 1 each (33 ms; the delay is at least 1) |
| 20, 20, 200 ms | near: 4 (133 ms), far: 4 (133 ms) | near: 2 (67 ms), far: 8 (267 ms) | near: 1, far: 6 (200 ms) |
| 20, 20 ms and a device at 80% of real time | everyone at 80% speed (holdback needs under 75% for 15 s) | full speed; the slow device behind and dropped (section 6) | the same |

The near players gain the most; a far player loses against today's average, which is the price of nobody waiting for it (architecture
report D3, "Risks"). Rollback windows win back up to W frames for each PC that affords them. Today's rule leaves out the frame a sample
waits for too: lockstep members make it up by waiting for each other, which the table does not show.

## 4. The members' games

- **Own seat from the server.** In a clock fight (`WOTM_NETCLOCK=1`, from `MATCH clock=1`) `MatchClient` keeps two things for its own
  seat: its proposals (what `pushSample` makes, sent as today's `Input.own`, acknowledged by `Inputs.ackOwn`) and the sealed inputs (in
  the timeline, from the server, as every other seat's). The game reads only the timeline, so a frame runs on the sealed input.
- **Without rollback.** Nothing else changes in the game: `waitFrame` waits for every seat's sealed input, its own included. A press
  shows when its frame comes back sealed: the member's own round trip.
- **With rollback.** The own seat is predicted like the others, but from its own proposal for that frame (the input it sampled) instead
  of the newest sealed one: `MatchClient::prediction(player, frame)`. A press shows at once on its proposed frame; when the sealed stream
  stamps it elsewhere (a late packet) or another seat's input differs from its prediction, the rollback restores and redoes the frames,
  as today. The window W the PC affords (`affordableWindow`, unchanged) is declared to the server as today and lowers its own delay.
- **Paced by the sealed frames.** Today a frame that ran late never gets the time back (the next frame still ends on the vsync grid),
  which is fine when everyone waits for everyone. On the server's clock the vsync grid drifts against the server's frames, and a PC that
  stalled (a hidden tab, a garbage collection, a stage load slower than the others) would be behind for good. So in a clock fight the
  sealed frames pace the game: the vsync pacing wait is skipped while the next frame is already sealed (a PC with rollback: while it is
  less than its window past the sealed frames), as a joiner catching up does today. A PC without rollback runs each frame as soon as it
  is sealed; one with rollback stays its window ahead.

## 5. What changes on the server

- **Relay.** `sendInputs` sends each member every seat's sealed inputs, its own included (today its own seat only before its takeover).
- **Bots.** `fillBots` does nothing in a clock fight: the seal writes the bots' inputs.
- **Drop-in.** A joiner's seat stays the bot's until its takeover frame by the seal's rule (section 2) instead of `onReady` writing bot
  inputs ahead of the clock. The takeover frame is the newest sealed frame plus the joiner's advised delay plus 2, as today.
- **Holdback.** Nobody waits for anybody, so nobody holds the match back: `holdbackTick` and the `HOLD` note are off in a clock fight.
- **Pace.** As section 3. The `Rtt` messages go on as today.
- **Watchers and the copy.** They are fed `Match::inputs` (sealed frames) as today. The spectate delay applies to the sealed frontier.

## 6. Failure modes

| What happens | What the server does |
|---|---|
| A packet arrives late (jitter, a spike) | Its input lands on the next unsealed frame, merged so no press is lost; the member's rollback corrects its own screen; if it keeps happening, its delay rises by one (section 3) |
| A member's link drops for a while | Its seat repeats its last input (a held stick keeps walking), then its proposals arrive late and land at once, merged; nobody else notices |
| A member's device is slower than real time | Its game falls behind the sealed frames; its proposals land later and later. Dropped once its newest hash is more than `kClockBehindMs` (5 s) behind the sealed frontier, with the message today's holdback gives ("your device or connection could not keep up"); `event=dropped why=behind_clock` |
| A member's game is in the background (a hidden tab) | The same rule: back within 5 s, it catches up unpaced; longer, it is dropped as today's holdback drops a background game |
| The copy is out (crash, behind, desync) | The clock does not depend on it: sealing goes on; the referee and donor fall back as today (D4 design, section 7) |
| A member with an older build (wire level under 6) | The world fight runs today's lockstep, logged (`event=clock_off why=old_member`); the server never mixes the two timelines in one fight |
| The server stalls (its own CPU) | It seals every overdue frame at once when it wakes: the members get a burst of frames and catch up |

## 7. Protocol

- **Wire level 6:** `MATCH clock=1` to the members (native `tools/net_lobby.py match_env` and the page's `matchEnv` map it to
  `WOTM_NETCLOCK=1`), and its meaning on the match connection: the server sends a member its own seat's sealed inputs too, and
  `Inputs.ackOwn` is the first of its proposals the server lacks (today: the first frame of its own input it lacks; the same field).
  No new message. Members below level 6 never get `clock=1`.
- **Server flag:** `--server-clock`, effective only with `--sim-exe` and only in the world's fights.
- **Simulation id:** the client and game changes are in files the id hashes (`wotm_net_client.cpp`, `wotm_sync.inc`, `wotm_rollback.inc`),
  so players reload once. The server's side is server-only.

## 8. Proofs

1. **Unit tests** (`wotm_net_test clock_*`): the seal's rules (on time, late and merged, missing and repeated, bots, drops, joiner
   before takeover, the proposal lead cap), sealing at the deadline with no member waiting, the sealed stream identical for every
   receiver, a member whose uplink is held back 150 ms (a test option of `MatchClient`) leaves the others' delays and frame times
   alone, the delay advice from the own round trip and window, the slack correction, the fell-behind drop.
2. **The copy and the members bit for bit** (`tools/copy_selftest.sh --clock`): native members and a joiner, every frame's state hash
   equal to the copy's.
3. **Rollback synctest in a clock fight** (native, `WOTM_ROLLBACK`, mispredicting): state equal on every final frame.
4. **Desync matrix**: Chromium, Firefox and native members in one clock fight, judged against the copy on every hash window.
5. **The far member**: three members, one behind 200 ms of added round trip (the lag proxy of `tools/browser_mp_test/latency.mjs`),
   today's lockstep against the clock: each member's advised delay and measured press-to-screen time, before and after.

## 9. Plan of the PRs

1. This note.
2. **The server's clock and the client's clock mode** (net library only): proposals, sealing, stamping, the relay of every seat, pace
   from the own path and slack, the fell-behind drop, holdback off, `--server-clock`, wire 6 and `MATCH clock=1`; `MatchClient` with the
   own seat from the server and `prediction(player, frame)`. Unit tests (section 8.1).
3. **The game and the pages**: `WOTM_NETCLOCK`, the catch-up rule, rollback's own-seat prediction, `net_lobby.py` and `lobby.js`;
   `copy_selftest.sh --clock`. Proofs 8.2 and 8.3.
4. **Proofs across browsers and the far member** (8.4, 8.5), with the felt delay measured per member before and after.

## 10. Measured

On the M1 Max, with the proofs above (`tools/copy_selftest.sh --clock`, `tools/browser_mp_test/server_copy.mjs --clock`,
`tools/browser_mp_test/latency.mjs --world` and `--clock`), after three review rounds:

- **Bit for bit:** native members and a joiner, with and without rollback (`WOTM_ROLLBACK=2`, mispredicting), their state hashes equal
  to the copy's on every window; a member made to desync at frame 600 is taken out and the rest play on; `tools/synctest.sh`: 2100
  checks, no mismatch. Real Chrome, Firefox and native in one clock fight with a joiner: 15 of 15 checks; three Chrome members with one
  made to desync: 11 of 11.
- **Felt delay, the far member** (`latency.mjs`, three players, round trips 20, 20 and 200 ms through the lag proxy, 5 ms jitter, two
  Chrome pages and Firefox as the far one, 90 s, about 105 presses each; press to screen, the mean of the windows' medians):

  | Player | Lockstep (today) | Server clock |
  |---|---|---|
  | Near (Chrome, 20 ms) | 187 ms, delay 4 | 127 ms, delay 2 (1 to 4) |
  | Near (Chrome, 20 ms) | 187 ms, delay 4 | 125 ms, delay 2 (2 to 4) |
  | Far (Firefox, 200 ms) | 186 ms, delay 4 | 308 ms, delay 8 (7 to 10, the slack adding up to 2) |

  The near players gain about 60 ms; the far one pays about 120 ms, as section 3 expects.
- **A slow page** (headless Chromium drawing in software, its main thread at 1 to 13 animation frames a second): its proposals leave in
  bursts up to a second late, so its slack takes its delay to 15, and as a joiner it stays a second behind the sealed frames and is never
  seated. Nobody else is held back. Today's lockstep would slow the whole fight to it.
