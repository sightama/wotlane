# Tier 1: rollback against the server's sealed inputs, on by default for devices that afford it (2026-12-07)

Design for tier 1 of the prediction plan (`sightama/prediction-spike:docs/investigacoes/2026-12-05/prediction/README.md`, PR #305,
design A): the full game on a fast device, its own presses applied at once, the other seats predicted, corrected by rollback against the
server's sealed frames (`docs/investigacoes/2026-12-06/server-clock/README.md`, D3, PRs #317, #323, #324). Tier 2 (presentation only:
the camera and a press echo on slow devices and thin clients) is another worker's; this note says only when a device hands over to it.
Base: `wip/browser` at `ef8eb799`. Measurements: `measure.sh` in this folder (section 1 and 5); "est" marks my own estimates.

## Summary

1. **Tier 1 is mostly built.** Rollback already runs on the server clock against the sealed inputs, its own seat predicted from its
   own proposal (#324); nobody turns it on (`WOTM_ROLLBACK` is opt-in), its window stops at 3, and it costs a full simulated frame
   per frame of depth. Tier 1 makes it the default where it pays, deep enough for 150 ms, and cheap enough to afford that depth.
2. **Measured today** (real Chrome and Firefox, local server with `--server-clock` and its copy, a loaded Mac): press to screen 187 ms
   for a 20 ms Chrome player, 227 at 60 ms, 506 for Firefox at 150 ms. With today's rollback (window 2 on Chrome): 140 and 180 ms;
   Firefox gained nothing (window 0 to 1).
3. **The largest lag today is the delay policy, not the netcode.** The clock's slack bias added 1 to 11 frames in every local run and in
   tonight's prod fights: Lane's delay 3 to 11, the steady phone's 3 to 8 (250 to 400 ms), Firefox's 6 to 15 after a late start. It
   counts lateness that comes from the member's own game being behind, rises on any 2 late proposals, and falls a frame per 8 s. Fixing
   it is server only (no player reload) and is the first code step.
4. **Local delay:** a delay of 1 frame is offline's feel (no netcode delay); every frame of window takes a frame off the delay. Zero
   netcode delay needs a window of 1 at a 20 ms round trip, 2 at 50, 4 at 100, 5 at 150 (30 Hz).
5. **Cost:** a redone frame costs a played one (Chrome 15.5 ms on the loaded Mac, 7.5 quiet, at 8 monsters; 16 monsters measured 1.25
   times 8 in synctest, 1.8 times in the headless copy); saving and restoring a state about 1 ms. Against humans who move all the
   time today's per-frame correction affords a window of 2 on a fast desktop Chrome at 8 monsters. **Correcting stick and mouse
   mispredictions every k frames (buttons at once)** brings any depth under 3 simulated frames a frame: a window of 5 or more on a
   fast desktop at 8 monsters, and at 16 if 16 costs near 1.25 times 8. Firefox gets 1 to 3 frames.
6. **A slow member costs the others nothing** (the clock never waits; demonstrated in prod and here). It keeps its path delay (at
   most +2 frames of slack), recovers 2 to 3 s after a hitch, and when it falls behind it is **demoted to a thin player of its own seat**
   (the copy's stream, its camera and presses local) instead of being taken out, and promoted back when its game holds pace.
7. **Joining is instant:** a joiner (and a member whose page loads late) is seated at once on the copy's stream of its seat, its game
   takes the state and catches up hidden, and it switches to its game once at pace, through a second of 20% faster presentation instead
   of a jump. A thin member feels about its round trip plus 70 ms (est), with its camera and presses at once; its stream costs about
   3.5 Mbit/s today at 8 monsters, 2 with the Phase 0 cuts (est from measured records).
8. **The steady phone (target case):** its delay goes from 6 to 8 frames to 3 or 4 by the policy alone (its own windows at delay 4:
   101 to 200 ms); a window of 1 fits in a quiet fight. Below that it needs tier 2's presentation: its 22 ms frames leave no room for
   redone frames against active humans.
9. **Desyncs:** the copy stays the referee; a member whose hash differs is repaired from the copy's state instead of taken out (once;
   twice in 60 s takes it out).
10. **Size and steps:** about 1,300 to 2,000 lines of code and 850 of tests in 7 code steps (section 12). Steps 2 to 4 (about 250 lines:
    the delay policy, rollback on by default, windows past 3) give a near desktop player zero netcode delay and stop the delay climb.

## 0. What exists today

- **The server clock** seals every frame of a world fight at its deadline (`--server-clock`, on in prod). A member's input is a
  proposal for its sample frame plus its delay; the server stamps it on that frame when it came in time, or merges it into the next
  unsealed one when late. Every member gets every seat's sealed inputs, its own included (`docs/ONLINE.md` "The server clock").
- **Rollback already runs on the clock, opt-in.** `WOTM_ROLLBACK=1..3` (`?WOTM_ROLLBACK=` on the page) predicts the other seats as their
  newest sealed input and its own seat as its own proposal (`MatchClient::prediction`, #324), runs up to its window W past its newest
  sealed frame (`wotm_sync::clockBehind`), and on a wrong prediction restores the state before it and redoes the frames to the present
  (`wotm_rollback.inc` `hybrid::correct`). The window comes from measured costs (`affordableWindow`, `WindowChooser`), at most 3
  (`proto::kMaxWindow`), and lowers the member's delay: `clock::adviseDelay = clamp(1 + ceil((rtt + 5) / P) - W, 1, 15)`.
- **Nobody turns it on.** The page and `net_lobby.py` never set `WOTM_ROLLBACK`, so every prod clock fight runs without rollback: a
  member's frame waits for its own sealed input, and a press is felt after the member's own round trip plus a frame.

Tier 1 is therefore not a new netcode. It is today's rollback made the default where it pays, made deep enough to cover a 150 ms
player, made cheap enough to afford that depth, and given a way out (tier 2) and a way back from a desync (repair from the copy).

## 1. Felt delay today (measured)

`measure.sh` runs `tools/browser_mp_test/latency.mjs --clock`: a local `wotm_server --world --server-clock` with its copy (`--sim-exe`,
this commit's `build_dev`), three tabs in the world fight (8 seats, bots in the rest, 30 Hz), each behind its own lag-proxy link
(5 ms jitter), each pressing a button about every 700 ms. P1 and P2 are real Chrome (its GPU), P3 is Firefox; all headless and muted.
Press to screen is the page's own probe (`web/diag.js` `lat_*`); each stage is the mean of the 5 s windows' medians, weighted by
presses. The Mac was shared with other workers (load average 40 to 80), which inflates the sim and present stages and makes pages
send late; the delay stage is the netcode's.

**Today (no rollback, what prod runs), round trips 20, 60, 150 ms** (run `clock_a`), ms:

| Player | Presses | Press to screen | Sample | Delay | Stall | Sim | Present | Delays it ran |
|---|---|---|---|---|---|---|---|---|
| P1, Chrome, 20 ms | 99 | 187 | 18 | 115 | 6 | 17 | 23 | 2 to 4 (7 at the start) |
| P2, Chrome, 60 ms | 103 | 227 | 20 | 147 | 10 | 17 | 27 | 4 to 7 |
| P3, Firefox, 150 ms | 66 | 506 | 14 | 389 | 26 | 26 | 35 | 4, then 11 to 15 |

- The delay stage is about d frames: with the frames paced by the sealed stream, a sample taken at the end of frame G fills G + d,
  which starts d periods later. P1's windows at delay 3 measured 93 ms, at delay 4, 101 to 134.
- **The path needs less than the server set.** `adviseDelay` alone gives P1 2 to 3 and P2 3 to 4; the slack bias added up to 2 more.
  P3 needs 6 to 7 by its path and ran at 11 to 15: its page loaded the stage 4.9 s after the others, and the proposals it sent while
  catching up came late and raised its bias to +8 (section 8.1).
- In prod the near player feels about 126 ms (prod's network and an idle Mac). The same stages scale: an idle Chrome presents in about
  21 ms and samples in about 9 (`docs/investigacoes/2026-12-01/online-latency/README.md` 1.3).

**Today's rollback on the clock** (`WOTM_ROLLBACK=3` on every tab, run `clock_rb_a`, the same round trips), ms:

| Player | Press to screen | Delay stage | Delays it ran | Window it ran | Without rollback (`clock_a`) |
|---|---|---|---|---|---|
| P1, Chrome, 20 ms | 140 | 69 | 1 to 3 | 2 | 187 (delay stage 115) |
| P2, Chrome, 60 ms | 180 | 109 | 2 to 5 | 2 | 227 (147) |
| P3, Firefox, 150 ms | 499 | 371 | 7 to 15 | 0 to 1 | 506 (389) |

- Rollback takes 47 ms off each Chrome player: its window of 2 cuts its delay by 2 frames, less the slack's additions.
- **P1 reached delay 1** (no netcode delay over offline) with its proposals 66 to 68 ms early by the median, and was pushed back to 2
  and 3 by the slack: a few proposals came 2 to 6 ms from their deadline and some late, and two late in 8 s add a frame. On the clock a
  late proposal of a member with rollback costs a correction of its own input by a frame, not a wait: section 8.2 changes the rule.
- Firefox's page started late again and the slack held it at 7 to 15 (section 8.1).
- **Every prediction wrong** (`clock_rbmp_b`, `WOTM_ROLLBACK_MISPREDICT=1`, round trips 150, 60, 20): the Chrome pages rolled back on
  56% of their frames (1.5 frames redone each), their game threads went over the frame (16 ms played plus about 24 ms of redo), fell
  behind, and the slack raised their delays to 3 to 8 (60 ms) and 6 to 11 (150 ms): 260 and 341 ms press to screen. The window rule
  measures the share of frames whose *inputs* changed (13 to 14% here), not the rollbacks a frame actually costs, so it kept 2: the
  window must follow the measured rollback cost (section 6).

## 2. How rollback combines with the sealed inputs

The timeline of one member with round trip `rtt`, frame period P (33.3 ms in a world fight), delay d and window W:

1. The server seals frame F at `T0 + (F + 1) P` and sends it at once; the member has it `rtt / 2` later.
2. The member runs up to W frames past its newest sealed frame: once it has F, it may run up to F + W (`clockBehind` skips the pacing
   wait until then, and `waitThrough` holds it there).
3. At the end of frame G it samples its pad; that sample fills frame G + d (`LocalSchedule`: the first sample, taken after frame 0,
   fills frame d). With d = 1 the press is in the very next frame, as offline: **the felt netcode delay is d - 1 frames.**
4. The proposal for G + d leaves at once and reaches the server `rtt / 2` plus the member's send time later. It is on time when
   `(d + W) P >= rtt + e`, where e is the member's frame and send time and the server's poll (up to about a frame). `adviseDelay`
   writes this as `d = 1 + ceil((rtt + 5) / P) - W` (the leading 1 covers e), and the slack measured at the server corrects it by a
   frame either way.
5. When the sealed F arrives, the predictions frames ran on for F are checked (`PredictedInputs::firstWrong`): the other seats' (their
   newest input repeated) and its own (its proposal). A bot seat is the constant bot mark: never wrong. The first wrong frame is
   restored and the frames up to the present are redone, hidden. Only final frames (every seat sealed) are hashed.

What goes wrong, and what the member sees:

| Event | Effect |
|---|---|
| Another seat's input changed (a press, a stick, the mouse) | Rollback from that frame: the other monster jumps to where it is; the member's own monster moves only if the change reached it (a hit, a grab, a push) |
| The member's own proposal came late (jitter, a spike) | The server merges it into a later frame: the correction moves the member's own action a frame or two later on screen. The slack advice keeps this rare (two late in 8 s raise the delay a frame) |
| The member falls more than W frames behind the sealed frames | It runs unpaced until back within W (`clockBehind`), as today |

## 3. The local input delay

Felt netcode delay L = d - 1 frames, and d = max(1, 1 + ceil((rtt + 5) / P) - W) plus the slack's correction. So:

- **L = 0 needs W = ceil((rtt + 5) / P)**, and every frame of window below that adds a frame (33.3 ms) to what the member feels.
- d's floor is 1 already (L = 0): no change to `LocalSchedule` or `adviseDelay`'s floor is needed. A delay of 0 cannot exist (the sample
  is taken after the frame it would fill has run).
- Target: L of 0 to 2 frames (0 to 67 ms of netcode on top of the sampling, the frame and the present).

## 4. The depth a member needs

At 30 Hz (P = 33.3 ms), the window W for each target, from `adviseDelay` without the slack's correction (a jittery path adds a frame
through the slack):

| Round trip | ceil((rtt + 5) / P) | W for L = 0 | W for L = 1 | W for L = 2 | Without rollback (W = 0) |
|---|---|---|---|---|---|
| 20 ms | 1 | 1 | 0 | 0 | L = 1 |
| 50 ms | 2 | 2 | 1 | 0 | L = 2 |
| 100 ms | 4 | 4 | 3 | 2 | L = 4 |
| 150 ms | 5 | 5 | 4 | 3 | L = 5 |

- Today's cap of 3 (`proto::kMaxWindow`) gives L = 0 up to about 95 ms and L = 2 at 150 ms, *if* the device affords 3 (section 5).
- A window past 3 is safe on the clock: the cap exists because in lockstep a window cuts the *other* players' delays (`delayCut`, "a
  bigger one would cut everyone else's delay to 1 frame"); on the clock a window lowers only its own member's delay.
- **Memory:** the PC keeps W + 2 states plus one for timing (`g_slots.resize(g_cap + 2)`), each the guest RAM in use: about 40 MB, 47
  with 8 monsters (`docs/ONLINE.md` "Rollback", "State"). W = 5: about 330 MB; W = 8: about 470 MB, of a wasm heap capped at 2 GB
  (`-sMAXIMUM_MEMORY=2GB`). The slots are sized by the cap, not by the window run, so the cap must follow the device's memory.

## 5. What a rollback frame costs (measured)

**In the world fights of section 1** (8 monsters, 30 Hz, the pages drawing, load average 40 to 55), today's rollback logs its own
costs every 300 frames (`[rollback] frame N: played, save, restore, redone ...`, `wotm_rollback.inc` `measure`); ranges of those
windows, ms:

| Page | Played frame | Redone frame | Save | Restore | Other seats' inputs changed | Rollbacks | Window it afforded |
|---|---|---|---|---|---|---|---|
| Chrome (P1, P2) | 15.2 to 16.0 | 14.9 to 15.9 | 0.30 to 0.32 | 0.27 to 0.29 | 13 to 15% of frames | 13 to 14% of frames, 2.6 frames redone each | 2 |
| Firefox (P3) | 23.8 to 24.8 | 23.2 to 24.5 | 0.46 to 0.50 | 0.32 to 0.36 | 15% | 5%, 1.5 frames each | 1 |

- A redone frame costs what a played one does (within 4%): the drawing is on another thread either way.
- Save and restore are 2% of a frame (paged snapshots, `docs/investigacoes/2026-12-02/rollback-paged/`): the cost of depth is the
  redone frames, nothing else.
- The inputs changed on 13 to 15% of frames because the other seats were bots (never wrong) and two pages pressing a button every
  700 ms. A human with a mouse or a stick changes input on nearly every frame (`docs/ONLINE.md` "Rollback").

**8 against 16 monsters** (`measure.sh` cost runs: `tools/scale_measure.sh`, rollback's synctest going 2 frames back at every frame of
an AI-only fight on Central at the 30 Hz step, `WOTM_PLAYERS` 8 and 16 as in a world fight, 150 s each, one heavy-run job, load
average 9 to 38; Chromium is Playwright's bundled one, headless; means of the 300-frame windows, ms):

| Engine | Monsters | Redone frame | Played frame | Save | Restore | Checks, mismatches |
|---|---|---|---|---|---|---|
| native | 8 | 8.92 | 9.63 | 0.43 | 0.42 | 2,700, 0 |
| native | 16 | 11.29 | 12.21 | 0.53 | 0.52 | 2,700, 0 |
| Chromium | 8 | 13.34 | 14.56 | 0.47 | 0.48 | 2,400, 0 |
| Chromium | 16 | 16.66 | 17.77 | 0.57 | 0.52 | 2,100, 0 |
| Firefox | 8 | 20.68 | 22.06 | 0.70 | 0.49 | 1,800, 0 |
| Firefox | 16 | 26.29 | 28.39 | 0.86 | 0.60 | 1,500, 0 |

- 16 monsters cost 1.25 to 1.27 times 8 in every engine here. The headless copy measured 1.8 times (7.4 and 13.5 ms,
  `docs/investigacoes/2026-12-06/past-16/README.md`, 4 players and 12 AIs); the tables below take 16 as 1.25 to 1.8 times 8.
- Save and restore stay under 1 ms at 16 monsters.

**On a quiet machine** (earlier runs of the same rollback): a simulated frame at 8 monsters costs 7.45 ms in Chrome and 11.05 in Firefox
on this M1 Max (`docs/investigacoes/2026-12-01/sim-speed/README.md`); players' Windows PCs run Firefox 3 to 4.5 times slower.

**The window each affords** (`affordableWindow`: played + save + the rollback share x (restore + W redone) within 90% of the frame,
30 ms; q is the share of frames that roll back):

| Device, monsters | Frame | q = 0.14 (this run) | q = 1 (humans moving all the time), today | q = 1, corrections every k frames (section 6) |
|---|---|---|---|---|
| Chrome, quiet M1 Max, 8 | 7.5 | 4 | 2 | 5 and more (2.8 simulated frames a frame at k = W: 21 ms) |
| Firefox, quiet M1 Max, 8 | 11 | 3 | 1 | 3 (2.7 x 11 = 29 ms) |
| Chrome, loaded (this run), 8 | 15.5 | 2 (measured) | 0 | 0 (the floor is 2 x 15.5 = 31 ms) |
| Chrome, quiet M1 Max, 16 | 9.4 to 13.5 | 2 to 3 | 1 to 2 | 1 to 5 and more (2.8 x 9.4 = 26 ms; at 13.5 only the floor's 2 frames fit) |
| Firefox, quiet, 16 | 14 to 20 | 1 to 2 | 0 to 1 | 0 to 1 |
| Players' Windows PCs, Firefox, 8 | 33 to 50 | 0 | 0 | 0 (cannot keep real time) |
| The steady phone of section 8.5, 8 | 20 to 27 | 1 at 22 ms or less, else 0 | 0 | 0 |

So, with the deferred corrections, **tier 1 at full depth (L = 0 up to 150 ms) is a fast desktop browser at 8 monsters**, and at 16
if 16 costs near the 1.25 times measured here; Firefox on a fast Mac gets L = 0 up to about 95 ms at 8 and a frame at 16. Every other
device is tier 2 or thin (sections 7 and 8). The window is measured on the device all fight long,
so a phone in a fight of bots and one quiet human still gets a frame.

## 6. Making the depth affordable: one correction every k frames

Today every wrong prediction is corrected at the next frame boundary. With W frames predicted and another human changing an input on
almost every frame (a mouse or a stick: `docs/ONLINE.md` "Rollback", q near 1), each frame redoes about W frames: the game thread
runs about W + 1 simulated frames a frame, and the depth a device affords is about its budget over one frame's cost, less one.

**Proposal:** a wrong prediction may wait up to k frames before it is corrected. One correction then redoes every frame since the
oldest wrong one, W + k - 1 frames, once every k frames:

| | Simulated frames per frame (q = 1) | W = 3 | W = 5 |
|---|---|---|---|
| Today (k = 1) | 1 + W | 4 | 6 |
| k = 2 | 1 + (W + 1) / 2 | 3 | 4 |
| k = W | 1 + (2W - 1) / W | 2.7 | 2.8 |

So the cost of depth falls from linear in W to under 3 simulated frames a frame, at the price of a wrong prediction staying on
screen up to k frames longer (k = 2: 67 ms more for another monster's turn or step to show) and a larger jump when it is corrected.

- **Which corrections wait.** Waiting suits a stick or the mouse (another monster's walk drifts a little), not a press (an attack, a
  jump, a grab, a guard: the member must see those at once). Rule: a wrong prediction that differs in a button is corrected at the next
  boundary as today; one that differs only in the sticks, the mouse or the camera settings waits up to k frames. The cost then follows
  the share of frames where another seat's *buttons* changed, which is far below q.
- **Choosing k.** `affordableWindow` gains k: the smallest k (1 first) with which the window that covers the member's path fits the
  budget, from the same measured costs and the *measured* rollbacks a frame (corrections and the frames each redid), not the share of
  frames whose inputs changed: the every-prediction-wrong run of section 1 kept a window of 2 on a 13% input-change share while it rolled
  back on 56% of its frames, and fell behind.
- **Exactness is untouched.** A frame is final only after every prediction it ran on was checked and, if wrong, redone: the deferred
  frames are not hashed, recorded or reported until their correction. The final-frame hash comes up to k frames later.
- **Memory:** a correction may restore a state up to W + k frames old: W + k + 2 slots.

What it cannot fix: the floor of 2 simulated frames a frame (every frame is simulated once predicted and once final). A device whose
frame costs over half its budget affords no depth at all.

## 7. When a device falls back to tier 2

A member is in tier 1 while its measured window is at least 1 (`WindowChooser`, every 300 frames): its own presses then show at least a
frame sooner than without rollback. It falls back:

| Condition | What it runs |
|---|---|
| Window 0 for two measuring windows (the frame plus one redo does not fit) | The clock without rollback (each frame waits for its sealed inputs), with tier 2's presentation prediction on top |
| The states cannot be had (memory) | The cap is sized from the device's memory before the fight, and a device without room for one window runs without rollback. Today nothing handles it: a state that cannot be allocated aborts the game |
| Its game falls behind the sealed frames (`clock_lag` growing) even at window 0 | Demoted to a thin player (section 8) |

A phone is not ruled out by name: the measured costs decide, as for any device. In practice a phone in an 8-monster world fight has
no room: the steady Android phone of section 8.5 ran its game thread at 20 to 27 ms of every 33.3 ms frame, and one redone frame
costs about as much again.

The page learns the window from `wotmWebRollbackStats` (already in `web/diag.js` as `rbOn` and `rbWindow`); tier 2 keys on it.
The window is re-measured all fight: a device that heats up or a fight that grows from 8 to 16 monsters moves between tiers.

## 8. A slow member: what it costs the others, what it feels, and demotion instead of a drop

Lane's requirement (2026-12-07): every client runs seamlessly, and one laggy or starved client never makes the others lag.

### 8.1 What happens today (prod and local evidence)

- **Prod, 2026-12-07 23:14 UTC** (`/var/log/wotlane/20261207-231433-WRLD-match.log`, two Mac players, round trips 36 to 63 ms, no
  rollback): the path alone gives each a delay of 3 (`adviseDelay`). The slack bias took Lane's to 11 frames (slack +8) and Shambo's to 8
  over two minutes, coming back one frame at a time. Lane's page ran 30 game frames a second at 14 ms a frame while its delay climbed:
  the lateness came from its page's sends and stalls, not from a device slower than real time.
- **Prod, 23:17 UTC** (`20261207-231750-WRLD-match.log`, 8 monsters with the glass, grow and kills modifiers): both game threads ran
  13 to 22 frames a second (45 to 76 ms a frame against 33.3); delays 2 to 7 and 8 by the slack; both taken out `behind_clock` at 8.9 s
  and 7.0 s behind, 15 and 17 s into the fight.
- **Local, `measure.sh` clock_a** (Firefox at 150 ms): its page loaded the stage 146 frames (4.9 s) after the others and caught up
  unpaced; the proposals it sent while behind came late, so the slack raised its delay to 15. Once caught up its proposals had
  300 ms (9 frames) to spare for the rest of the run, and its delay came down from 15 to 12 in 40 s. Its press-to-screen was 506 ms,
  of which the delay stage was 389.

The causes, in the code (`native/net/wotm_net_clock.hpp`, server only: no player reloads):
1. `Slack` counts every late proposal, including those of a member whose own game is behind the sealed frames (a slow stage load, a
   hitch, a background tab). A higher delay does not help that member: its game is behind, not its link.
2. The bias rises a frame for every 2 late proposals (2 s hold between) up to the 15-frame cap, and falls one frame per full 8 s window
   in which every proposal had more than a frame plus 5 ms to spare: 8 frames back takes over 64 s (the "minute-long tail").
3. A member slower than real time is taken out 5 s behind (`clockBehindMs`), after the first 10 s (`clockGraceMs`).

What the others pay today: nothing in pace. The server's frames are sealed on time whatever a member does (both prod fights sealed
every frame; nobody waited), and no member's delay depends on another's. They see the slow member's own monster act on its late,
merged inputs.

### 8.2 The design

| Case | Rule | Bound |
|---|---|---|
| A proposal is late while the member's own game trails the sealed frames (`clock_lag` past its delay plus its window) | Not counted as slack: the delay stays at its path value | The delay never rises for a hitch or a slow load |
| Proposals late on a healthy game (uplink jitter, a busy page) | The slack bias rises a frame when more than 5% of the last 8 s of proposals came late (not on any 2), capped at +2 frames. A late proposal costs only that press a frame later (the seal merges it); a frame of delay costs every press | Delay at most path + 2 |
| The member's proposals have room again | The bias falls at once by what the room allows: `floor((p5 - 5 ms) / P)` frames, p5 the 5th percentile of the last 2 s of proposals' slack, not one frame per 8 s that every proposal must clear | Back to the path delay 2 to 3 s after the lateness stops |
| A hitch (GC, tab switch, slow load): behind, but its game runs faster than real time | Catches up unpaced, as today | Behind for about h x 30 / (its frame rate - 30) s after a hitch of h s |
| Slower than real time: more than 10 frames behind and not gaining over the last second, or more than 2 s behind | **Demoted** to a thin player for its seat (below) instead of taken out | Never taken out while the copy draws its seat; the picture moves forward by at most its trail (section 8.3) |
| Demoted, and its game back at the sealed frames at pace for 2 s | **Promoted**: back to a member that runs the game (section 8.3) | No jump: a second of 20% faster presentation |

**Demotion** reuses thin players (`docs/ONLINE.md` "Thin players", wire 10): the seat stays the member's (no leave, no bot takeover,
no score reset); it sends proposals on a thin player's schedule (`sampleDue`) and draws the copy's frames of its seat, its camera
turned locally and its presses echoed at once (tier 2's presentation). Its gameplay then shows after about its round trip plus 70 ms
(section 8.3), which is what a device slower than real time can have at all. Its game keeps catching up in the background when it
can (a hitch, a tab back in focus); a device slower than real time stops it, which frees the CPU its drawing needs. A member at wire
level below 10, a fight whose copy is out, or a seat past the 8 a copy draws cannot be demoted: those keep today's take-out.

**Promotion** is section 8.3's switch: once its game (still running, or given the state again by the copy, which is already the only
donor) holds the sealed frames at pace for 2 s. A game that was stopped retries at most every 30 s, and a second demotion within 30 s
keeps it thin for the rest of that fight (no flapping); the next fight starts it as a member again.

**What the others pay: nothing.** The clock never waits; a demotion or promotion changes no other member's timeline or delay. The
server pays one more stream for each demoted member (packing 0.25 to 0.5 ms a frame on its thread, `docs/ONLINE.md` "Thin
spectators") and the copy draws one more seat (0.1 to 0.4 ms a frame). With tier 1, the others' rollback redoes frames when a slow
member's late input lands, as for any input change: bounded by their own window.

Applied to the prod evidence: in the 23:14 fight Lane's delay would have stayed at 3 to 5 instead of reaching 11; in the 23:17 fight both
Macs would have been demoted about 11 s in (10 s grace, then 10 frames behind and not gaining) and played on from the copy's frames
instead of being taken out at 15 and 17 s. With section 8.3, neither would have run the fight's first seconds on its own slow game at
all: both would have started on the stream and stayed there.

### 8.3 Joining: the stream at once, the game in the background

Lane's requirement (2026-12-07): joining is instant, with no visible catch-up and no tie between the link's latency and the frame
rate. Today a joiner waits for the fight's state (`SnapshotAsk`, the copy donates 4 to 6 MB raw), restores it and runs the frames
since then unpaced on screen (the visible fast-forward), and takes its seat only after (`Takeover`). A slow device's catch-up is as
long as its frame rate makes it.

The design makes every member start, and fall back, as a thin player of its own seat. One rule covers the joiner, the member whose
page loads the stage late at a fight's start (the Firefox page of section 1, 4.9 s late) and the member that falls behind: **a member
draws its own game only while its game runs at the sealed frames at pace; otherwise it draws the copy's stream of its seat.**

1. **Seated at once.** The joiner takes its seat as a thin player does today (`MATCH ... join=1 thin=1`: a bot's seat, no state, its
   inputs from the frame being sealed, `ThinStart`). Its page draws the copy's frames of its seat from the first one that arrives,
   with tier 2's presentation (its camera turned by its own stick and mouse ahead of the copy's, its presses echoed at once). It plays
   from the first second; nothing waits for the state.
2. **The game in the background.** Its game loads the stage (a thin player's game already stops at the fight's first frame), asks for
   the state from the copy, restores it and runs to the sealed frames hidden: no drawing, no sound, unpaced, on the game thread while
   the page draws the stream. Its proposals keep coming from the thin sampling until the switch, so its seat never changes hands.
3. **The switch to the game (promotion)** happens once its game has reached the sealed frames and held its pace (at least 95% of the
   frame rate, frames within its window of the sealed ones) for 2 s. The game and the copy compute the same states bit for bit, so the
   picture can change source without a jump, except in time: the stream shows the copy's frame about `rtt / 2 + 2` frames behind the
   sealed ones, and the game runs at or past them. So the game first shows its frames at the stream's moment (the frame after the
   last stream frame drawn) and then gains the difference by showing frames 20% faster (one frame in five skipped by the presentation,
   not by the game) for about a second: a slight speed-up instead of a jump. Its own proposals switch from the thin schedule to its
   game's (`LocalSchedule` from the next frame due).
4. **The switch back (demotion)** when it falls behind (section 8.2): its game stops at a frame boundary and the stream takes over.
   The stream keeps only the newest frame, so this one is a cut forward by the member's trail (at most 10 frames, 0.33 s, with the rule
   above; up to 2 s for a device that stalls outright). Its game may keep catching up in the background and be promoted again; after a
   second demotion within 30 s it stays thin for the rest of the fight.

**What a thin member feels** (est, from the stages measured above and in `docs/ONLINE.md` "Thin spectators"): its press applies on the
frame its proposal reaches (its path delay, as a member without rollback: `1 + ceil((rtt + 5) / P)` frames from its sample); the copy
runs that frame within about 15 ms of its seal (its frame cost; it trails the frontier by its loopback hop), records it (0.2 ms), the
server packs it (0.25 to 0.5 ms) and it reaches the page `rtt / 2` plus its transfer time later, to be drawn at the next animation
frame. About `rtt + 70` ms in all: 130 ms at a 60 ms round trip, 220 ms at 150 ms. Its camera turns and its press rings show at once
(tier 2). Its frame rate is the stream's (30 a second) whatever its device or link: a slow link delays the picture, it does not slow it.

**What it costs** (measured: section 8.4): the stream's bandwidth per thin member, the server's packing per member (0.25 to 0.5 ms a
frame on its thread) and the copy's drawing of one more seat (0.1 to 0.4 ms a frame). The copy draws at most 8 seats
(`proto::kSceneSeats`), so a joiner in seats 9 to 16 cannot start thin: it joins as today.

### 8.4 The stream's bandwidth per thin member

Today's stream is quantized and packed with zstd against the frame before (merged: `docs/ONLINE.md` "Thin spectators"); the area of
interest is the thin Phase 0 work in progress. Measured on whole-scene records (`docs/investigacoes/2026-12-05/scale-measurements/`,
section (c), 30 Hz, Mbit/s per thin member):

| Stream | 8 monsters | 16 monsters (est) |
|---|---|---|
| Whole scene, packed | 6.4 | 11 |
| Quantized, packed (what runs today) | about 3.5 (est: the quantization's measured share, 0.54, applied to the whole scene) | about 6 |
| Area of interest and quantized, packed (Phase 0) | 2.0 | 3.3 |

- A joiner streams only until its promotion: a few seconds (its state's transfer, 4 to 6 MB raw, and its catch-up), so a join costs
  about 1 to 2 MB of stream on top of the state. A demoted member streams until it is promoted or the fight ends.
- The server's egress for 8 members all on the stream at once (a fight's start on slow pages): about 16 to 28 Mbit/s; the copy draws
  at most 8 seats.
- My own measurement of today's stream (`measure.sh` thin runs, `server_copy.mjs --clock --thin --thin-player`) did not complete: at 8
  monsters the copy stopped after frame 31 in thin-stream mode and was taken out as behind after 5 s (load average 40 to 74), at 16 a
  page timed out. The thin Phase 0 owner's measurements replace the estimates above.

### 8.5 A steady phone: the target case

The second player of the 23:14 fight (Shambo in the log: Android Chrome, the fight's 30 Hz member, round trip 46 to 66 ms) was steady
all fight: 29 to 31 game frames a second, its game thread busy 20 to 27 ms of each 33.3 ms frame, `clock_lag` 1 to 4 frames. Yet its
delay sat at 6 to 8 frames from the second minute on (press to screen 250 to 400 ms in those windows), and it waited on 30 to 110 of
every 150 frames for a sealed frame.

- **Its path needs a delay of 3** (`1 + ceil((60 + 5) / 33.3)`). Its proposals arrived with 75 to 207 ms (2 to 6 frames) to spare by the
  median, and the least of them with 12 to 172 ms: at delay 7 a delay of 3 or 4 would have been on time for nearly all of them.
- **The slack held it up:** two late proposals in 8 s (a phone's network hiccup: gaps between its packets up to 129 ms) add a frame,
  and only a full 8 s with *every* proposal a frame plus 5 ms early takes one off. A phone always has an outlier, so the bias ratchets.
- **Rollback cannot take it to zero:** a window of 1 needs a played frame plus one redone frame (about 22 + 20 ms) whenever another
  seat's input changes. Against a human who moves all the time it has no room, with or without the deferred corrections of section 6
  (their floor is two simulated frames a frame). In a quiet fight (bots and a human pressing now and then, rollbacks on 14% of frames)
  it fits a window of 1 at 22 ms a frame or less (section 5): one frame off, measured on the device.

What the design gives it: the slack rules of section 8.2 plus a rise that needs a share of late proposals (more than 5% in 8 s) rather
than two, and a fall when 95% of them have a frame plus the margin to spare. Its delay then stays at 3 or 4: its own windows at delay
4 measured 101 to 200 ms press to screen, against 250 to 400 at 6 to 8. That is 2 frames of netcode (67 ms) over offline (1 frame in a
quiet fight, with a window of 1), the floor for a device that cannot afford redone frames. Below that it needs tier 2: its camera
turned locally and its presses echoed at once (`docs/ONLINE.md` "Thin players" already does both for thin players), which make the
controls feel instant while the monster's actions come 1 or 2 frames later. A steady *desktop* with the same round trip (section 5)
affords a window of 2 or more and plays at delay 1: nothing over offline.

## 9. Desyncs, with the server's copy as referee

Today the copy's state hash decides every frame where a member holds it: a member whose final-frame hash differs is taken out ("your game
went out of sync") and rejoins by hand (`docs/ONLINE.md` "The server's copy"). Rollback adds ways to desync that lockstep never
exercises (host state a restore does not bring back; `WOTM_ROLLBACK_VERIFY` and the synctests exist for that), and a deeper window
restores more often. Tier 1 keeps the referee and replaces the take-out with a **repair**:

1. The server sees member M's hash differ from the copy's at frame F.
2. It asks the copy for its state at a frame (the drop-in donor path: the copy is already the only donor) and sends it to M, with the
   blocks that differed (today's desync report).
3. M loads it at a frame boundary as a joiner does (`wotm_dropin` decode, restore), drops its kept states and predictions, and runs to
   its present from the sealed inputs, unpaced.
4. A second repair of the same member within 60 s takes it out as today: a member that keeps diverging has a bug to fix, not to hide.
   Every repair writes `event=repair` with the differing blocks, so the bug still reaches the logs.

A repair costs a state transfer (4 to 6 MB raw, about 1 to 2 MB compressed, PR #283) and a hitch of about a second. It is the last step:
desyncs are rare today (the matrices pass) and the take-out is safe.

## 10. Simulation id and wire

- **Simulation id:** `wotm_rollback.inc`, `wotm_sync.inc`, `wotm_prediction.hpp`, `wotm_net_client.cpp` and `wotm_net_proto.hpp` are
  in `SIMULATION` (`tools/build_id.py`): each game-side step forks the id and players reload once. `web/lobby.js` and
  `tools/net_lobby.py` are not. Rollback is timing only, never in the config hash (`web/pageenv.js`): members with and without it play
  together.
- **Wire:** steps 2 to 5 need no wire level. The `Window` message already carries a byte; today's reader clamps it to 3 for both
  sides (`proto::decode`, `kMaxWindow`). The clamp moves to the lockstep use (`delayCut`), and on the clock the server takes up to the
  new cap. An older server clamps a new member's window to 3 (it advises a higher delay than needed, nothing breaks); an older member
  never sends more than 3. Demotion and promotion (step 6) and the repair (step 7) add messages: wire level 11; a member below it keeps
  today's take-out. On a demotion retry, a newer client sends `Promote{kNoFrame}` (`requestPromoteState`) to ask the copy for a fresh
  state without a wire bump; against an older server that ignores `kNoFrame`, the client waits out `StateWaitWatch` (25 s with no
  progress) on the stream before staying thin, so deploy the server before or with the page when enabling `WOTM_STREAMFIRST`.
- **The delay policy** (step 2) is in `wotm_net_clock.hpp` and the server, both `SERVER_ONLY`: a server deploy, no player reload.

## 11. Size (est)

| Step | Code | Tests | Simulation id |
|---|---|---|---|
| 2. The delay policy for slow and steady members (server) | 80 to 120 | 120 | Kept (server only) |
| 3. Rollback on by default on the clock | 40 to 60 | 60 | Forks |
| 4. Windows past 3 on the clock | 60 to 80 | 80 | Forks |
| 5. Corrections every k frames | 200 to 300 | 150 | Forks |
| 6. The stream first: join as a thin player, promotion, demotion | 600 to 900 | 300 | Forks (client), wire 11 |
| 7. Repair from the copy | 300 to 500 | 150 | Forks, wire 11 |

About 1,300 to 2,000 lines of code and 850 of tests, against the 2,700 lines of today's rollback that carry over unchanged. Steps 2
to 4 alone (about 250 lines) give a near desktop player zero netcode delay and stop the delay climb of section 8.

## 12. Steps as small PRs

Each code step is test first: the decision in a pure function or class in a header (`wotm_net_clock.hpp`, `wotm_prediction.hpp`,
`wotm_net_proto.hpp`) with `wotm_net_test` cases, then the game or server wiring proven end to end with the existing checks
(`tools/copy_selftest.sh --clock`, `tools/net_checks.py --only rollback_*`, `tools/synctest.sh`, `latency.mjs --clock`).

1. **This note** and `measure.sh` (docs only).
2. **The delay policy** (section 8.2, server only, no reload): a late proposal while the member's own game is behind is not slack; the
   rise needs a share of late proposals; the fall goes at once to what the room allows; the bias is capped at +2. Proof: unit cases
   for each rule; `latency.mjs --clock` with a page that loads late (the Firefox case of section 1) and the steady-phone case (a page
   whose sends jitter: `--spike`) keeping their path delay.
3. **Rollback on by default on the clock**: a clock fight's game turns rollback on with today's cap of 3 unless `WOTM_ROLLBACK=0`; a
   device that cannot hold the states runs without it instead of ending the match. Proof: `copy_selftest.sh --clock` bit for bit with
   the default; `latency.mjs --clock` before and after (Chrome, Firefox, native).
4. **Windows past 3 on the clock**: the `Window` byte is read up to 8; `delayCut` (lockstep) keeps using at most 3; a clock fight's
   cap follows the device's memory (W + 3 states of about 47 MB). Proof: unit cases (decode, `adviseDelay` at W 5 and 150 ms gives 1);
   `latency.mjs --clock` with a 150 ms member.
5. **Corrections every k frames** (section 6): the button rule, `affordableWindow` choosing W and k, W + k + 2 states. Proof: unit cases
   for the scheduling and the cost model; `net_checks.py rollback_mispredict` on the clock, state equal on every final frame;
   `synctest.sh`; the rollback frame cost per frame before and after at 8 monsters.
6. **The stream first** (sections 8.2 and 8.3), in three PRs: (a) a joiner seated at once as a thin player while its game takes the
   state and catches up hidden, then promoted with the 20% presentation speed-up; (b) demotion instead of `behind_clock` when the thin
   path exists, and promotion back; (c) a member late at a fight's start begins on the stream. Proof: `wotm_net_test` cases (seated at
   once, the seat kept through demotion, no leave, promotion, no flapping); `server_copy.mjs --clock` with a joiner, and with a member
   slowed past real time by `WOTM_FRAMESPIN`; the time from join to first frame drawn and to promotion, measured.
   Coordinate with the thin-player owner: this builds on their seat stream, camera and press echo.
7. **Repair from the copy** (section 9). Proof: `copy_selftest.sh --clock` with `WOTM_DESYNC_AT`: the member repaired and on, a second
   desync takes it out.
8. **Proofs across browsers**: Chrome, Firefox and Brave pages and native at 20, 60 and 150 ms, a slow member and a jittery one,
   before and after; the desync matrix with rollback on by default.

## Limits

- The Mac was shared with other workers during every run (load average 30 to 110): the sim and present stages and the synctest's
  wall-clock costs are inflated, and pages sent late more often than on an idle machine. The delay stage and the delays the server
  set are the netcode's; the costs are compared within one run.
- One run per configuration, 90 s of presses; the prod evidence is two fights of one evening.
- The thin member's felt delay (section 8.3) is estimated from its stages, not measured end to end.
- The deferred corrections (section 6) and the 20% speed-up at promotion (section 8.3) are designs: their visual effect is judged
  only once built.
- Players' Windows PCs and phones are not measured here; their costs come from `docs/investigacoes/2026-12-01/sim-speed/README.md`
  and the prod logs.
