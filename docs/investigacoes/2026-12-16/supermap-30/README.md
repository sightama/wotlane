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

The offline 30-monster number on the dense CENTRAL is in "Measured here". With it, 30 followed seats on one game thread is about
(game) + 26 x 0.13 + 4 x 0.3 ms offline, times 1.59 online: past the 33 ms frame unless the game alone is under about 15 ms.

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
| E1. Area of interest and quantized palettes | Both are built and off by default (`WOTM_THIN_AOI`, `WOTM_THIN_QPALETTE`, copy-side only; every thin client reads both). On stock CENTRAL at 16 seats they took a chase seat's frame from 21.6 to 11.2 KB. Turning them on for big-map worlds is a server setting | 0 to 30 |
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

1. **Measure what exists** (this slice): the copy's offline cost at 30 monsters on the dense CENTRAL, and E1's effect on the 16-seat
   big-map world. It costs no new game code, and its numbers decide between C1, C2 and C3 and whether E1 alone holds egress.
2. **H1**: a 30-monster big-map world with 16 thin seats; the online copy cost and wire at 30 monsters, measured for real.
3. **E1 on for big-map worlds** (a server default for big-map stages), if step 1 shows it holds the seat rate.
4. **C1 or C2**, whichever step 2's numbers ask for.
5. **H2**: seats 17 to 30 for thin players.
6. Phase 3 (E3, then E4) when the room's egress or the phones still ask for it.

Waiting on Lane: a real phone's numbers (P3), and any change to the production world's settings.

## The first slice, and why

Step 1 is the cheapest: one harness option (`tools/browser_mp_test/bigmap_world.mjs --copy-env`) and runs. It is also the one every
later step depends on. C1, C2 and C3 differ by an order of magnitude in lines, and which one is needed depends on the game's own cost
at 30 on a dense map, which nobody has measured. E1 may cut the egress problem in half for no code. Nothing in it waits on Lane.

## Measured here

(filled in from the runs below)
