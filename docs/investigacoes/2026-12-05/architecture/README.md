# Architecture report: the game's real limits, where the port came from, and the road to 10-30 players in one game (2026-12-05)

*Dated research record, kept as written on 2026-12-05; the code has moved on since (the server's copy, the server clock, thin
clients, past-16 fights). The current behavior is in `docs/ONLINE.md` and `docs/passos/NATIVO.md`.*

Research only: no code changed, nothing built or run. Base: `origin/wip/browser` at `c40c7cc8`. Every claim names a file, a doc or a
commit; "unknown" means no doc or code I read gives the number.

## How to read this

- **Sizes** in lines of code: "doc" is a figure from a repo doc; "est" is my own rough estimate, unverified, order of magnitude only.
- **Source keys** (all on `origin/wip/browser` unless marked):
  - `GW` = `master:docs/investigacoes/2026-11-30/global-world/README.md` (only on `master`)
  - `16M` = `docs/investigacoes/2026-10-18/16_monstros.md`
  - `SPEED` = `docs/investigacoes/2026-12-01/sim-speed/README.md`
  - `PERF` = `docs/investigacoes/2026-11-19/performance-audit.md`
  - `RB` = `docs/investigacoes/2026-11-16/rollback-spike/README.md`, `RBP` = `docs/investigacoes/2026-12-02/rollback-paged/README.md`
  - `SIZING` = `docs/investigacoes/2026-12-02/server-sizing/README.md`, `LAT` = `docs/investigacoes/2026-12-01/online-latency/README.md`
  - `FRONT` = `docs/passos/FRONTEIRA.md`, `NAT` = `docs/passos/NATIVO.md`, `WEB` = `docs/passos/WEB.md`, `ONLINE` = `docs/ONLINE.md`
  - `INV` = the limitations inventory (Lane's handoff `wotm-limitations.md`, outside the repo), cited by item number
  - `SCRUFFY` = `scruffy10K/war-of-the-monsters-pc` at `1faa32b` ("Initial release"), cloned at `~/projects/wotm/port`
  - `UP` = Yan's upstream, `upstream/master` at `64ddee6e` (2026-11-18)

## Summary

1. **The walls are the 2002 engine, not our bugs.** One game thread, a 32 MB memory layout with absolute addresses, tables sized for 16
   monsters and 8 controllers, and physics tuned per 60 Hz field (section A, C).
2. **wotlane already left the PS2 behind** (no GS, VU1 or IOP emulation in the game executable) and added what neither ancestor has:
   determinism, lockstep and rollback netcode, a server with an always-on world and drop-in, and a browser build (section B).
3. **Lockstep cannot reach 30 players.** Every device simulates every monster, and the worst link and the slowest device set the pace for
   everyone. A straight-line estimate puts 30 monsters at about 22 ms of simulation per frame in Chrome on an M1 Max, and 3 to 4.5 times
   that on players' Windows PCs, against a 33 ms frame (section D, table in D5).
4. **16 in one fight is inside the engine** (its tables are sized for 16). Past 16 needs a rewrite of `TheGame`, and that only pays when
   only the server simulates.
5. **Recommended path:** a crowd arena now (8 fight, the rest watch and queue), then 16 monsters and inputs past 8, then a server that
   picks the input frames, then a headless game on the server, then thin clients that draw what the server streams. Two cheap
   measurements come first (section E).

---

## A. The original game and engine, in one page

| Thing | Value | Source |
|---|---|---|
| Hardware target | PS2: EE (MIPS) CPU with VU0 and VU1 vector units, GS rasterizer, IOP for sound and I/O | `docs/PLANO.md` layers 1-2, `FRONT` |
| Code | `SCUS_971.97`, 7.4 MB ELF, not stripped; 5,382 functions; C++ built with SN ProDG ee-gcc 2.95.2 `-O2`; 294 named classes | `docs/ANALYSIS.md` "ELF", "Open items"; `docs/PLANO.md` |
| Threads | **One.** The main thread (entry 0x100008) runs from boot to the fight; 2 semaphores are created and never used; no timer interrupt | `FRONT` "What the game uses of the scheduler" |
| Sim clock | 60 Hz fields (timer 1, 9,619 ticks per field). `dt = 1/updateRate`, Euler integration. Fur springs are stable only with `dt^2*k/m` under about 4; monster turning only at a rate of 21 or more | `NAT` "Physics with dt" |
| 30 Hz mode | With 3 or 4 players `Shell::Use30HzMode` calls `timerInit(30)` and switches the VRAM layout | `NAT` "Rate ceiling" |
| Memory | 32 MB EE RAM. The stage image is pre-linked for address 0xA00000; stage and monsters load back to back; one monster costs about 1.2 to 1.6 MB | `16M` "What prevents it", `GW` 4 |
| Controllers | 8 pad inputs: `inputInit` opens 2 ports x 4 slots | `NAT` "3 and 4 player split screen" |
| Player slots | 4 (`m_monsters[0..3]`), AI from slot 4 on; 4 cameras, 5 views, 4 HUDs | `NAT` split screen; `16M` table |
| Monster tables | 16 (`TheGame::m_slots`, stride 0x11190; `EnemyInfo::s_info[16][15]`, rebuilt every frame) | `16M` "What already supports 16" |
| Monster files | 12 (`FILE_MAX_SLOTS 14`: stage, 12 monsters, end marker) | `src/common/file.cpp:4`, `16M` |
| Other fixed tables | Interactives 1,024 (no overflow check); destructibles 1,400; CS slots (monsters, debris, shots) 1,024; power-ups 100; `texInfo` 1,000 | `GW` 4, `16M` |
| Retail maximum | Endurance keeps 6 monsters loaded; elimination preloads 10 | `16M` |
| Renderer | The `hier` walk builds VU1 packets (hand-written assembly `hierTraverseAsm`, `pktAddVu1ObjAsm`); VU1 microcode transforms and lights, GS rasterizes; VU0 microprograms in `hier`, shadows, particles | `FRONT` table; `docs/PLANO.md` pitfalls; `docs/ANALYSIS.md` (`.vutext` 46 KB) |
| Sound | 989snd driver on the IOP (`989SND.IRX`); a bank per monster type, "lo-res" banks with more than 3 slots; SPU RAM 2 MB | `docs/ANALYSIS.md` "Disc"; `16M` "Risks" |
| Movies | `.PSS` MPEG-2 through the IPU | `docs/ANALYSIS.md`, `FRONT` |
| Frame loop | `rtMain`: input, then per view: cull, `hier(view,0)`, `TheGame::Update` (view 0), animation, `Update2`, particles, debris, `hier(view,1)`, DMA; then sound and pacing | `docs/passos/ESPINHA.md` "Game loop" |

---

## B. Original recomp architecture vs ours

Lineage first, because it is easy to mix up:
- **PS2Recomp** (ran-j) translates the ELF into C++ (one C++ function per MIPS function on an emulated RAM) and ships a runtime that
  emulates the hardware (`docs/PLANO.md` layers 1-2).
- **scruffy10K's PC port** is a separate Windows port on PS2Recomp. **wotlane does not descend from it**: no doc or commit in this repo
  names it. Lane's first macOS attempt (handoff `wotm-war-of-the-monsters.md`) was a fork of it.
- **Yan's repo** (`yanm1103/War_of_the_Monsters_recomp`) is our upstream: a decomp plus a native layer on a PS2Recomp fork. wotlane
  forked it; the merge base is `b2fb7771` (2026-10-27). Since then: 1,410 commits on `wip/browser` that upstream lacks, 377 the other way
  (`git rev-list --count`).

| Area | scruffy10K PC port (PS2Recomp runtime, emulated GPU) | Yan's upstream (`UP`) | wotlane now (`wip/browser`) |
|---|---|---|---|
| Goal | Windows player build | Easy-to-mod native PC port, decomp on the mod surface (`docs/PLANO.md`) | Browser first, online (`TODO.md` "Direction"); native build kept |
| Threading | Game thread, VU1 worker thread, GS software raster band threads, PS2 scheduler (`SCRUFFY` `ps2xRuntime/src/lib/ps2_runtime.cpp:3530`, `ps2_memory.cpp:321`, `gs/gs_cpu_backend.cpp:2464-2526`) | `wotm.exe`: one game thread running the main PS2 thread directly, vblank from a host thread, no PS2 thread switching (`UP` `docs/guides/BOUNDARY.md`, same text as `FRONT` "Scheduler") | Same game thread. Browser: the game runs on its own worker thread and the page's main thread draws and presents through `requestAnimationFrame` (`WEB` "Frames", audio paragraph). Native: a separate window thread (`NAT` "Snapshot") |
| Renderer | Emulated GS with OpenGL and Direct3D 12 back ends, VU1 run by high-level kernels (`SCRUFFY` `README.md`, `lib/gs/`, `lib/vu/`) | Native raylib renderer that reads the scene hierarchy from EE RAM; VU1 and GS off (`PS2X_NO_VU1`, `PS2X_NO_GS`), geometry 99%+ matched to the emulated VU1 (`docs/PLANO.md`) | Same renderer, plus vertex lighting, skinning, dust and shadow silhouettes in shaders, on by default in the page (`docs/investigacoes/2026-12-02/gpu-render/README.md`), WebGL2 in the browser |
| Audio | Host reimplementation of 989SND at the IOP command level (`SCRUFFY` `lib/ps2_snd989.cpp`) | Native 989snd engine `native/wotm_snd.hpp`, no IRX loaded (`FRONT` IOP row) | Same engine with its state as flat data (74 KB, snapshot-safe) and an AudioWorklet player in the browser; mixing stays on the game thread because the game polls it (`docs/investigacoes/2026-12-03/sound-state/README.md`) |
| Input | Local pads, local 2 players (`SCRUFFY` `README.md`) | Keyboard and gamepads per player, up to 4 local (`docs/PLANO.md` milestone 5) | Plus network input for 8 seats; seats 5-8 drive CPU-slot monsters with pad input (`padAI`, `native/runtime/wotm_multi.inc`); touch controls; key rebinding |
| Memory | PS2Recomp default 32 MB (`tools/runtime_patch/wotm-runtime.patch:1418`) | 64 MB runtime, game sees 32, monsters load above 32 MB; up to 8 monsters (`UP` `docs/guides/NATIVE.md:319,449`) | Same, plus a 4 MB map reserve at the top (`native/wotm_stagemap.hpp:20-21`) and written-page flags for rollback (`RBP`) |
| Determinism | None needed | None (game timer from the host clock, `dt` follows real time) | Fixed step (`WOTM_FIXEDSTEP`), virtual clock, sound mixed one frame at a time (`NAT` variable table); host sin/cos replaced by translated newlib fdlibm (`INV` 2.1); per-frame state hash; synctest (`tools/synctest.sh`) |
| Netcode | None | None (`UP` has no `native/net`) | Lockstep over a relay, per-player input delay from round trips (`ONLINE` "Input delay"); rollback hybrid behind `WOTM_ROLLBACK`, off by default (`ONLINE` "Rollback"); drop-in to a running world fight (`ONLINE` "The global world") |
| Server | None | None | `wotm_server`: lobbies (16 max, `native/net/wotm_net_server.hpp:36`), always-on world `WRLD` with rotation, vote, bots and drop-in, holdback, desync quorum, slow-player note (`ONLINE`). Holds no game state |
| Browser | None | None (a separate web model viewer only, `docs/passos/VIEWER_WEB.md`) | Emscripten wasm with JSPI, pthreads, WASMFS, WebGL2, 512 MB initial memory (`wotm-runtime.patch:374-375`); Chrome, Edge, Firefox, Android Chrome; no Safari or iOS (`WEB` "Browser check") |
| Assets | Launcher extracts the user's ISO; the Player ZIP ships a precompiled game (`SCRUFFY` `SETUP.md`) | Each person generates the C++ from their own ISO; generated code never published (`docs/PLANO.md` "Copyright") | Same rule natively; the site streams the disc to visitors as 1 MiB chunks with a cache (`WEB` "Disc cache"; `INV` 2.6) |
| Build and sim id | Versioned game receipt (`SCRUFFY` `SETUP.md`) | Version header (`UP` `native/wotm_version.hpp`) | `tools/build_id.py`: a simulation id over every sim file in `native/` (explicit SIMULATION, PRESENTATION, NOT_IN_GAME lists, `docs/investigacoes/2026-12-03/sim-id-split/README.md`); lobbies compare it; versioned builds under `/b/<page id>/` (`GW` 3.3) |
| Players per fight | 2 local | 4 local; up to 8 monsters with CPUs | 8 online humans, 8 monsters |

---

## C. The hard limits that remain, and why

| # | Limit | Number today | Why it exists | Can it move? |
|---|---|---|---|---|
| 1 | Humans per fight | 8 (`kMaxPlayers`, `native/net/wotm_net_proto.hpp:30`) | The game reads 8 pads and has 4 player slots; seats 5-8 are CPU slots fed pad input | Yes, with a new input path for CPU slots 9-16 (D2). Not past the monster limit |
| 2 | Monsters per fight | 8 supported, 12 files, 16 tables | `sizeof(TheGame)` holds the 16 `Monster`s inline (1.1 MB), and `EnemyInfo` is `[16][15]` (`16M`) | To 16 with patches (`fileStatus`, costumes). Past 16 only by rewriting `TheGame` (D8) |
| 3 | Cost of each monster | Simulated frame on an M1 Max: native 2.30 ms (1 vs 1), 4.71 (8); Chrome 3.40, 7.45; Firefox 5.54, 11.05. About 0.4 to 0.9 ms per extra monster (`SPEED` table). Players' Windows PCs: Firefox 19 to 25 ms per 1 vs 1 frame, 3 to 4.5 times slower (`SPEED`) | One serial game thread; pairwise checks grow with n squared (1 to 6 line-of-sight tests per frame with up to 4 monsters, up to 120 to 240 at 16, `16M`) | Only by cheaper frames (D6). Game logic cannot run in parallel |
| 4 | Tick | 60 Hz fields; 30 Hz mode with 3 or more online players (`proto::matchStep`, `wotm_net_proto.hpp:536`) | Physics and animation are tuned per field (`NAT` "Physics with dt") | No: a new rate means retuning every constant (`INV` 1.8) |
| 5 | Memory layout | Runtime 64 MiB, game sees 32 MiB (`wotm-runtime.patch:1441-1443`); stage images total 96.8 MiB | Stage pre-linked at 0xA00000; fixed load regions; blocking level load (`GW` 4) | RAM size is a constant; the layout is not. A "super map" is not feasible (`GW` 4 verdict) |
| 6 | Fixed tables | Interactives 1,024, CS 1,024, destructibles 1,400, `texInfo` 1,000 | Compile-time arrays in translated code, touched from many functions (`INV` 1.4) | One table at a time through hooks, with the risk of missed direct uses |
| 7 | Bit-exact determinism | Every PC must compute the same bits; any `native/` sim change forks the sim id | Lockstep sends inputs only (`ONLINE` intro) | Inherent to lockstep. Disappears for clients that do not simulate (D5) |
| 8 | Pace and delay | Each player's delay covers the path to the slowest other player, clamped 1-15 frames (`ONLINE` "Input delay", `kMaxDelayFrames`); the match runs at the slowest member's frame rate (`ONLINE` "A player who holds the match back") | Lockstep needs every input before a frame | Partly by changing who picks the frame (D3); fully only with a server sim (D5) |
| 9 | Rollback window | 0 to 3 frames; a slow device stays at 0 | A redone frame costs about as much as a played one (`RBP` table: slow thread window 0) | Grows only with cheaper frames; shrinks as monsters are added |
| 10 | Cameras and HUDs | 4 cameras, 4 HUDs; seats 5-8 use a wotlane chase camera that avoids buildings (`docs/investigacoes/2026-12-03/hud-camera/README.md`) | Engine sized for 4 players | Native cameras and HUD per seat (as the chase camera and the K/D overlay already do) |
| 11 | Browsers | No Safari or iOS (no JSPI before Safari 27); 512 MB initial wasm memory | Link options in `wotm-runtime.patch:374-375` | Wait for Safari 27, or try an Asyncify build (cost unknown, `INV` 4.1) |
| 12 | Publishing | Generated C++ and disc assets are not publishable | Translation of game code (`docs/PLANO.md` "Copyright") | Only by rewriting every system and replacing all assets. Not legal advice |

What already moved (so it is not on this list): hardware emulation (closed, `FRONT` last paragraph), Grow with real hit volumes up to
1.5x (`NAT` "The global world's rules"; `docs/investigacoes/2026-12-04/grow-cap/README.md`), drop-in for seats 5-8 (`ONLINE`), desync
quorum (`ONLINE` "What is different online"), server CPU (`SIZING`: one 8-player room is about 3.4% of a core on loopback).

---

## D. Architecture options toward 10-30 players in one seamless game

"Seamless" here means one shared fight on one stage that people join and leave without a lobby or a reload.

### Ranking (payoff over cost)

| Rank | Option | Payoff toward 10-30 | Size (lines) | Risk |
|---|---|---|---|---|
| D1 | Crowd arena: spectators, queue, winner stays | Medium: 30 people present, 8 fighting | about 400 doc, on top of spectate (PR #301 open) | Low |
| D2 | 16 in one fight: 16 monsters, then inputs past 8 | High: 16 bodies; 16 humans on fast devices | 400-800 + 1,500-3,000 (est, `INV` 1.1, 1.2) | Medium |
| D3 | Server-clocked inputs (nobody waits for anyone) | High in mixed-region rooms | 1,000-2,000 (est) | Medium |
| D4 | Headless game on the server (referee, donor, persistent world) | Medium alone; required for D5 | 1,000-2,000 (est) | Medium (VM cost, legal) |
| D5 | Server-authoritative sim, scene streaming, thin clients | Highest: any device, any count up to the sim's limit | 5,000-10,000 (est) | High |
| D6 | Cheaper frames and parallel pieces (sim is already off the main thread) | Medium for lockstep | 300-3,000 per item (doc/est) | High for parallel math |
| D7 | Sharded arenas in one world | Low for "one game" | about 500-1,500 doc | Low |
| D8 | `TheGame` rewrite past 16, with area of interest in the sim | High, but only after D5 | 5,000-10,000 (est) | Very high |

### D1. Crowd arena (cheapest, start here)

8 fight; everyone else watches the same fight, queues, and takes a seat when one frees; the winner keeps the seat (`GW` 3.7 item 3).

| | |
|---|---|
| Unlocks | 30 people in one place seeing one fight, now. Proximity voice (PR #297 open) and the K/D overlay make it social |
| Size | About 400 lines on top of spectate and drop-in (`GW` 3.7, doc). Drop-in is merged (#283, #289); spectate is PR #301 |
| Risks | Each spectator simulates the whole fight, so a phone may not keep up; catch-up takes T/(s-1) for a fight T seconds old at s times real speed (`GW` 3.6). Waiting is less fun than playing |
| Prerequisites | Spectate (#301) |
| Toward 10-30 | Presence for 30, play for 8. Seats rotate, so everyone plays |

Cheap wins that belong with it (all doc figures): rollback default-on after its soak (built, `TODO.md` "Ongoing"), batched server sends
(about 150 lines, `GW` 3.9), a second regional VM with a ping race (about 150 lines plus ops, `GW` 3.7 item 4).

### D2. 16 in one fight (16 monsters, then inputs past 8)

Two parts, in order:
1. **16 monsters.** A native `fileStatus` with 32 slots behind the small, decompiled `file.cpp` accessors; AI costumes outside the
   Shell (`m_costume[2+j]` overruns `m_mode` from AI 10); spawn points; sound banks (`16M` steps 3-4).
2. **Inputs past 8.** `kMaxPlayers` and the wire fields, server seats, `padAI` (`native/runtime/wotm_multi.inc`) extended to CPU slots
   9-16, a chase camera and native HUD per seat.

| | |
|---|---|
| Unlocks | 16 bodies in one fight (bots or humans). 16 humans in lockstep for fast devices |
| Size | 400-800 for part 1 and 1,500-3,000 for part 2 (`INV` 1.2 and 1.1; both est, unverified) |
| Risks | Cost: 16 monsters estimated at 7.9 ms native, 12.9 Chrome, 18.4 Firefox per frame on an M1 Max, and 55 to 80 ms in Firefox on players' Windows PCs, past the 33 ms budget (`SPEED`, straight-line estimate, unmeasured). RAM: 16 monsters are 20 to 25 MB above the stage (`16M`) in a 32 MB upper region that also holds the 4 MB map reserve. Stages with boss slots hold fewer (`16M`) |
| Prerequisites | Sim speed work (D6); a measured 16-monster frame (section E step 2) |
| Toward 10-30 | Reaches 16, the engine's own ceiling. The first step that is needed under every later design |

### D3. Server-clocked inputs (lockstep where nobody waits for anyone)

Today each player's input delay is set so it reaches the slowest other player in time (`ONLINE` "Input delay"), and the server relays.
In this design the server owns the clock: it stamps each arriving input with the frame it applies to and sends the stamped stream to
all. The server never waits for a member. It already does this for bots: it makes their inputs "up to the newest frame any member has
sent, so nobody waits for a bot" (`ONLINE` "Bots"). A member whose input arrives late has it land a frame later. A member whose stream
arrives late runs behind real time, alone.

This is different from the discarded time sync (`TODO.md` "Discarded"; `docs/investigacoes/2026-11-24/time-sync/README.md`), which kept
per-player delays and stretched the leader's frames. Here no frame is stretched and no player paces another.

| | |
|---|---|
| Unlocks | Each player's felt delay depends on their own round trip only. A far player no longer raises everyone's delay. The server's pacing (waiting for the slowest) goes away |
| Size | 1,000-2,000 (est: server clock and stamping, client timeline, holdback and drop-in changes, tests) |
| Risks | Changes the core timeline that rollback, drop-in, the holdback and the hash check all use. A player on a bad link feels more delay than today's averaged rule. A slow device still falls behind and must be moved to watching or dropped |
| Prerequisites | None hard; easier after rollback is default-on and soaked |
| Toward 10-30 | Removes the "worst link sets everyone's delay" coupling, which grows worse with every player added. Does not fix device cost (every client still simulates every monster) |

### D4. A headless game on the server

Build `wotm` without a window, GL or audio device and run one per world fight on the server, as a member that sends no input. Linux
builds exist (`tools/build_runtime.sh` is the macOS and Linux build); a no-window mode is unknown (hidden-window native runs exist, for
example `tools/synctest.sh`).

| | |
|---|---|
| Unlocks | The server holds the truth: it is the drop-in donor (no state uploaded from a player's home link, `GW` 3.6), the desync referee, and the source of honest kill counts for a leaderboard (`GW` 3.7 item 2 says client reports are only as honest as clients). The world can keep fighting (bots) with zero humans, which `GW` 3.2 says is impossible today |
| Size | 1,000-2,000 (est) |
| Risks | CPU: the VM must simulate in real time; an 8-monster frame is 4.71 ms native on an M1 Max (`SPEED`) and the cloud CPU's speed against that is unknown. The e2-micro is shared-core (a quarter vCPU sustained, `SIZING` 3), so this needs a dedicated core. Bits: a native x86 Linux sim must match wasm clients; VU0 edge cases are unit tested on Linux, Windows and wasm in CI (`9809a7f7`), and whether every x86 vs ARM case is closed is unknown (`INV` 2.1 listed `VMINI`/`VFTOI` as open). Running the wasm build under node would give the browsers' exact bits; whether it can run headless (it links JSPI, WebGL2, WASMFS) is unknown. Legal: the server would execute translated game code as a service. Not legal advice; same family of risk as streaming the disc (`INV` 2.6) |
| Prerequisites | Spectate (a member that only receives); a headless build target |
| Toward 10-30 | The foundation for D5. Useful on its own for the world |

### D5. Server-authoritative sim, scene streaming, thin clients (vs lockstep at scale)

The server's game (D4) is the only simulation. Clients send inputs and draw what the server sends. What to send already exists in shape:
the renderer draws from a `Scene` snapshot copied on the game thread at the end of `hier(0,0)` and at `timerWaitForMinUpdateRate`
(items with matrices, 31 palette matrices per skinned item, particles, shadows, lights, fog, camera; `NAT` "Snapshot"), plus text and HUD
polygons from hooks (`FRONT` "Drawing packets"). Raw RAM is the wrong thing to stream: 0.75 MB of 4 KB pages change per frame in a 1 vs
1 and about 1.5 MB with 8 monsters (`RB` table). Clients need the meshes and textures; the standalone viewer already draws stages and
monsters from disc files without running the game (`native/viewer.cpp` in `NAT` "Overview"; `docs/passos/MODELOS_3D.md`).

**Area of interest (network side):** each client gets full-rate updates for what is near its monster and its camera, and slower or no
updates for the rest. This is where interest management pays first, because it cuts bandwidth without touching game code.

**Client prediction, honestly:** the game's logic cannot run one monster alone, so a thin client cannot predict its own monster's
moves. The camera and the interpolation between received frames stay local. Felt delay is about the player's own round trip plus one
server frame plus the interpolation buffer.

| | Lockstep at 16-30 (today, scaled) | Server-clocked lockstep (D3) | Server-authoritative thin clients (D5) |
|---|---|---|---|
| Who simulates | Every client, every monster | Every client, every monster | The server only |
| Device cost at 30 monsters | Straight-line est from `SPEED`: 13.5 ms native, 22.4 Chrome, 31.3 Firefox on an M1 Max; 3 to 4.5 times that on players' Windows PCs; budget 33 ms at 30 Hz. Lower bound: n squared pair checks not counted | Same | Drawing only |
| Felt delay | Own half round trip plus the slowest other player's half, in whole frames | Own round trip plus a margin | Own round trip plus about 1 server frame plus interpolation |
| Who sets the pace | The slowest member | Nobody (late members fall behind alone) | The server |
| Desync | One client can stop or skew a match (quorum helps) | Same | Impossible by design |
| Cheating | Inputs only; kills unverifiable | Same | Inputs only; server state is truth |
| Late join | State from two donors, up to 64 MB (`ONLINE` drop-in) | Same | Start streaming |
| Bandwidth per client | Inputs: about 12 bytes per player per frame (`GW` 3.9) | Same | Unknown. Measure the `Scene` delta size first (section E step 2) |
| Server CPU | Relay, about 3.4% of a core per 8-player room (`SIZING`) | Relay plus a clock | One full sim per fight, on a dedicated core |
| Phones | Struggle (30 Hz, light drawing) | Struggle | Fine |
| Reuses | Everything that exists | Most of it | The renderer, sound engine, server, page; replaces the client sim path |

| | |
|---|---|
| Unlocks | Device cost and the slowest-member effect stop mattering. Phones play 16-monster fights. No desyncs. Spectators are cheap |
| Size | 5,000-10,000 (est: scene capture and delta encoding, area of interest, render-only client, sound events per listener, HUD per seat, input path, interpolation, tests) |
| Risks | Bandwidth is unknown. Mapping server objects to client meshes (stage addresses are fixed by the 0xA00000 pre-link; monster load addresses depend on load order). Sound: the game tracks events per player for 4 players (`SoundManager::m_events [4][4]`, `NAT` split screen), so 5+ listeners need client-side placement of sound events. A server outage ends every fight. Egress cost grows with players (`GW` 3.9 gives about $0.10/GB as a figure to check) |
| Prerequisites | D4; D2 for more than 8 bodies; the bandwidth spike |
| Toward 10-30 | The only design where 16 (and later 30) players on ordinary devices share one fight. Lockstep stays for small private lobbies |

### D6. Cheaper frames and parallel pieces (the sim is already off the main thread)

Status: in the browser the game runs on its own worker thread and the main thread only draws (`WEB` "Frames"); natively a window
thread presents (`NAT` "Snapshot"); drawing work moved to the GPU (`docs/investigacoes/2026-12-02/gpu-render/README.md`). So "move the
sim off the main thread" is done. What is left:

| Lever | Gain | Source |
|---|---|---|
| VU0 wrapper copies (`executeVU0Microprogram` memsets and copies about 1 KB each way) | About 4% of a native frame | `SPEED` "Next" |
| World-transform cache (`hierTraceCsList` recomputes every object every frame) | 18-22% (1 vs 1), 39% (8 monsters, Firefox); high determinism risk | `PERF` item E |
| Skip VU1 packets nobody reads | 3.5-3.9% | `PERF` item G |
| Parallel pure math inside a frame (per-object transforms on the 8-thread pool, `-sPTHREAD_POOL_SIZE=8`) | Unknown; must stay bit-exact and order-independent; game logic stays serial | est 1,500-3,000, unverified |

| | |
|---|---|
| Unlocks | Bigger rollback windows, 16 monsters on mid devices, steadier phones |
| Risks | Every change must give the same bits (`SPEED` shows the method: A/B every call, synctest, desync matrix). Rewriting the walk's own code gained nothing (`SPEED` section 1) |
| Toward 10-30 | Helps lockstep reach 16 on more devices. Does not change the lockstep scaling wall |

### D7. Sharded arenas in one world

Several fights run at once inside one world shell: shared voice, chat, leaderboard, spectate any fight, move between fights at a death
or round end.

| | |
|---|---|
| Unlocks | 30 people in one place without engine work; each fight stays at 8 (or 16 after D2) |
| Size | Rooms and matchmaking about 500, all of phase 3 about 1,500 (`GW` 3.7 and 3.12, doc) |
| Risks | It is not one fight. Lane's north star says expect 1-2 rooms and not to spend on multi-room (Lane's handoff `wotm-limitations-roadmap.md`, "North star", outside the repo) |
| Toward 10-30 | Socially yes, in one fight no. Pairs well with D5 later (each arena is a server sim) |

### D8. `TheGame` rewrite past 16, with area of interest in the sim

Decompile `TheGame` and the code that indexes its monster slots, move the `Monster`s out of `TheGame` into a native table, replace
`EnemyInfo`'s `[16][15]` pair table with a list of nearby pairs (area of interest inside the sim), grow the Interactives, CS and
`texInfo` tables, and raise the runtime RAM to 128 MiB (30 monsters at 1.2-1.6 MB each are 36-48 MB, more than the 32 MB upper region).

| | |
|---|---|
| Unlocks | 17-30 bodies in one fight |
| Size | 5,000-10,000 (est; `INV` 1.2 says 5,000+). Decomp status on 2026-10-15 (`config/status.csv`, owner-maintained, not refreshed since): `game/TheGame` 14 asm, 14 equivalent, 11 matched; `EnemyInfo::update` (1,732 bytes) asm; `game/MonsterStates` 158 asm functions |
| Risks | Translated code reaches the slots by raw offsets; a missed access corrupts memory silently. AI, camera and HUD were designed for 1-2 humans and up to 3 AIs (`16M` "Gameplay"). Clients cannot afford it, so it is server-only (D5) |
| Prerequisites | D5 running, so only the server pays; decomp of the touched code |
| Toward 10-30 | The only way to 30 bodies in one fight. Last, and only if 16 is not enough |

---

## E. Recommended sequence

| Step | What | Gate before the next step |
|---|---|---|
| 0 (in flight) | Rollback default-on soak; spectate (#301); VU0 wrapper speedup; proximity voice (#297) | A day of live play with no desync |
| 1 | **D1 crowd arena** (winner stays, queue) | Spectators on a mid laptop keep up with an 8-monster fight |
| 2 | **Two measurements** (est 100-200 lines each): (a) a 16-monster offline fight's frame cost, native, Chrome, Firefox and one Windows PC; (b) the `Scene` snapshot's bytes per frame, raw and delta-compressed, in 1 vs 1 and 8 monsters | Numbers that say how far lockstep goes and whether streaming fits a home connection |
| 3 | **D2** 16 monsters, then inputs past 8 | 16 humans on fast devices hold 30 Hz |
| 4 | **D3** server-clocked inputs | Near players' delay no longer moves when a far player joins |
| 5 | **D4** headless game on the server, first as the world's referee and drop-in donor | Server sim keeps real time on its VM and matches clients' hashes |
| 6 | **D5** thin clients: spectators first (watch on a phone without simulating), then players | Felt delay and bandwidth within targets Lane sets |
| 7 | **D8** only if 16 is not enough, server-only | |

D6 runs alongside every step. D7 only if Lane wants several fights at once.

## Decisions for Lane

1. Is **16 in one fight** enough for the north star, or are **30 in one fight** a must? That decides whether D8 is ever built.
2. Is it acceptable for **the server to run the game** (D4, D5), with a dedicated-core VM and the legal question above?
3. Is it acceptable that **thin clients have no local prediction** (felt delay is the player's own round trip plus about a frame), in
   exchange for no "slowest member" effect and no desyncs?
