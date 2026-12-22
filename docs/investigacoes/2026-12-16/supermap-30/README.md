# Super map for 30 players: what stands between 16 seats and 30 (2026-12-16)

Lane's goal: a super map that holds 10 to 30 or more players. This note lists what stands between today and 30 players, with
options, line estimates and the measured numbers behind them, and names the first slice. Every number below was checked against the
note it comes from; numbers this note measured are in "Measured here".

## Where things stand

- **Seats.** A world holds 16 seats (`proto::kMaxPlayers = 16`, `native/net/wotm_net_proto.hpp`). The copy's game drives them as 4
  game players and 12 pad-driven AIs (`kPadSeats = 12` in `wotm_multi.inc`, `kControllers = 16` in `wotm_sync.inc`).
- **Monsters past 16** exist only in the 128 MB copy, offline: `WOTM_PAST16=1` moves slots 16 to 29 onto a native table (216 remap
  sites, `config/d8_sites.csv`) and 30 monsters fight with 0 synctest mismatches (`docs/investigacoes/2026-12-06/past-16/README.md`,
  `docs/investigacoes/2026-12-15/past-24/README.md`). Nothing in `native/net/`, `web/` or the browser tests knows `WOTM_PAST16`: no
  world or lobby fight goes past 16.
- **Who can play a big map.** Only 128 MB games (`bigmap-ram` admission). Every player's 64 MB game is refused, and the 128 MB pages
  and native build play as thin players: the copy is the fight's only simulation.
- **The copy** runs the game on one thread and records the thin streams on a second (`Recorder`, `wotm_thin.inc`). Each followed seat
  costs the game thread a chase collection or a view capture.
- **Measured on the 16-seat big-map world** (`bigmap-trial-stage/README.md`, M1 Max, load 9 to 13, area of interest and quantized
  palettes off):

| World | Copy CPU a fight frame | Wire a thin player |
|---|---|---|
| plain CENTRAL, 16 seats | 24.9 ms (76% of a core at 30 Hz) | 9.5 to 11.3 Mbit/s |
| dense CENTRAL (40 driving), 16 seats | 28.5 ms (86%, peaks 98%) | 9.6 to 10.0 Mbit/s |

## 1. Humans past 16

The game's `TheGame` tables past slot 15 (D8) are done on the copy. What is not done is everything that gives those slots to people.

| Option | What | Lines (est) |
|---|---|---|
| H1. Bots past 16 in a big-map world | A world whose stage is a big map and whose members are all thin may have up to 30 monsters: the server's MATCH says so, the copy runs with `WOTM_PAST16=1`, seats 17 to 30 are the copy's own AIs. No wire change for members (they still hold seats 1 to 16). Gives a 30-monster online fight to measure, and the seats H2 opens | 150 to 300 |
| H2. Thin seats 17 to 30 | A wire level for seats past 16 (thin members only): `kMaxPlayers` 30 on the server's per-seat arrays (`sceneFrame`, `scene`, `sceneIn`; one `static_assert` pins 16), kills and deaths lists, `bots=`. On the copy: the input timeline at 30 controllers, `kPadSeats` 26 (seats 5 to 30 on AI slots 4 to 29), chase cameras for 26 seats (`wotm_chasecam.hpp` `kSeats`), the K/D and voice-position tables at 30 (`wotm_matchresult.hpp`, `wotm_voicepos.hpp`: a shared-memory layout the page reads). The page: the roster, K/D overlay and spectator keys past 16. The world's parked seats to 30. `SceneSeats` is already a 32-seat mask | 900 to 1,600 |

A 64 MB full member never holds a seat past 16 (its game has no RAM for the slots), so H2 is thin-only by construction, as past-16's
section 6 planned.

## 2. Copy CPU at 30

The game is guest code on one thread; it cannot be split. What can move off its thread is the per-seat work around it.

What is known:
- the game alone at 30 monsters: 20.0 ms a frame offline on Tsunopolis (past-24), against 12.7 ms at 16;
- the dense CENTRAL adds about 3 ms at 16 (13.1 ms plain, 16.1 ms dense, offline);
- each followed seat costs the game thread about 0.3 ms (thin-copy-cost: 12 chase collections 1.60 ms, seat 1's capture 1.1 ms at
  16 seats; recording 2.4 ms on its own thread);
- a copy paced at 30 Hz online costs about 1.59 times its offline frame (server-sim, measured at 8 monsters: an estimate past that);
- pad seats skip the AI's thinking (11.9 ms at 16 humans, 12.9 ms at 4 players and 12 AIs), so 30 people cost less than 30 bots;
- a C4D core runs this code at the M1 Max's speed: a bigger VM does not make one thread faster.

Measured here: the game alone at 30 monsters on the dense CENTRAL is 20.7 ms a frame offline. 30 followed seats on one game thread
is then about 20.7 + 26 x 0.13 + 4 x 1.1 = 28.5 ms offline (thin-copy-cost measured a game view's capture at 1.1 ms at 16 seats), times
1.59 online = 45 ms: past the 33 ms frame. C1 moves only the chase collections; the game views' captures run inside the game's own
draw, so they stay on its thread.

| Option | What | Lines (est) |
|---|---|---|
| C1. Collect chase seats in parallel | After the game's frame, while its thread waits for the server clock, worker threads collect the followed seats' chase scenes from guest RAM (read only; the game thread waits on a barrier until they finish). Moves about 26 x 0.13 ms off the game thread onto other cores | 200 to 400 |
| C2. Chase seats at 15 Hz | Each chase seat collected and sent every second frame, half on even frames and half on odd. Halves the per-seat cost and their bytes; the clients' interpolation hides part of it | 50 to 150 |
| C3. Phase 3 state stream | Each client gets the fight's state and draws its own scene: no collection or recording per seat on the copy (`docs/investigacoes/2026-12-10/game-state-stream/README.md`) | 3,250 to 5,150 |

## 3. Egress at 30 thin players

30 players at today's 10 Mbit/s each is 300 Mbit/s for the room, about 135 GB an hour. At $0.10 a GB (the Phase 3 note's price, from
PR #315) that is about $13.50 an hour. A frame also grows with the monsters in view (palettes are a third of it).

| Option | What | Lines (est) |
|---|---|---|
| E1. Area of interest and quantized palettes | Both are built and off by default (`WOTM_THIN_AOI`, `WOTM_THIN_QPALETTE`, copy-side only; every thin client reads both). On stock CENTRAL at 16 seats they took a chase seat's packed frame from 21.6 to 11.2 KB (`docs/investigacoes/2026-12-10/game-state-stream/README.md`, section 8). Turning them on for big-map worlds is a server setting | 0 to 30 |
| E2. Chase seats at 15 Hz | C2: half the frames for seats 5 and up | (C2) |
| E3. Phase 3 steps 3 and 4 | Particles and debris from events, the HUD from values: about a third of a packed frame | 1,000 to 1,400 |
| E4. Phase 3 in full | State only. Step 1 found a monster's animation is a pointer tree, not a few bytes, so the palettes stay (quantized) and the 0.3 to 0.5 Mbit/s estimate is low | 3,250 to 5,150 |

## 4. Client cost

- A thin client runs no game: 0.22 to 0.25 ms of play a frame in Chromium, Firefox and native on the big-map world. Its cost is the
  drawing.
- Desktop: every 16-seat big-map run drew its seat at 30 frames a second in Chrome, Firefox and native.
- Phones: Chrome's phone profile (4x CPU slowdown) spent 7.55 ms a redraw on the presentation at 16 seats
  (`docs/investigacoes/2026-12-14/w16-profile/README.md`); a real phone is not measured. More monsters in view means more draw items
  and palettes; the area of interest (E1) bounds both, since the client draws only what it gets.
- The 128 MB page costs a phone nothing more than the 64 MB one (same download, same 512 MB wasm heap).
- Wire: 10 Mbit/s is a lot for a phone on a cellular link; E1 is the client's lever as well as the server's.

| Option | What | Lines (est) |
|---|---|---|
| P1. E1 | The area of interest bounds what a client draws | (E1) |
| P2. Far monsters as a pose | Past a distance, a monster's palettes go every few frames | 150 to 300 |
| P3. A real phone's numbers | The page on a phone with `WOTM_ANIMPROF=1` and the 16-seat big-map world | Lane, on a device |

## Order

1. **Measure what exists** (this slice, done; "Measured here"): the copy's offline cost at 30 monsters on the dense CENTRAL, and
   E1's effect on the 16-seat big-map world.
2. **H1**: a 30-monster big-map world with 16 thin seats; the online copy cost and wire at 30 monsters, measured for real.
3. **E1 on for big-map worlds** (a server default for big-map stages), once a quiet run shows the seat rate's dips are load, not the
   switch.
4. **C1, then C2 if still needed**: the estimate above puts 30 followed seats past the frame on one thread.
5. **H2**: seats 17 to 30 for thin players.
6. Phase 3 (E3, then E4) when the room's egress or the phones still ask for it.

Waiting on Lane: a real phone's numbers (P3), and any change to the production world's settings.

## The first slice, and why

Step 1 is the cheapest: one harness option (`tools/browser_mp_test/bigmap_world.mjs --copy-env`) and runs. It is also the one every
later step depends on. C1, C2 and C3 differ by an order of magnitude in lines, and which one is needed depends on the game's own cost
at 30 on a dense map, which nobody has measured. E1 may cut the egress problem in half for no code. Nothing in it waits on Lane.

## Measured here

M1 Max, 2026-12-16 and 17. The shared Mac ran other agents' jobs throughout (a heavy-run queue of 5 to 10), so the CPU numbers carry
that noise. The cost runs held every slot (`heavy-run --exclusive`). The world runs did not: what they measure is bytes.

**The copy's game at 30 monsters on the dense CENTRAL** (`tools/headless_cost.sh`, `build_server` 128 MB, 4 players and 26 AIs,
`WOTM_PAST16=1`, the dense mods with 40 driving cars, 30 Hz, process CPU per fight frame, median of 600-frame windows):

| Monsters | ms a frame | Share of a core at 30 Hz | Build |
|---|---|---|---|
| 16 | 14.9 and 14.7 | 45% and 44% | wip/browser before and after #535 |
| 30 | crashed at the start (null call from `AiActionGroup::update`'s path, 0 fight frames) | | wip/browser before #535 |
| 30 | 20.7 (20.0 to 21.3 over 4200 frames), peak RSS 217 MB, 0 null calls | 62% | after #535 (the 1 MB pool) |

- 30 monsters with the traffic ran the retail 512 KB global memory stack past its end, as 16 monsters with 80 cars did. With #535's
  1 MB pool it runs. So #535 is a prerequisite for 30 on a dense big map.
- The game costs 6 ms more at 30 than at 16 on this map: about 0.43 ms a monster past 16, below past-24's 0.7 on Tsunopolis.

**The 16-seat world on the dense CENTRAL** (`tools/browser_mp_test/bigmap_world.mjs --seats 16 --c1 chrome --seconds 60`, the copy
and site from wip/browser `wl-e5675496507ebe3e`, before #535; three thin players C1 Chrome, F1 Firefox and N1 native, bots in the
other 13 seats):

| Copy's switches | Wire a thin player, median (C1, F1, N1) | Seat fps, median (min) | Copy CPU a fight frame | Stream recorded a frame |
|---|---|---|---|---|
| none | 12.2, 12.0, 11.3 Mbit/s | 30 (29.9) | 29.3 ms (ps 85%, max 105%) | 261 KB |
| `WOTM_THIN_AOI=1500` | 5.6, 2.8, 5.0 Mbit/s | 30 (28.5) | 25.3 ms (ps 70%) | 143 KB |
| `WOTM_THIN_AOI=1500` + `WOTM_THIN_QPALETTE=1` | 4.6, 2.4, 6.1 Mbit/s | 30 (28.2) | 24.6 ms (ps 70%) | 155 KB |

- The area of interest halves a thin player's wire on the big map, and more for a seat in a quiet corner (F1: 12.0 to 2.8). It
  also takes 4 ms off the copy, because it records less.
- Quantized palettes added nothing clear on top. The spread between seats (where each one stands) is larger than their effect in a
  60-second run.
- With the area of interest, the seat rate's minimum fell from 29.9 to 28.2 to 28.5 while the medians stayed at 30. On a loaded Mac
  this is not yet a cost of the switch; a quiet run would tell.
- Every run passed the harness's checks (the 64 MB page refused, then let in on stage 4).

**What this says about 30 players**
- Egress: with the area of interest, 30 thin players at 2.5 to 6 Mbit/s each is 75 to 180 Mbit/s for the room, against about
  350 Mbit/s without it. E1 is the first lever, and it costs no code.
- Copy CPU: the game alone takes 62% of a core at 30. The world at 16 seats cost about twice its offline game (29.3 ms, both threads,
  3 followed seats, against 14.7 ms). That ratio mixes builds: the world ran wip/browser before #535 and the 14.7 ms is after it (the
  same run before #535 gave 14.9). With 30 followed seats, each about 0.13 to 0.3 ms on the game thread, the game thread lands near or
  past 33 ms. So 30 players need the per-seat work off the game thread (C1) or halved (C2) before H2 opens seats 17 to 30. H1 gives the
  real online number.

## H1 measured (2026-12-18)

H1 is `wotm_server --world-bigmap-monsters N` (`docs/ONLINE.md`, "Monsters past 16"). These runs used the M1 Max, a locked screen,
load around 28, and every heavy-run slot held. The copy and the site were the same build, simulation id `wl-51f7916fa887bb07`, with
this branch's page scripts.

**Determinism.** `tools/synctest.sh --build build_server --step 2 --back 2` ran 30 monsters (4 players and 26 AIs, `WOTM_PAST16=1`,
`WOTM_HEADLESS=1`) on the dense CENTRAL. The game said `[bigfight] 30 monsters (4 players): ... past-16 slots armed`. Result: 3600
checks, 0 mismatches.

**The world.** `tools/browser_mp_test/bigmap_world.mjs --seats 16 --c1 chrome --seconds 60 --no-native` ran the dense CENTRAL with
two thin players, C1 (Chrome) and F1 (Firefox), and 14 bots in the seats. With `--monsters 30`, the copy and both pages formed 30
monsters on the past-16 tables. N1, the windowed native player, hangs at its window while the screen is locked, so it was left out.

| Monsters | Copy CPU a fight frame | Copy ps, median (max) | Stream recorded a frame | Wire a thin player, median (C1, F1) | Seat fps, median (min) |
|---|---|---|---|---|---|
| 16 | 24.7 and 21.3 ms | 74% and 66% (81%) | 262 and 218 KB | 9.9, 9.7 and 6.6, 9.7 Mbit/s | 30 (29.3) |
| 30 | 31.3 and 29.7 ms | 95% and 88% (121%) | 292 and 316 KB | 10.5, 9.7 and 13.1, 10.1 Mbit/s | 30 (24.2) |

- **Online factor at 30.** The copy costs 1.32 times its 16-monster cost: 30.5 against 23.0 ms a fight frame, about 0.54 ms per
  monster past 16. Offline, the game alone cost 0.43 ms per monster past 16.
- **How close to the frame.** At 30 the copy sits at 88 to 95% of a core, with peaks past one core (ps counts both threads). That is
  with only two followed seats. More followed seats add their chase work to the game thread, which is what C1 moves off it.
- **Stream and wire.** The stream grows about 27% (240 against 304 KB a frame), and a thin player's wire about 20%. The spread
  between seats and runs (6.6 to 13.1 Mbit/s) is as large as that growth.
- **Seat rate.** Both thin players held 30 fps at 30 monsters. One window dipped to 24.2, on a loaded Mac.

## C1: the chase seats collected on a pool of threads (2026-12-17 and 18)

Built (`native/wotm_parallel.hpp` `ParallelFor`; `wotm_framecapture.inc` `chasePool`, `WOTM_CHASE_THREADS`): after the game's frame, the
followed chase seats' cameras, collections and snapshots run on a pool of threads beside the game's, which waits for them; the game
does not run meanwhile. The results are taken in seat order on the game's thread. The local player's chase seat stays on the game's
thread, because its snapshot publishes the page's result and voice cells, which only that thread writes. The pool's default is one
thread fewer than the cores, at most 4, on the headless copy with more than 2 cores, and none elsewhere (a 2-vCPU VM, where the copy also has its recording thread, is not measured).

Measured offline (`tools/headless_cost.sh`, `build_server`, dense CENTRAL with 40 driving cars, 4 players, the copy's view
`WOTM_LOCALPLAYER=1`, the stream on and every other seat followed `WOTM_THIN_SEATS=0xFFFE`, 90 s, each run in an exclusive slot, two
rounds in alternating order). Unpaced frames a second, so the game thread's time a frame is 1000 / that:

| Monsters | Pool off | Pool on (4 threads) | Game thread a frame, off to on |
|---|---|---|---|
| 16 | 55.0, 53.0 | 59.3, 57.6 | 18.2 to 18.9 ms, then 16.9 to 17.4 ms |
| 30 (`WOTM_PAST16=1`) | 41.8, 41.7 | 43.0, 42.0 | 23.9 to 24.0 ms, then 23.3 to 23.8 ms |

- The pool saves the game thread about 1.3 ms a frame at 16 monsters and about 0.5 ms at 30. Process CPU rises a little (22.7 to
  23.2 ms becomes 23.4 to 23.6 at 16), and each chase collection takes longer on the pool (0.21 to 0.25 ms at 16, 0.24 to 0.31 at 30):
  the threads share the memory and the caches.
- Only seats 5 to 16 are chase seats (12 of them, about 2.5 to 3 ms of collection in all). The rest of the game thread's frame is the
  game and the 4 game views' captures, which C1 cannot move. So at 30 monsters the game thread stays near 24 ms offline: C1 alone does
  not open 30 followed seats.
- The output matches: in every 300-frame window of the 16-monster runs (16 of 16), the followed seats' frames average the same size
  (to the 0.1 KB the log prints) with the pool on and off. That is a strong sign, not a byte-for-byte comparison.
- Determinism is untouched (presentation only, the simulation id unchanged): rollback's synctest, headless, 16 monsters, the stream on
  with every other seat followed and the pool on: 1500 checks, 0 mismatches.

## The copy's online factor, measured on its game thread (2026-12-18)

The 1.59 above is the paced copy's process CPU against an unpaced offline run, at 8 monsters (server-sim). What limits the copy is its
game thread, so it was measured on the thread. Same build (#565's, `wl-060831c409ffadcf`), dense CENTRAL, 16 monsters, each run in an
exclusive slot:

| | Game thread a fight frame | Other threads | Process CPU a frame |
|---|---|---|---|
| Online: the 16-seat world, 3 thin players (C1, F1, N1) and 13 bots, server clock, 120 s (`bigmap_world.mjs`'s per-thread CPU) | 19.4 ms | 7.2 ms (the recording thread), 1.0, 0.1 | 26.9 ms |
| Offline: `headless_cost.sh`, the copy's own seat recorded, unpaced at 62.0 frames/s | 16.1 ms (1000 / 62.0) | | 17.2 ms |

- The game thread's online factor is about 1.21 (19.4 / 16.1), not 1.59. The online thread also collected the 3 followed seats, which
  the offline run did not, so the game's own factor is a little lower still. The rest of the 1.56 for the process is the recording
  thread.
- Applied at 30 monsters: the offline game thread with 15 seats followed is 23.9 ms with the pool off and 23.3 to 23.8 ms with it on
  (C1 above). Times 1.21, that is about 29 ms online, under the 33 ms frame with about 4 ms to spare. 14 more chase seats (seats 17 to
  30) add about 1.8 ms of collection, which the pool moves off the thread.
- So 30 followed seats look feasible on one game thread with C1: per-seat cuts, not Phase 3, are what comes next. H1's world at 30
  monsters (above: 29.7 to 31.3 ms of process CPU, both threads, 2 followed seats) fits that estimate once the recording thread's share
  is taken out. The game thread's own time at 30 online, with many seats followed, is the number still to take. The margin is thin. In this run, with the area of interest off and about 10.5 Mbit/s a thin player, the seat
  rates dipped to minimums of 24.6 to 26.1.

## H2 measured (2026-12-19)

H2 adds `wotm_server --world-bigmap-seats N` (`docs/ONLINE.md`, "Seats past 16"). The copy and the site were built from the H2
branch, simulation id `wl-4008f1c21604f50a`. Mac and settings: M1 Max, screen locked, every heavy-run slot held.

**Determinism.** `tools/synctest.sh --build build_server --step 2 --back 2` ran 30 players on the dense CENTRAL (`WOTM_PLAYERS=30`,
`WOTM_PAST16=1`, `WOTM_HEADLESS=1`). The game logged `[multi] players 5 to 30 on AIs 1 to 26, via pads 5 to 30` and `past-16 slots
armed`. Result: 4200 checks, 0 mismatches.

**The world.** Each run was `bigmap_world.mjs --seats 16 --c1 chrome --seconds 60 --no-native --monsters 30` on the dense CENTRAL,
with C1 and F1 as thin players at wire 15, two rounds each, alternating. Two fights:
- 16 seats (H1): the world's seats, then 14 of the game's own AIs.
- 30 seats (`--big-seats 30`): 28 of the seats are bots on the copy's pad seats, 14 of them past 16.

| Fight | Copy CPU a fight frame | Copy ps, median (max) | Stream recorded a frame | Wire a thin player, median (C1, F1) | Seat fps |
|---|---|---|---|---|---|
| 30 monsters, 16 seats | 29.9 and 29.1 ms | 88% and 86% (105%) | 310 and 307 KB | 11.7, 11.6 and 12.2, 11.1 Mbit/s | 30 |
| 30 monsters, 30 seats | 29.3 and 29.1 ms | 91% and 86% (103%) | 260 and 280 KB | 8.9, 11.0 and 10.7, 11.5 Mbit/s | 30 |

- **Seats cost nothing extra.** Turning the AIs past 16 into seats adds no copy cost that these runs can show: the pad seats past
  16, a bot's input deciding each seat's AI every frame, cost what the game's plain AIs did. The stream and the wire are within run
  to run noise.
- **Followed seats are still the open cost.** Only C1's and F1's seats were followed (both below 16). Every followed seat past 16
  adds a chase collection on the copy's game thread, so 30 followed seats still need C1 (#579), as the estimate above says.
- **Not shown in a browser yet.** A page holding a seat past 16 needs a fight whose seats 1 to 16 are taken, because a joiner takes
  the lowest bot seat of its species. The net tests cover the server's side of it (`bigmap_world_seats_past_16_*`), and the native
  tests cover the copy's tables at 30.
