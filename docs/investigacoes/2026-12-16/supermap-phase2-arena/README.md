# Super map Phase 2 prep: a level patch arena past 4 MB behind the big-map gate (2026-12-16)

The level patch arena (`native/wotm_levelpatch.hpp` `kArena`, 4 MB at `0x37FE000`, under the big-fight page) is the first limit a dense
city hits. Upstream's Maua stage (`docs/investigacoes/2026-12-15/levelpatch-maua-port/README.md`, local corpus only) needs 8,229,248
arena bytes and 926 of 1024 Interactives; with 4 MB, 21 of its prop models are skipped and only 5 of 576 props load. This note is
the design of a larger arena that applies only when the big-map gate is armed (super map Phase 1, PRs #481 to #483), written before
the code.

## Where it goes

The 128 MB server copy's RAM above the 64 MB layout, as Phase 1 lays it out (`wotm_bigmap.hpp`, `wotm_bigfight.hpp` after #475 and #481):

| Range | What |
|---|---|
| `0x4000000` up to `kSpillLimit` | files spilled above the layout (`FileTable::loadAddr`), growing up from `0x4000000`; #483's dormant stage relocation (`kStage`) would load the image and the monsters' files from `0x4000000` too |
| `0x6E00000..0x7E00000` | **the big arena (16 MB), this design** |
| `0x7E00000..0x7E86000` | the moved tables (`bigmap::kBase` to `bigmap::kEnd`) |
| `0x7EDE2F0..` | the past-16 slot table's downward-step window and the slot table from `0x7EF0000` (`kExtraWindowLo`, `kExtraSlots`) |

- **Base `0x6E00000`, 16 MB, end at `bigmap::kBase`.** Maua takes half of it; a super map of 4x a stock city (the Phase 2 v1 target) is
  the reason for 16 rather than 8 (8 MB would leave Maua 155 KB).
- **`kSpillLimit` becomes `min(kBigArena, ...)`**: spilled files stop under the arena, always (gate or not), so the layout does not
  depend on the order of loads. The spill room goes from 62 MB to 46 MB; a 30-monster fight spills well under that (each monster's
  files are about 1.2 MB, and most of them stay under 64 MB). #483's relocated stage, if it is ever turned on, shares the same room
  under the same cap.
- **The same address in every build that arms the gate**, like today's arena, so the copy, a joiner taking the copy's state and a
  128 MB thin client hold the same bytes at the same places.

## When it applies

- The runtime chooses the arena when the patch is applied (`dbInitDb`'s entry), from the big-map gate's state, which latched at
  `Shell::LoadLevelFiles`'s entry: active means the big arena, anything else the 4 MB one. The library takes it as an option
  (`lp::Options`), so the unit tests and `tools/levelpatch_golden.py` can apply a patch with either.
- With the gate active, the copies' and props' Interactives budget is the moved table's 2048 (`bigmap::interactiveSlots`) instead of
  1024, as `TODO.md` ("Level patch port") asks. Maua (926) fits either way; a super map will not.
- Everything that knows the arena follows the one in use: the rollback snapshot and the state hash cover `[arena, arenaTop)`, the
  "a load whose files reach the arena gets no patch" check, `WOTM_LEVELPATCH_DUMP`, the offline reload. With the big arena, files
  below 64 MB never reach it (spills stop under it), so that check only matters for the 4 MB one.
- `tools/lvl.py` and `tools/lvlprop.py` get the big arena as a choice too, so the golden suite compares both arenas byte for byte.

## Who can load a stage whose patch needs the big arena

The big arena is only a fact on a runtime with 128 MB. Everything else follows from two facts of the current code:
- **RAM size is fixed per build** (`PS2_RAM_SIZE`, `WOTM_GUEST_RAM_MB`): 64 MB for every game the players run (desktop and browser), 128 MB
  only for the server's copy. Guest addresses fold into the runtime's RAM (`PS2_RAM_MASK`), so on a 64 MB game `0x6E00000` is
  `0x2E00000`, inside the monsters' files: a 64 MB game must never write there, and never does, because it cannot arm the gate.
- **A thin client draws against its own loaded level.** It loads the fight's stage and monsters as any member does and draws each
  streamed frame's items by guest address (`DrawItem::node`, `docs/investigacoes/2026-12-06/thin-client/README.md`). A prop of the big
  arena is a node above 64 MB: a 64 MB thin client has no such address to draw.

So, per kind of runtime:

| Runtime | With this design |
|---|---|
| The server's copy (128 MB) | Arms the gate, applies the patch into the big arena: the full stage |
| A 64 MB member playing tier 1 (full simulation) | Cannot arm the gate. It already cannot play a big-map stage in lockstep with the copy since Phase 1 (the copy moves Interactives, texInfo and the nets; the member does not), and the arena only adds to that. A big-map stage must be refused for tier 1 on 64 MB at admission (not done yet: a Phase 1/2 follow-up for the lobby and the world) |
| A 64 MB thin client (tier 2) | Cannot load the stage as the copy has it: the props live above its RAM, and Phase 1's moved texInfo (the drawing reads it, `bigmap::texInfoBase`) is there too. It must refuse tier 2 for a big-map stage with a clear line, as it refuses a fight whose file table differs |
| A 64 MB game offline | Never arms the gate: applies the patch with the 4 MB arena, as today (`the 4 MB arena is full` lines for what does not fit) |

The 64 MB players' build stays as it is. Playing a big-map stage then needs one of:
1. **A 128 MB thin client build** (recommended next step): the player game built with `WOTM_GUEST_RAM_MB=128` and arming the gate
   for the stages that ask, used only as a thin client of a big-map world. Native desktop: a second build of the same code. Browser:
   a second wasm whose guest RAM is 128 MB (about 64 MB more of the page's memory), picked by the page when the world's stage is a
   big map; phones are the open question. The thin client's load check must then also cover the patch (the arena's bytes or a hash of
   them, beside the file table), since the file table does not.
2. **Phase 3 (Approach C2)**: thin clients draw from assets named by id instead of guest addresses, and no client needs the stage in
   its guest RAM. That removes the constraint but is far larger.

### Rejected: a bigger arena under 64 MB

The map creator's reserve (`0x3BFF000..0x3FFF000`, 4 MB) sits beside today's arena, so a two-piece arena of about 8 MB under 64 MB is
possible, and a 64 MB thin client could hold it. Rejected: it caps at 8 MB (Maua leaves 155 KB), it does not remove the need for
128 MB (the moved texInfo already lives above 64 MB), and the reserve's users (the map creator, legacy `stage.json` maps) would have to
give it up on big-map loads.

## How it is proven

- Unit tests: a patch applied with the big arena allocates from `0x6E00000` and stops at its end; the same patch with the 4 MB arena
  is unchanged (the existing digests hold); the Interactives budget is 2048 with the gate and 1024 without.
- `tools/levelpatch_golden.py`: every stage's patches with the 4 MB arena as now, and the big arena on a 128 MB buffer.
- `tools/levelpatch_proof.sh` against the base build: stock fights identical, the patched world fight as before.
- The Maua corpus (local, not committed) on the 128 MB build with the gate armed: all 576 props load, the Interactives line reads
  926 of 2048, and the fight runs (headless and muted).

## Results (on #481 at f8b25a57, with #479 under it)

- The Maua corpus on the 128 MB build with `WOTM_BIGMAP=1` (headless, muted, AI on every seat): no prop model skipped, all 576 props
  placed, `interactives: 926 of 2048 with the props (568 destructible props, one slot each)`. Process CPU per fight frame: 5.23 ms
  with 2 monsters, 17.90 ms with 8 (54% of one core at 30 Hz). The same build without the gate: 21 prop models skipped and 358 of
  1024, as on wip/browser.
- The gate-on synctest (`WOTM_SYNCTEST=4`, `WOTM_ROLLBACK_VERIFY=1`) on Maua with the big arena in use: no mismatch, no unmarked write.
  On stock CENTRAL with the gate on: no mismatch on the base build or on this one.
- A 30-monster past-16 fight (`WOTM_PAST16=1`) on the 128 MB build, whose files spill 12.7 MB above the 64 MB layout, is identical to
  the base build's on every frame both reached (1745): lowering the spill cap moves no file.
- `tools/levelpatch_golden.py`: 139 of 139 patches the same in lvl.py and native, the `objects_big` and `props_big` runs included.
- `tools/levelpatch_proof.sh` against the base build (f8b25a57's native, 64 MB): stock 8, 2 and 16-monster fights identical, the
  patch applied at 2 and 16 monsters, the 64 MB synctest on the patched stage clean, and the world fight (Chromium, Firefox, a
  native member, the server's copy) 15 of 15 with the patch and without.

## A whole big-map world, locally (2026-12-16, with #512's shadow packet guard)

`node tools/browser_mp_test/bigmap_world.mjs --mods <folder> [--c1 chrome]` runs, on this Mac:
- the server on cities 1 and 4 with `--bigmap-stages 1`, bots, the server clock and the thin stream;
- its copy, the 128 MB native build (`runtime/build_server`), with the patch;
- N1, a native 128 MB thin player (hidden, muted);
- C1 (Chromium or Chrome) and F1 (Firefox), headless and muted thin pages of the `--big` site;
- S1, a page of the same site without its 128 MB build.

The patch under test is the full Maua patch (upstream's `mods/MauaClaude`, local only) put on CENTRAL with `"bigMap": true`. For scale,
the same run used BigProof, a light CENTRAL patch. Eight seats each time (the players and bots). The Mac was an M1 Max with a load
average of 17 to 18 from other jobs.

Every run passed the same steps:
- N1, C1 and F1 are let in;
- C1 and F1 load `big/wotm.js`;
- every thin player's level is the copy's;
- S1 is refused with the big-map reason;
- once N1, C1 and F1 leave, the world moves off the big map to stage 4, and S1, joining again, gets a fight there.

| Run | Seat fps (median, min) | Wire per thin client (median, max) | Copy CPU per fight frame | Copy (ps) | Stream per frame |
|---|---|---|---|---|---|
| Maua, C1 Chromium | N1 30 (30); F1 29.9 (29.6); C1 none (taken out) | N1 4.7 (5.8); F1 6.4 (8.8) Mbit/s | 30.5 ms (29.5 to 35.7) at 30/s | 92% (max 101%) | 320 KB (largest 407) |
| Maua, C1 Chrome | N1 29.3 (14.5); C1 28.5 (14.8); F1 28.9 (12.6) | N1 5.5 (7.4); C1 6.7 (6.9); F1 7.0 (7.4) Mbit/s | 38.5 ms (38 to 42.6), the copy at 19 to 29/s | 99% (max 121%) | 392 KB (largest 481) |
| BigProof, C1 Chrome | 30 (28.8 to 29) for all three | N1 6.0 (9.9); C1 6.7 (10.0); F1 6.9 (10.1) Mbit/s | 18.0 ms (16.2 to 19.9) at 30/s | 53% (max 81%) | 147 KB (largest 423) |

What it shows:
- **The copy is the bottleneck.** On the full Maua patch it needs about one core: 30 to 43 ms of process CPU per 33 ms fight frame.
  In the second run it fell to 19 and 20 frames a second, so the whole world slowed (the thin players' seat minimum fell to 12 to
  15). BigProof costs it 18 ms. The Mac was loaded by other jobs, so these numbers are high, but the copy has no room left on Maua.
- **Wire per thin client is 5 to 7 Mbit/s median, peaks near 10, on either patch.** The copy's stream is 2 to 2.7 times larger on Maua
  before encoding, but the wire barely changes. Server egress grows by that much per thin client.
- **A slow drawing device is taken out.** Playwright's Chromium draws with SwiftShader. On Maua it fell 7.9 s behind and the server
  took it out ("your device or connection could not keep up"). The installed Chrome on its GPU and Firefox held about 29 to 30 fps.
- **Admission and rotation work as designed.** The 64 MB page sees "The world is on a big map that this game can't load yet". With no
  128 MB fighter left, the world moves to stage 4 and lets it in.

## What blocks a prod trial

1. **#512** (the shadow packet guard) must be merged: without it a one-player fight on the full Maua patch freezes at fight frame ~211 (shadow packets run over `MemoryStack::global`).
2. **A 128 MB copy on the copy VM.** `tools/build_runtime_linux.sh` configures no `WOTM_GUEST_RAM_MB`, so the Linux build is 64 MB,
   which cannot arm the gate. It needs a 128 MB Linux build (as `tools/setup_server_build.sh` does on the Mac), and the server needs
   `--bigmap-stages`. #524 adds it (`build_runtime_linux.sh --ram 128`, `runtime/build_linux128`, the server running it with
   `--sim-env LINUX_COPY_BUILD=build_linux128`). Under Rosetta on this Mac its copy took 29.5 ms per frame on Maua with 2 monsters and
   108 ms with 8, against 5.0 and 18.3 ms for the Mac build. That is emulation, so it says nothing about the VM.
3. **The copy's CPU on the VM.** Measure a Maua world's copy on the copy VM before a trial. Here it took about one M1 Max core with
   8 seats and slowed the world under load. If the VM's core is slower, the trial needs fewer seats, a lighter patch, or a faster VM.
4. **Which way pages join.** These runs joined with `?thin=1`. The page's default is a stream-first member, which switches to running
   the full game once it catches up. On Maua that runs the whole patched fight on the device: in #512's lockstep check, headless
   Chromium drew it at 4.4 fps while its game kept 32. Decide whether a big-map world keeps browsers thin, and make the page do so without the parameter.
5. **Slow devices and phones.** A device that cannot draw Maua at the fight's pace is taken out. No phone was measured.
6. **Deploy items** (`docs/passos/WEB.md`, "The public site"):
   - a `--big` dist with `big/`;
   - the coord `check_dist_wasm.sh` checking `big/wotm.wasm` (the deploy owner has this);
   - the stage's mod deployed to the server and the pages. The Maua patch is upstream's mod, not in this repo, and is packaged here as
     a CENTRAL big map only for the test.

## The copy's CPU on the prod machine type (2026-12-16)

`build_linux128` (with #512's guard) ran headless on one temporary c4d-standard-2 in the prod project and zone, deleted right after:
AMD EPYC 9B45, 2 vCPUs. The fight was the full Maua patch with every seat under the AI, at 30 Hz, for 150 s.

| Monsters | Process CPU per fight frame | One core at 30 Hz | Unpaced |
|---|---|---|---|
| 8 | 17.8 to 21.4 ms (about 18.7) | 56% | 53 frames/s |
| 16 (4 players, 12 AIs) | 25.5 to 29.3 ms (about 27) | 81% | 37.8 frames/s |

The Mac's `build_server` measures the same (20.7 and 27.0 ms); the Rosetta container's 108 ms was emulation. One c4d-standard-2 hosts
one big-map world's copy: 8 seats with room, 16 seats tight. A world's copy also records the thin stream and referees, on top of
this. Two big-map worlds on one VM would need a vCPU each, and its two vCPUs are SMT siblings.

## The prod trial: runbook

Not run yet. It waits until #507's release is live and clean.

Prerequisites:
- merged: #512 (the shadow packet guard), #517 (the big-map rotation log line), #524 (the 128 MB Linux build), and wotlane-coord #34
  (the big/ stale-wasm guard) and #35 (the switches below);
- the trial city's mod: a stock city whose `levels/<CITY>.json` says `"bigMap": true`. #530 ships stock CENTRAL as one, disabled
  (`mods/_bigmap_trial`, `docs/investigacoes/2026-12-16/bigmap-trial-stage/README.md`). The full Maua patch is upstream's mod, not
  in this repo;
- the trial commit C: this repo with all of that and the mod enabled (`mods/_bigmap_trial` renamed to `mods/bigmap_trial`). The
  trial's builds come from C;
- the rollback commit R: C with the folder disabled again (renamed back to `mods/_bigmap_trial`), in a checkout of its own. R has
  C's simulation id, since mods are not in it, but another mods digest, so its pages and its copy go together.
  - Why R is needed: a game built from C asks for the big map on that city whatever the server's flag says, and a 64 MB game refuses
    a match there. So C's own 64 MB games cannot bring the city back; R's can.
  - R's checkout needs its own runtime folder, set up as C's was (`sh tools/setup_runtime.sh`): the patched PS2Recomp and
    `recomp/retail`, `disc/SCUS_971.97` (the Linux build's VU0 code), `runtime/discroot/SCUS_971.97` and `runtime/.wotm_iso`
    (`deploy_copy_vm.sh` takes the ELF, the disc image named there and `mods/` from it).
  - Tabs opened during the trial stay on C's page after the rollback, since R shares C's simulation id, so the move to a lobby's other
    build (`followLobbyBuild`) never fires, and a reload keeps C's page. A world fight refuses such a tab for its mods ("the mods
    (creations) differ"). The page then moves by itself to the newest page of its id, which is R's (`web/builds.js` `newerPageUrl`,
    `window.wotmWorldNewerPage`), and rejoins the world as after a rotation. Until then the stall shows the refusal's own text.
    C tabs drain fight by fight, not at once: a fight whose seats a C tab took refuses R players (their mods differ) until it ends,
    and a C tab moves only once a fight refuses it, so an idle C tab can still start a C fight until it has been refused once.
    - Chosen over giving R its own simulation id: the id covers code only, by design (so the 64 and 128 MB builds share lobbies), and
      R differs from C in mods alone. Its own id would need a code change made only for the rollback. The mods-mismatch move helps
      any deploy that changes only mods.
    - Not covered: a stale tab in a private lobby. Its match shows the existing "game setup differs" message, and opening
      playwotm.com again loads R.

Steps (coord commands, from a wotlane-coord checkout; the site VM is `wotlane-small`, the copy VM `wotlane-server`):
1. Build from C: `sh tools/build_web.sh --big` and `sh tools/build_runtime_linux.sh --ram 128`. Build the rollback from R, ready before
   it is needed: `sh tools/build_web.sh` (no `--big`: today's pages) and `sh tools/build_runtime_linux.sh` (the 64 MB copy). C's
   `runtime/build_linux128/ps2xRuntime/wotm.buildid`, R's `runtime/build_linux/ps2xRuntime/wotm.buildid` and both dists' `version.json`
   "sim" must be one id.
   Run steps 2 and 3 back to back: when C's sim differs from the live pin, the server refuses the new copy until the pages move the pin.
2. The copy VM: `WOTLANE_COPY_RAM=128 WOTLANE_SIM=<checkout of C> WOTLANE_WORLD_BUILD=<sim> WOTLANE_COPY_SERVER=10.142.0.11 sh
   scripts/deploy_copy_vm.sh C`. It ends with "the copy host runs on wotlane-server with the 128 MB game".
3. The pages: `WOTLANE_VM=wotlane-small sh scripts/deploy_web.sh <dist>`. `check_dist_wasm.sh` checks `big/wotm.wasm` against
   `version.json`, `big/wotm.wasm.br` is made, and the world's pin moves to the dist's sim.
4. The world: `WOTLANE_VM=wotlane-small WOTLANE_BIGMAP_STAGES=<the city's stock number> sh scripts/deploy_server.sh C`. The world line it
   prints carries `--bigmap-stages <n>`.
5. Optional, for the CPU check: `WOTLANE_VM=wotlane-server sh scripts/install_vm_health.sh` (vm health samples on the copy VM too).

Checks, while the world is on the big-map city:
- **A 64 MB client is refused.** While the world is on the big-map city (the probe takes a real seat, and waits for a match when the
  city is not up): `timeout 30 python tools/net_lobby.py --server 35.185.58.174:7777 --code WRLD --name S1 --monster 4 --build <sim>`
  (no `--ram`) prints `lobby: bigmap-ram ...` and exits 1. A page of a phone (or a computer reporting under 4 GB) shows "The world is on a big map
  that this game can't load yet".
- **A 128 MB page plays it.**
  - A desktop browser on `https://playwotm.com/?world=1&thin=1` logs `[web] big-map stage: the 128 MB build (big/)` and `[bigmap] on`.
  - Its `[thin] frame N: 300 frames drawn in ... (X a second), Y kbit/s on the wire` lines give the seat rate (25 or more) and that
    client's downstream.
  - The same page without `?thin=1` joins stream-first and then runs the full fight on the device; that is the case to decide.
- **The copy's CPU.** On the copy VM, the copy's log in `/var/log/wotlane-copy/sim` has `[headless] fight frame N: ... ms of process
  CPU per frame` every 600 frames. A frame budget is 33.3 ms at 30 Hz: about 19 ms with 8 seats and 27 ms with 16 are the offline
  figures above. `journalctl -u wotlane-vm-health` gives load and steal every 5 minutes.
- **Egress per thin player.**
  - The site VM sends the streams.
  - Read the transmit bytes of its interface in `/proc/net/dev` on `wotlane-small` twice, 60 s apart, with a known number of thin
    clients on the big map.
  - Divide by the clients and the time, and compare with the pages' own kbit/s (5 to 7 Mbit/s median and peaks near 10 in the local
    runs).
  - It is an upper bound. The counters also carry every page, disc and wasm download through Cloudflare: one 44 MB `big/wotm.wasm`
    miss in a 60 s window is about 6 Mbit/s, the size of a thin stream. Take it while no page is loading.
- **The move off the big map.** When the last 128 MB fighter leaves, the server logs `no fighter left can play the big map on stage
  <n>: the world rotates now`, and the world moves to the next city (journalctl -u wotlane-server on `wotlane-small`).

Rollback to today's 64 MB world, from R's builds of step 1, in this order:
1. R's pages: `WOTLANE_VM=wotlane-small sh scripts/deploy_web.sh <R's dist>`. The pin stays (one simulation id). The pages no longer
   enable the mod and have no 128 MB build, so they say no `ram=` and the server keeps them off the big map.
2. Right after step 1, R's copy: `WOTLANE_SIM=<checkout of R> WOTLANE_WORLD_BUILD=<sim> WOTLANE_COPY_SERVER=10.142.0.11 sh
   scripts/deploy_copy_vm.sh R`, with WOTLANE_COPY_RAM unset (64). Between steps 1 and 2 the pages' mods digest differs from the
   copy's, so world joins fail; run the two back to back.
   - After it, nothing playing has the mod. The flag still lists the city, so the server refuses it to every game and the world moves
     off it ("is a big map nobody here can play"). No world fight runs there.
3. The flag: `WOTLANE_VM=wotlane-small WOTLANE_BIGMAP_STAGES=off sh scripts/deploy_server.sh C`. The city is an ordinary one again, and
   today's world is back. It needs no server binary change (R's code is C's). Rolling the server binary back is a separate decision;
   whoever takes it rolls back the pages and the pin too.

A one-step rollback (the flag alone) would need the game to arm the gate from the server's MATCH (`bigmap=1`, which follows the flag)
instead of from the patch, so a game built from C plays the city as an ordinary one once the flag is off. That is a game change,
not in this trial.
