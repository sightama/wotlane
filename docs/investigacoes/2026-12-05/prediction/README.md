# Client-side prediction for a server-authoritative wotlane (2026-12-05)

*Dated research record, kept as written on 2026-12-05. The design that followed is the server clock
(`docs/investigacoes/2026-12-06/server-clock/README.md`) and tier 1 rollback (`docs/investigacoes/2026-12-07/tier1-rollback/README.md`);
the current behavior is in `docs/ONLINE.md`.*

Lane decided the server runs the game (D4 and D5 in the architecture report, PR #302,
`docs/investigacoes/2026-12-05/architecture/README.md` on `sightama/architecture-report`) and that a player's own presses must feel
instant, as in modern shooters: the device predicts, the server corrects. This report asks which kinds of prediction the recompiled PS2
game code allows, what each costs, and which to build first.

Research spike: no code merged. Base `origin/wip/browser` at `c40c7cc8`. Two throwaway measurements were run on the native build of that
commit (section 4), and the DM offline replay prototype after it (section 7, tooling on a scratch branch); every other number cites a
file, a doc or a commit. "est" marks my own estimate.

## Summary

1. **The game cannot step one monster alone.** One frame function steps every monster over shared memory; grabs, hits, the pair
   table, the walk's transforms and one random generator tie them together (section 1). With the real code a device can predict only
   by running the whole frame, or the whole frame with the other monsters' own logic skipped.
2. **A, the full game on the device with server-stamped inputs and rollback, is mostly built** (about 2,700 lines of today's rollback
   carry over) and needs no state stream: the game is bit-exact, so the server's inputs rebuild its state (under 11 KB/s down per
   device with 30 players). But every device pays the whole game: Chrome on a fast Mac affords 2 frames of prediction at 8 monsters,
   1 at 16, 0 at 30, and players' Windows PCs cannot run 16 or 30 at all.
3. **B, only the local monster over a RAM stream from the server, measured:** a frame that runs only the local monster's logic (the
   others frozen) still costs 60% of a full one with 8 monsters (87% in a 1 vs 1, about 46% at 30 on a straight line), because the
   walk, animation and world run for every monster. The stream is 0.75 to 2.1 MB/s per player with 8 monsters (6 to 17 Mbit/s,
   measured). It fits no player's Windows PC at any monster count.
4. **C, presentation only, is cheap and flat in cost:** the camera turns locally (today it waits for the input delay), presses echo at
   once, gameplay comes from the server at about today's lockstep delay (80 to 115 ms of netcode at a 60 ms round trip, against 67).
   Starting an attack locally is not possible without the game's state machine.
5. **DM, a native movement model, is the only way found to make movement instant on a thin client.** The replay prototype (section 7)
   measured how often it is wrong: walking, running and dashing are at the suggested bar for a 67 ms round trip (p95 0.086 to 0.106 of a
   monster's height) and fail it at 133 ms (0.21 to 0.25), and the states it cannot know take 18 to 29% of fight time against a 15% bar.
6. **Recommendation:** two tiers on one server: A for devices that afford it (up to 8 monsters), C for everyone else, DM added to C only
   after an offline prototype passes. Not B.
7. **Plain limit:** instant attacks on ordinary PCs in 16 to 30 monster fights are out of reach with this engine's code as it is.
8. **Smallest prototype:** DM offline replay (about 350 lines, no network): record the real movement, replay the model from the state
   K frames back, measure the error per state. Built and run (section 7): DM as specified does not pass the suggested bar.

## Sources

- `ARCH` = the architecture report above (PR #302). `ONLINE` = `docs/ONLINE.md`.
- `SPEED` = `docs/investigacoes/2026-12-01/sim-speed/README.md` (frame costs, 16-monster estimate).
- `RB` = `docs/investigacoes/2026-11-16/rollback-spike/README.md`, `RBP` = `docs/investigacoes/2026-12-02/rollback-paged/README.md`,
  `RBW` = `docs/investigacoes/2026-11-30/rollback-window/README.md`, `FFX` = `docs/investigacoes/2026-11-18/rollback-synctest/firefox-cost.md`.
- `LAT` = `docs/investigacoes/2026-12-01/online-latency/README.md` (press-to-screen stages, what rollback saves).
- `16M` = `docs/investigacoes/2026-10-18/16_monstros.md`. `GW` = `master:docs/investigacoes/2026-11-30/global-world/README.md`.
- `SCALE` = `docs/investigacoes/2026-12-05/scale-measurements/` (another worker, in flight; see "Limits").

---

## 1. What the game code allows

### 1.1 One frame, one function, shared memory

The game runs one frame at a time in `rtMain` (`docs/passos/ESPINHA.md` "Game loop"): input, then per view `hier(view,0)` (the walk that
computes every object's world transform), `TheGame::Update`, `animationRunGlobal`, `Update2`, particles, debris, `hier(view,1)`. Every
monster lives in one array inside `TheGame` (`m_slots`, 16 of them, stride 0x11190, `16M`), and the frame steps all of them together.
"Run my monster alone" is not a function the game has. The places where one monster reads or writes another:

| Coupling | Where | What it means for predicting one monster |
|---|---|---|
| The update loops step every slot, then every slot's position, then life and death, triggers, close combat, destructibles, cameras, power-ups, the task manager, the stage script | `TheGame::Update`, `src/game/TheGame.cpp:147-229` | A frame is all monsters or a hand-made subset; nothing in between exists |
| Collisions: every monster resolves its body against the others' and the world; then all bodies go on a shared ignore list while every monster tests its attacks | `TheGame::gameResolveCollisions`, `src/game/TheGame.cpp:411-432` | Pushing, blocking and hits read the other monsters' current bodies |
| The pair table: distance, facing and line of sight for every ordered pair, rebuilt every frame | `EnemyInfo::s_info[16][15]`, `include/game/enemy_info.h:7-30`; read by grabs (`src/game/Grapple.cpp:222`), throws (`src/game/StateThrowBack.cpp:350`), the AI (`src/game/AiSeek.cpp:700`) | Lock-on, grabs and throw-backs depend on where the others are now |
| Grabs: the grabber picks the closest monster in its cone, turns to it every frame and puts it into its held state | `StateGrapple::transitionFeasible`/`update`, `src/game/Grapple.cpp:199-311`; `StateGrappled::transitionOK(attackerId)`, line 385 | A grab moves two monsters as one; neither can be predicted without the other |
| Hits: an attack that lands writes the victim's hit state through a shared hit-event record | `HitEvent::create` (0x1472A0), `HitEvent::s_takeHitInfo` (`native/wotm_syms.h:1769, 2821`) | Being hit is decided by someone else's attack |
| The walk's transforms are game state: collision, cameras and AI read them | `FFX` "What a redo can leave out": skipping `hierTraceCsList` or `hier` changes 76 to 80 blocks of state | The walk (a third of a frame) must run for every object the local monster can touch |
| One random number generator for the whole game | `gRand` (0x54CF40, `native/wotm_syms.h:282`), seeded by `mathfRandInit` | A frame that skips other monsters draws different random numbers |
| Weapons, projectiles, pick-ups, debris, buildings are shared world state | `Update2`, `src/game/TheGame.cpp:231-238` | A shot or a thrown car lives outside any one monster |

So a device can predict with the real game code in only two ways:
1. run the whole frame (all monsters), as rollback does today; or
2. run the whole frame's code but skip the other monsters' own logic (their `update`, position, collision and attack calls) and keep
   them frozen where the last true state put them. The walk, animation, cameras and world still run. This needs a true state to start
   from on the device: either the device's own full simulation, or a state the server sends.

Everything else (an approximate movement model, presentation tricks) is new code that imitates the game.

### 1.2 What already exists

| Piece | Lines | What it does | Useful for |
|---|---|---|---|
| `native/net/wotm_prediction.hpp` | 129 | Predicted inputs per (frame, player), first wrong one; the window a PC affords from measured frame costs (`affordableWindow`, `WindowChooser`) | A |
| `native/wotm_rollback.hpp` | 361 | A snapshot made of named pieces; paged RAM (copies only the 4 KB pages written since a state was kept, `RBP`) | A, B |
| `native/runtime/wotm_rollback.inc` | 1,078 | The state's pieces (RAM in use, scratchpad, CPU context, VU0, host state, sound engine), synctest, the hybrid netcode, lockstep points, hidden redone frames (no drawing, sound or pacing), `WOTM_SYNCTEST_REDO_SKIP` | A, B |
| `native/wotm_dropin.hpp`, `native/runtime/wotm_dropin.inc` | 376 + 363 | A state encoded as the pages and chunks changed since the fight's first frame; 4 to 6 MB raw per transfer (PR #283) | A (join, repair), B (keyframe) |
| `native/net/wotm_lockstep.hpp` | 260 | The per-frame input timeline, 12-byte `PadState` with mouse and camera settings | A |
| `wotm_net_quorum.hpp`, `wotm_memhash.hpp` | 59 + 61 | Desync vote and block hashes | A (the server becomes the referee) |
| `Scene` snapshot and `Scene::showBlend` (`native/wotm_native.hpp`, `native/wotm_interp.hpp`) | | The renderer draws from a copy taken at the frame boundary; interpolation between two copies exists and is off online | C, D |
| `native/runtime/wotm_orbit.inc` | 834 | The modern camera; its settings and mouse motion travel in each input, so every PC turns it alike (`ONLINE` "What is different online") | C (camera turned locally) |

The rollback netcode is built and default-off (`ONLINE` "Rollback"). Measured at 2 players it takes about 27 ms off press-to-screen at
every round trip tested (`LAT` 3.2), and a slow game thread affords nothing (`RBP` table: window 0).

---

## 2. The designs

**Reference case** for felt delay: 8 players at 30 Hz (33.3 ms frames), each with a 60 ms round trip to the server. "Netcode delay" is
what the network adds between the frame a press is sampled and the frame that shows it. The local pipeline (sampling about 9 ms, the
simulated frame, presenting about 21 ms live, `LAT` 1.3) comes on top in every design. Today's lockstep in this case: the path is
60 + 3 ms, so 2 frames, 67 ms (`ONLINE` "Input delay", `proto::pathFrames`).

**Device windows.** A device can redo n frames per frame when played + save + restore + n redone frames fit 90% of a frame
(`wotm_prediction.hpp` `affordableWindow` with q = 1: a remote player moving the mouse or a stick changes input nearly every frame,
`ONLINE` "Rollback", and with 7 of them one almost always is). A redone frame costs about a played one (`RBW`), save and restore about
0.2 to 0.3 ms each with paged snapshots (`RBP`). Frame costs: `SPEED` (8 measured, 16 estimated) and `ARCH` D5 (30 estimated); players'
Windows PCs are 3 to 4.5 times slower than the M1 Max in Firefox (`SPEED`).

| Monsters (30 Hz) | Chrome, M1 Max | Firefox, M1 Max | Players' Windows PCs, Firefox |
|---|---|---|---|
| 8 | 7.45 ms a frame: window 2 | 11.05: window 1 | 33 to 50: window 0, at or past real time |
| 16 (est) | 12.9: window 1 | 18.4: window 0 | 55 to 83: cannot keep real time |
| 30 (est) | 22.4: window 0 | 31.3: window 0, no headroom | 94 to 141: cannot keep real time |

### A. The full game on the device as predictor (server-authoritative rollback)

**How.** The server runs the authoritative game (ARCH D4) and owns the clock (ARCH D3): it stamps each arriving input with the frame
it applies to and sends the stamped stream to everyone. Each device runs the whole game ahead of the server by its own path, applies
its own presses at once, predicts the other players' inputs (the newest one repeated, as today) and rolls back when the stamped stream
differs. The
game is bit-exact deterministic (synctest, desync matrix, `RBP` "Correctness"), so **the server never streams state**: the stamped
inputs rebuild its state on every device. Server state is sent only to seat a joiner and to repair a device whose hash differs (instead
of today's quorum vote).

**What transfers from today's rollback:**

| Piece | Fate |
|---|---|
| Predicted inputs, first wrong frame (`PredictedInputs`) | As is |
| Window from measured costs (`affordableWindow`, `WindowChooser`) | As is; the window now covers the player's own round trip |
| Paged snapshots, hidden redone frames, lockstep points, sound engine state | As is |
| Final-frame hashes | As is; the server's hash is the reference |
| Drop-in state encoding (`wotm_dropin.hpp`) | As is; the server becomes the donor and the repair source |
| Quorum vote (`wotm_net_quorum.hpp`) | Replaced by the server's state |
| `delayCut` (others' windows cut my delay) | Replaced: each device's own delay is what its own window leaves |
| New | Server clock and stamping (ARCH D3), the device's lead over the server, a headless server game (ARCH D4), repair on a differing hash |

| | |
|---|---|
| Felt delay | Own press: max(0, frames of (round trip + 3 ms) minus own window). Reference case needs 2 frames: window 2 gives 0 ms, window 1 33 ms, window 0 67 ms (today's lockstep) |
| Device cost | The whole game plus the redone frames: the table above. At 16 only Chrome on a fast Mac gets a window (1); at 30 nobody does, and players' PCs cannot run 16 or 30 at all |
| Bandwidth | Inputs only: 12 bytes per player per frame (`PadState`, `native/net/wotm_lockstep.hpp:29-32`), 1 byte when unchanged (`LAT` 3.3). 30 players at 30 Hz: under 11 KB/s of payload down per device; framing on top (`GW` 3.9) |
| Corrections | Rollback's: a remote monster jumps when its predicted input was wrong (with many players, small jumps nearly every frame); your own monster jumps only when someone's unpredicted action reached it (a hit, a grab, a push) |
| Size | Prediction exists (about 2,700 lines in section 1.2). New: ARCH D3 1,000 to 2,000 and ARCH D4 1,000 to 2,000 (`ARCH` est), lead and repair 400 to 800 (est) |
| Risk | Medium. The pieces are built and tested; new risks are ARCH D3's timeline and the server's bits matching the browsers' (`ARCH` D4). It is a dead end past 8 monsters on ordinary devices |

### B. Only the local monster, over a state stream from the server

**How.** The device holds the same game memory as the server (same build, same stage load, which lockstep already guarantees) but does
not simulate the fight. Each update the server sends the guest RAM pages that changed (encoded like drop-in's state: pages changed
against a baseline both sides hold). The device applies them, keeps that state (a paged snapshot), runs K frames of the real game code
with **the other monsters' own logic skipped** (they stay where the server put them) and its own monster fed its newest presses, draws the
last one, and restores the server's state before the next update. Predicted frames are thrown away, so they need no determinism and no
rollback bookkeeping. K covers the device's own round trip: 2 frames in the reference case, 4 at 60 Hz.

A variant (B2) takes the true state from the device's own lockstep game instead of a stream (inputs only) and draws the same K-frame
local overlay on top: others shown where they were a round trip ago, the own monster now, as shooters do. It pays a full frame per frame
plus the overlay, so it has A's cost problem at 16 and 30.

**What a frame without the other monsters' logic costs** (measured, section 4): with `Monster::update` (the AI included),
`updatePosition` and both collision calls skipped, a frame still costs 74% of a full one in a 1 vs 1 and 54% with 8 monsters. The walk,
animation, cameras and the world still run for every object, and the walk alone is about a third of a frame (`FFX`). Adding back one
monster's logic (about 0.37 ms native), **a local-only frame costs 87% of a full frame in a 1 vs 1, 60% with 8 monsters, and on a
straight line about 51% at 16 and 46% at 30.** Each monster on the stage adds about 0.24 ms native to it even while frozen.

| | |
|---|---|
| Felt delay | Own moves and own attack starts: none (real game code, run ahead on the device). Hits on others, their reactions, being hit: as C |
| Device cost | K local-only frames per frame plus a restore and the page apply. Reference case (K = 2, 30 Hz), from the shares above and the frame costs in the device table: 8 monsters, Chrome M1 Max 8.9 ms, Firefox 13.2; 16, Chrome 13.2, Firefox 18.8; 30, Chrome 20.6, Firefox 28.8. Players' Windows PCs: 39 to 60 ms at 8, 56 to 85 at 16, 86 to 130 at 30: does not fit. For the same instant feel A needs three full frames (played plus window 2): 22 ms at 8 in Chrome, out of reach at 16 and 30 |
| Bandwidth | Measured (section 4.2), compressed, at 30 updates a second: 1 vs 1 0.35 to 0.77 MB/s, 8 monsters 0.75 to 2.1 MB/s (6 to 17 Mbit/s), more at 16 and 30. Fewer updates do not shrink each one (the same pages change every frame). 30 players at the 8-monster figure: 22 to 63 MB/s of server egress |
| Corrections | The own monster snaps to the server's truth whenever another monster really acted on it (a hit, a grab, a push), and when an attack that landed on a frozen monster on the device missed on the server because that monster had moved. Sounds of predicted frames need deduplication. Others never jump: they are always the server's state, a round trip late |
| Size | 1,500 to 2,500 (est): server page stream with keyframes on top of the drop-in encoding, the device's apply and restore, a per-monster skip hook on the four logic calls, sound deduplication; plus ARCH D4 |
| Risk | High: the stream size, the device holding byte-identical memory, and a cost floor that grows with every monster on the stage |

### C. Presentation only, server truth for gameplay (thin client)

**How.** The device runs no game logic: it sends inputs and draws the server's `Scene` stream (ARCH D5). It predicts only what does not
change the game:
- **Camera:** turned locally from the mouse or right stick the moment it moves; its position follows the server's monster. Today the
  camera is game state and waits for the input delay, because its motion travels in the input (`ONLINE` "What is different online").
  The server keeps turning its own copy from the same input, since stick movement is relative to the camera.
- **Input echo:** an immediate cue for a press (button flash, reticle pulse, a short local sound), never a gameplay effect.
- **Smoothing between server frames:** `Scene::showBlend` exists and is off online because it adds a frame of delay
  (`docs/passos/NATIVO.md` "Frame interpolation").
- **Not possible without game logic:** starting the attack animation locally. Whether a press starts an attack is decided by the
  states' `transitionOK`/`transitionFeasible` (stamina, current state, timers), and `MonsterStates` is still mostly assembly
  (`docs/passos/ESPINHA.md` "Monster states and AI"). A wrong guess shows an attack that never happened.

| | |
|---|---|
| Felt delay | Gameplay: press to the server (30 ms) + wait for its next frame (0 to 33, 17 on average) + the server's frame (about 5 ms native) + state back (30) + smoothing (0 to 33). About 80 to 115 ms, against 67 ms for today's lockstep. Camera: no netcode delay at all |
| Device cost | Drawing only, flat in the monster count (the drawing cost of 16 and 30 monsters is `SCALE`'s question) |
| Bandwidth | The `Scene` stream (`SCALE` measures it) |
| Corrections | None for gameplay (nothing is predicted). The local camera can disagree with the server's for a moment near a building; it must run the same building check (`wotm_chasecam.hpp` already reads the collision volumes) |
| Size | 300 to 600 (est: local camera, echo, smoothing) on top of ARCH D5's thin client (5,000 to 10,000, `ARCH` est) |
| Risk | Low for the prediction part |

### D. Other credible designs

**DM. A native movement model for the local monster (dead reckoning).** New native code moves the drawn local monster from the stick at
once, using the game's own tunables: run speed and turning per monster type (`StateRun` configs, `src/game/MovementStates.cpp:187-226`),
dash, jump and flight configs (lines 70-136, 228), clipped against buildings with the collision volumes the chase camera already reads
(`native/wotm_chasecam.hpp`, `Scene::segmentBlocked`). The drawn monster is the server's plus the model's offset; when the server's truth
arrives the offset decays, or snaps when large.

| | |
|---|---|
| Felt delay | Walking, running, turning, dashing: none. Attacks, hits, grabs: as C |
| Device cost | Negligible |
| Bandwidth | As C |
| Corrections | Rubber-banding whenever the game moves the monster in a way the model does not know: lunging attacks, knockback, grabs, climbing, a push from another monster. How often is unknown until measured (section 6) |
| Size | 1,500 to 3,000 (est) plus tuning per monster type |
| Risk | Medium to high: the feel depends on how often the model is wrong |

**DT. Two tiers by device.** One server, two kinds of client in the same fight: devices that afford the full game get the stamped input
stream and predict with the real code (A); the rest get the `Scene` stream (C, then DM). A device picks at join from its measured frame
cost, the measuring `affordableWindow` already does. The server is the only truth, so the two kinds mix freely. Size: A + C plus about
200 lines (est) to choose. Risk: two client paths to keep working.

**DR. Server rewind for late inputs.** The server keeps its own recent states and, for an input that arrives up to n frames late, rolls
back and re-runs (a native sim on a dedicated core: 4.71 ms per 8-monster frame on the M1 Max, `SPEED`; 30 monsters about 13.5 ms,
`ARCH` est, so one or two redone frames fit at 30 Hz). With A it removes own-monster corrections caused by a slow upload; with C it
judges a hit where the attacker saw the victim. It does not cut felt delay. Size 500 to 1,000 (est) on ARCH D4. Later, only if hit fairness
becomes a complaint.

---

## 3. Side by side

Reference case: 8 players, 30 Hz, 60 ms round trip each. Device costs at 30 Hz per displayed frame (budget 33.3 ms); "Windows" is
players' Windows PCs in Firefox.

| | A: full game, rollback | B: local monster, RAM stream | C: presentation only | DM: movement model on C |
|---|---|---|---|---|
| Own press, netcode delay | 0, 33 or 67 ms by the device's window; 67 (today's lockstep) at 30, and on most devices at 16 | 0 for moves and attack starts | 80 to 115 ms; camera 0 | Moves 0; attacks 80 to 115 |
| Device cost, 16 monsters | Full game plus redone frames: Chrome M1 Max 12.9 ms for window 0, 25.8 for window 1; Windows cannot run it | Chrome M1 Max 13.2, Firefox 18.8; Windows 56 to 85 | Drawing only | Drawing only |
| Device cost, 30 monsters | Chrome M1 Max 22.4 for window 0; Windows cannot run it | Chrome M1 Max 20.6, Firefox 28.8; Windows 86 to 130 | Drawing only | Drawing only |
| Bandwidth down per player | Under 11 KB/s (inputs) | 0.75 to 2.1 MB/s at 8 monsters (measured), more at 16 and 30 | `Scene` stream (`SCALE`) | As C |
| Corrections | Remote monsters jump on wrong predictions (often, with many players); own monster on contact | Own monster snaps on contact; others never jump | None | Own monster rubber-bands where the model is wrong |
| Size (lines) | About 2,700 exist; 2,400 to 4,800 new (ARCH D3, D4, glue) | 1,500 to 2,500 plus ARCH D4 | 300 to 600 plus ARCH D5 | 1,500 to 3,000 plus C |
| Risk | Medium; a dead end past 8 | High | Low | Medium to high |

---

## 4. Measurements made for this report

Both on a native arm64 build from a clean worktree whose `native/` matches `c40c7cc8`, Apple M1 Max, AI vs AI direct fights on stage 1,
seed 7, hidden window, muted, through `heavy-run`. Scripts and raw logs stayed in the author's scratchpad (throwaway): `run_skip.sh`,
`skip_summary.py`, `run_dumps.sh`, `ram_delta.py`.

### 4.1 A frame without the monsters' own logic

`sh tools/synctest.sh --back 5` with `WOTM_SYNCTEST_REDO_SKIP=15b488,15eeb0,12d860,12b890,131250` (`Monster::update` with the AI,
`Monster::updatePosition`, `Monster::collisResolveCsToCsCollisions`, `Monster::collisTestForCollisions`, `EnemyInfo::update`). The skip
applies in the 4 hidden redone frames of every 5, and the synctest reports the average of the 5, so a skipped frame costs
(5 x average - full) / 4, with `full` from a control run of the same round. Two rounds, control and skip interleaved, 100 s each,
`heavy-run --exclusive`, wall clock, load average 10 to 24. The control runs had 0 mismatches.

| ms per frame, native | 1 vs 1, 60 Hz | 8 monsters, 30 Hz |
|---|---|---|
| Full redone frame (rounds 1, 2) | 2.73, 2.67 | 6.26, 6.51 |
| Without any monster's own logic | 1.97, 2.01 (72%, 75%) | 3.38, 3.48 (54%, 53%) |
| One monster's own logic | 0.36 | 0.37 |
| Local-only frame (the line above plus one monster) | 2.35 (87%) | 3.80 (60%) |
| Straight line to 16 and 30 monsters | 16: 5.7 of 11.3 (51%) | 30: 9.1 of 19.9 (46%) |

- The frames are slower than `SPEED`'s (2.30 and 4.71 ms by thread CPU on a quieter machine); the shares are what this report uses, and
  it assumes the browsers have the same shares (`FFX` gives the game update 30 to 36% of a Firefox frame, close to these).
- `EnemyInfo::update` was skipped only 6 times per 300 frames: the game mostly calls it directly, where the hook does not see it. The
  pair table stays inside the "without" figure.
- The skip runs' own fight is lighter (monsters frozen 4 frames in 5 fight less: the shown frame costs 4% less in a 1 vs 1, 10% less with
  8), so the "without" figure may be up to about 10% low.

### 4.2 The RAM that changes per update

`WOTM_STATEDUMP` of 17 consecutive frames (the game's lower 32 MB), 1 vs 1 at 60 Hz (frames 2400 to 2416) and 8 monsters at 30 Hz
(frames 1200 to 1216). For each pair of dumps one update apart: the 4 KB pages that differ, and the XOR of those pages against the older
dump (with a page index each) compressed with `zstd -3` (zlib 6 and zstd 19 land within about 10% of it). Three sets: all pages;
without the drawing packet buffers (`gsPkt`, `hierObjPkt`, `hierAlphaPkt`, `ps*Dma`, which the native renderer never reads); and also
without the particle systems (`fx`), as if the device ran particles itself. Particles are the biggest single changer: of the 16-byte
pieces that change in one frame, `fx` is 33 of 64 KB in a 1 vs 1 and 76 of 127 KB with 8 monsters, against 6 and 20 KB for `TheGame`
with all the monsters in it.

| zstd -3 per update (rate) | 1 vs 1, 30 a second | 1 vs 1, 15 a second | 8 monsters, 30 a second | 8 monsters, 15 a second |
|---|---|---|---|---|
| Pages changed | 227 | 233 | 376 | 381 |
| All pages | 28.1 KB (842 KB/s) | 30.9 KB (464 KB/s) | 72.4 KB (2,172 KB/s) | 76.8 KB (1,152 KB/s) |
| Without the drawing buffers | 25.8 KB (774 KB/s) | 27.8 KB (417 KB/s) | 69.5 KB (2,084 KB/s) | 73.3 KB (1,099 KB/s) |
| Also without particles | 11.5 KB (345 KB/s) | 13.0 KB (195 KB/s) | 25.1 KB (752 KB/s) | 27.2 KB (408 KB/s) |

- An update a few frames apart is barely bigger than one frame apart: the same pages change every frame. Halving the rate halves the
  stream.
- 30 players at the 8-monster figure, 30 updates a second: 22 to 63 MB/s of server egress, about 80 to 225 GB an hour; at about ten
  cents a GB (`GW` 3.9, a price to check) 8 to 23 dollars an hour. A's inputs for the same 30 players: under 0.4 MB/s in all.

The RAM above 32 MB is not in the dumps; it changes 22 pages per frame in a 1 vs 1 and 94 with 8 monsters (`RB`), so these figures are
low by that much before compression.

---

## 5. Recommendation

**Two tiers on one server (DT): A for devices that can afford the whole game, C for everyone else, and a movement model (DM) for C only
after its prototype passes. Do not build B.**

1. **First, the server's game and clock** (ARCH D4, then ARCH D3). Every design here needs the server to run the game; A also needs it to
   stamp inputs.
2. **Tier 1 is A.** The prediction code exists (about 2,700 lines, soaked as today's rollback). What changes is who sets the clock and
   what the window covers: the player's own round trip, and the server's state repairs a device instead of a vote. On a fast device up to
   8 monsters this gives 0 to 33 ms of netcode delay in the reference case, with real game code and real corrections.
3. **Tier 2 is C** for phones, slow PCs and fights past 8: the camera turns locally (instant), presses echo at once, gameplay comes from
   the server. Gameplay delay is about today's lockstep (80 to 115 ms of netcode at a 60 ms round trip, against 67 today), and it no
   longer depends on anyone else's device or link.
4. **Movement for tier 2 is DM, gated on a prototype** (section 6). It is the only way found to make walking and running instant on a
   device that cannot run the game's code. The prototype did not pass the suggested bar (section 7); by the rule in section 6 tier 2
   stays C unless Lane changes the bar.
5. **Not B.** Its local-only frame still costs half to most of a full frame (60% with 8 monsters, measured; about 46% at 30), because
   the walk, animation and world run for every monster on the stage. It does not fit players' Windows PCs at any monster count, it
   needs the RAM stream (section 4.2: 0.75 to 2.1 MB/s per player with 8 monsters), and its corrections are the same kind as DM's. On a
   fast Mac it beats A at 16 and 30, but the players' PCs measured so far are 3 to 4.5 times slower than that Mac (`SPEED`).

**Plainly, for Lane:** "instant like a modern shooter" for every action, on ordinary PCs, in 16 to 30 monster fights, is not reachable
with this engine's code as it is: players' PCs cannot run one full frame of it per displayed frame there (55 to 141 ms against 33).
Tier 2 players get instant camera and (if DM passes) instant movement; their attacks and hits keep their own round trip plus about a
server frame. Moving that line needs much cheaper frames (ARCH D6) or decompiling and rewriting the attack state machine for the device.

---

## 6. The smallest prototype, and what to measure

**DM offline replay (about 350 lines, no network, no server).** It answers whether a native movement model is right often enough to feel
good, which decides tier 2's feel.

1. A recording hook (`WOTM_MOVELOG=<file>`, about 80 lines in `native/runtime/`): at every frame boundary, for each monster slot, the
   pad state it ran on, the camera's yaw, the monster's position and heading (`m_cs->trans`, `m_cs->rot.z`), its velocity (Monster+0x1E0,
   `src/game/MovementStates.cpp:459`) and which embedded state it is in (`m_state` against the state offsets in
   `docs/passos/ESPINHA.md`).
2. The model, offline in Python first (about 250 lines): walk, run, dash and turn from the type's `StateRun` and dash configs (read once
   from RAM at the stage start), jump and fall from the jump config, stick input relative to the camera, buildings from the collision
   volumes.
3. The replay: for every frame t, start from the recorded truth at t - K, step the model with the recorded inputs, compare with the
   truth at t. K = 2 and 4 at 30 Hz.

**Measure:** position error (median, p95, p99) and heading error, per state (idle, walk, run, dash, jump and fall, attack, hit, grabbed,
climb); the share of play time in states the model does not know; the share of frames whose error is over a visible threshold.
**Runs:** AI vs AI and a scripted human-like pad (`PS2X_PAD`), 1 vs 1 and 8 monsters, two stages, headless and muted.
**Suggested pass bar** (Lane's call): in walk, run and dash, p95 error under a tenth of a monster's height at K = 2; states the model does
not know under about 15% of play time. If it fails, tier 2 stays C and the money goes into cheaper frames.

**A cheap check for tier 1, no code:** today's rollback at 8 players,
`node tools/browser_mp_test/latency.mjs --players 8 --rtt 60 --env WOTM_ROLLBACK=3 --firefox 4` against the same run without `--env`.
`LAT` measured 2 players only; this reads the window real devices pick with 8 monsters at 30 Hz and the delay it saves.

---

## 7. The DM offline replay: results

Run on the night of 2026-12-05, after Lane accepted the two-tier plan. Tooling on the scratch branch `sightama/dm-replay-scratch` at
`7e0c5e02`, not for merge: the log hook sits in `native/runtime/wotm_world.inc`, which counts in the simulation id, so nothing of it is
in this PR and the sim id does not move. `WOTM_MOVELOG=<file>` (the hook, about 30 lines), `tools/dm_movelog.sh` (the runs),
`tools/dm_padscript.py` (the scripted pad) and `tools/dm_replay.py` (the replay and report, about 310 lines). The hook only reads guest
RAM: a fight rerun with it gave the same 35,000 lines as the run before it gained a column.

**Runs.** Native arm64, M1 Max, 30 Hz (`WOTM_FIXEDSTEP=2`), 150 s per fight, hidden window, muted, through `heavy-run`:
- AI vs AI, 1 vs 1 (Togera against Congar): Midtown Park seeds 7, 11 and 23, Gamblers Gulch seed 7.
- AI vs AI, 8 monsters (types 3, 1, 2, 4, 5, 7, 8 and 9): the same four.
- Player 1 on a scripted D-pad (`PS2X_PAD` from `dm_padscript.py` seeds 5 and 6: forward, diagonals, turns and back held 0.3 to 2.5 s,
  pauses, a jump tap now and then) against 1 and against 7 AIs in Midtown Park; only player 1 is scored. The script never attacks.

**Method.** One log line per monster per frame: position, heading, velocity, turn rate, state, the pad entry it moved on and the
movement tunables. For every frame t and monster, the position at t is predicted from the true states at t - K and t - K - 1 (what the
server sent a round trip ago) plus the device's own pad entries since, and compared with the truth at t (3D distance). K = 2 (67 ms)
and 4 (133 ms). Two predictors:
- **hold**, the position at t - K: what C draws.
- **dm**, the design in section 2. In idle and run it ports the foot movement (`MonsterDynamics::updateFootMotion`: target speed from
  the stick, speed chasing it, velocity along facing and motion vector), dead-reckoning while the stick holds steady and stepping the
  model once the player's stick changed; in every other state it dead-reckons, with gravity in the air. Every move is clipped against
  the wall the monster pushed into on its last known frame, a stand-in for the collision volumes.

`Monster::getHeight` is 96 units for every type, so the bar's tenth of a height is 9.6 units; one frame of top run is 13.2 to 13.4.

| At 30 Hz | 1 vs 1, AI | 8 monsters, AI | Scripted pad, player 1 |
|---|---|---|---|
| Windows at K = 2 | 32,646 | 132,413 | 15,391 |
| Walk, run and dash: dm p95 in heights, K = 2 (bar 0.1) | **0.095** (per fight 0.082 to 0.109) | **0.086** (0.071 to 0.104) | **0.106** |
| The same at K = 4 | 0.213 | 0.215 | 0.248 |
| The same in units, hold and dm, K = 2 | 28.4, 9.1 | 26.4, 8.3 | 26.5, 10.2 |
| The same in units, hold and dm, K = 4 | 56.7, 20.4 | 52.8, 20.7 | 53.0, 23.8 |
| Time in states the model does not know (bar about 15%) | **28.5%** | **25.1%** | **17.9%** |
| Time in states it only dead-reckons (dash, jump, flight) | 3.1% | 20.5% | 6.8% |
| Time running pinned on a wall (below) | 18.4% | 4.3% | 6.6% |
| All states: windows with a dm error over a tenth of a height, K = 2 and 4 | 11.4%, 27.7% | 6.1%, 23.9% | 4.7%, 20.2% |
| Walk, run and dash: heading p95 at K = 2 (degrees) | 5.5 | 6.0 | 21.4 |

p95 in units at K = 2 by state (the state at t; filing by the state at t - K moves the K = 2 pass-bar figures by under 0.005):

| State | 1 vs 1: share, hold, dm | 8 monsters: share, hold, dm |
|---|---|---|
| Run (walking included) | 45.6%, 28.2, 9.1 | 45.8%, 26.4, 8.3 |
| Run, pinned on a wall | 18.4%, 20.8, 26.8 | 4.3%, 17.5, 22.8 |
| Attack | 11.9%, 20.1, 13.5 | 8.0%, 20.9, 14.9 |
| Hit (recoil, knockback, stunned, shocked) | 10.3%, 13.3, 7.9 | 7.5%, 23.9, 10.6 |
| Idle | 4.4%, 10.1, 6.4 | 4.4%, 10.4, 6.4 |
| Grab | 2.2%, 17.7, 6.1 | 4.1%, 21.0, 7.0 |
| Jump | 2.1%, 50.5, 12.4 | 11.4%, 44.9, 18.0 |
| Flight | | 8.5%, 46.1, 17.0 |
| Block | 1.3%, 8.8, 5.0 | 2.5%, 5.9, 4.7 |
| Dash | 1.0%, 66.1, 9.4 | 0.5%, 66.1, 7.2 |
| Dead | 1.8%, 0, 0 | 2.1%, 0, 0 |

**Result: DM as specified does not pass the suggested bar.** The states it cannot know (attacks, hits, grabs, blocks, death, climbing)
take 25 to 29% of AI fight time and 18% for a pad that never attacks, against about 15%. Walking, running and dashing pass at K = 2 only
narrowly (in each AI set one fight in four is over 0.1, and so is the scripted pad) and fail at K = 4 everywhere.

What the replay also shows:
- **Where it applies, DM removes most of the visible lag.** At K = 2 the walk and run p95 drops from 26 to 28 units (two frames of top
  run, what C draws) to 8 to 10. In the states it does not know, dead reckoning keeps the p95 at 5 to 17 units (0.05 to 0.18 heights),
  at most about 1.5 times running's (climbing, 0.6% of the time, is the 17).
- **Walls decide it.** Without the last-known-wall clip the walk, run and dash p95 at K = 2 is 0.217 to 0.277 heights: a blocked monster
  keeps its full velocity in the game. A real DM needs the building collision (`Scene::segmentBlocked`, the chase camera's volumes) in its
  step. The clip only knows the wall touched at t - K; a collision step also catches walls first touched inside the window.
- **The model has to step like the game:** a frame moves the monster by the previous frame's velocity, then steers. Stepping the other
  way answered a press a frame early and nearly doubled the p95 on stick changes.
- **Heading is the weak part:** 5.5 to 6 degrees p95 for the AI, 21 for the pad (40 in the windows after a D-pad press or release).
  The ported `MonsterDynamics::updateTurnMotion` predicts the logged turn rates no better than holding the last one (worse for the AI,
  which barely uses the turn input), so the replay holds it. In some frames the logged turn rate holds at 5 to 8 rad/s with no turn
  input, so something else turns the monster there. Which code is not established (`StateRun::update` also handles turning in place and
  calls `Monster::updateLock`, still assembly); a DM that draws the facing right needs it found and ported.
- **Pinned runs:** at 30 Hz the AI often runs into a wall for a second or more (in one 1 vs 1, a third of the fight). The game's velocity
  stays at full speed and the true position saw-tooths (in one case 14 units back every third frame), which no predictor follows. A pad
  held forward into a building does it too. The tables report them apart from free running; counted in, the walk, run and dash p95 at
  K = 2 is 0.100 to 0.160.

**Limits of the replay.** Offline: no jitter, loss or smoothing, so the error is the correction before any blending. The pad is digital
and scripted; analog sticks, camera turns and a human's attacks are not in it, and a human who attacks spends more time in states the
model does not know. 30 Hz only, one machine, two stages for the AI and one for the pad.

Reproduce (on the scratch branch, after `sh tools/build_runtime.sh build_dev wotm`):

```sh
sh tools/dm_movelog.sh <dir> 150 2 3,1,1 7 11 23    # also 3,1,2,4,5,7,8,9,1 (same seeds), 3,1,2 and 3,1,2,4,5,7,8,9,2 (seed 7)
WOTM_AIVSAI=0 PS2X_PAD="$(python3 tools/dm_padscript.py 5 150)" sh tools/dm_movelog.sh <pad dir> 150 2 3,1,1 7
python3 tools/dm_replay.py <dir>/3-1-1_*.movelog --step 2 --turn reckon            # --who human for the pad runs
```

---

## Limits

- Native timing only, on one Mac under load; the browser and Windows figures apply the measured shares to `SPEED`'s frame costs.
- 16 and 30 monsters are straight lines from 2 and 8; the per-pair work that grows with the square of the count is not in them, so they
  are lower bounds (`ARCH` D5 says the same of its own estimate).
- One stage (1), one seed, AI vs AI. Human play moves the camera and presses more often; fights in buildings break more.
- `SCALE` (frame cost measured at several monster counts, `Scene` stream bytes) had not landed when this was written; its numbers should
  replace the straight lines above and fill C's bandwidth.
- The felt-delay figures are computed from the delay rules and `LAT`'s measured stages, not measured for the new designs.
