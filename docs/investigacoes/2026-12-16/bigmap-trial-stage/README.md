# A big-map city for the prod trial, from the disc's own assets (2026-12-16)

The big-map trial (`docs/investigacoes/2026-12-16/supermap-phase2-arena/README.md`, "The prod trial: runbook") needs a city whose level
patch says `"bigMap": true`. The full Maua patch is upstream's work and stays a local stress corpus; asking Yan to use it is
`maua-permission-draft.md` (Lane sends it, if he wants to). This note covers what can ship using the disc's own assets.

## Options

A level patch ships handles and coordinates (`mods/<mod>/levels/<STAGE>.json`), no game data, so every option below is legal to commit.

| Option | What it is | Our lines | What it proves |
|---|---|---|---|
| 0. Stock CENTRAL as a big map | `"bigMap": true` and no edits | about 30 (the patch, a tool fix, tests) | the whole 128 MB path: the moved tables, the 128 MB copy and pages, the thin clients' level check, admission, the move off the big map |
| 1. A dense CENTRAL | copies of the stage's own breakable buildings on free ground, past 1024 Interactives or the 4 MB arena | about 300 (a generator using `tools/lvl.py`'s collision and path cuts, tests) | the same, plus a city that really needs 128 MB |
| 2. A bigger CENTRAL | more ground and streets past the stock area | 800 to 1500 | a bigger playable map |
| 3. The full Maua patch | upstream's stage, as is | none | everything, on the stage that found the shadow packet bug (#512) |

- Option 2 is large because the ground, the streets and the scenery blocks have no handle, so `copies` cannot extend them. It would
  need props built from stock meshes (`tools/lvlorig.py` builds the stage's buildings as props, not its ground), next to the level
  editor. Jake stepped back from the in-game editors on #10 (2026-12-07); the level patch loader is this line of work.
- Option 3 waits for Yan.

## Built: option 0

- `mods/_bigmap_trial/levels/CENTRAL.json`: `"bigMap": true` with no edits. The folder starts with `_`, so the game, the pages and
  `tools/bigmap_stages.py` all treat it as disabled. A 64 MB game refuses a match on a big-map stage, so enabling it by default would
  shut 64 MB players out of CENTRAL. A trial build enables it by renaming the folder to `bigmap_trial` in commit C.
- `tools/bigmap_stages.py` skipped no folder. It now skips disabled mods (`_`, `.`) as the game does. Before, it would have listed a
  disabled big-map patch for the server's `--bigmap-stages`, which then refuses 64 MB players for a stage nobody plays as a big map.
- `tools/bigmap_thin_check.sh` asked for the patch's Interactives line, which a patch with no entries does not print. It now takes the
  gate's own line (`[bigmap] on: 2048 Interactives`).

Checked with the folder enabled (copied as `bigmap_trial`), on this Mac:
- `sh tools/bigmap_thin_check.sh` (the 128 MB copy and a native 128 MB thin player): 0 failed. The 64 MB client was refused with the
  big-map reason, both games logged `[bigmap] on: 2048 Interactives` and `[levels] CENTRAL <- bigmap_trial ...: nothing changed`, and
  the thin player drew at 30.0 fps.
- `node tools/browser_mp_test/bigmap_thin_page.mjs --browser chromium`: 0 failed. The page loaded `big/wotm.js`, armed the gate,
  matched the copy's level and drew 29.5 to 30 fps.

## Built: option 1, a dense CENTRAL

`mods/_bigmap_dense/levels/CENTRAL.json` (disabled, like `_bigmap_trial`; a trial enables one of the two) comes from
`python tools/bigmap_dense.py --out mods/_bigmap_dense/levels/CENTRAL.json` on the user's disc.
- Contents: 702 copies of CENTRAL's own objects, each at least 61 units from a respawn point (`PTS/CENTRAL.SPT`, what the stage's own cars keep):
  - 20 ground buildings;
  - 40 driving cars along the traffic net (`PTS/CENTRAL.FOP`);
  - 642 parked cars, off the lanes.
- It reaches 1050 Interactives: more than a 64 MB game's 1024, within the big map's 2048. The measurements below are of its first version (732 copies, 1080 Interactives, before the respawn gap).
- It holds handles and coordinates only, and `lvl.py` applies it with collision ok.

Building copies alone cannot pass 1024 on CENTRAL:
- The free ground inside its walls takes about 150 copies of its small buildings (one slot each).
- The 5-slot buildings are 300 to 700 units across and find no room.
- The copies share their meshes, so the arena barely grows (0.1 MB).
- Cars (one slot each, no static collision) fill the rest. Free spots are tested against each collision path's convex hull, not
  its box, which would close the streets beside every rotated building.

The number of driving cars is a parameter (`--driving`, default 40, at most 100). A limit found here set it:
- With 16 monsters, 45 or more extra driving cars crashed the fight at its start. That is 80 traffic cars with the stage's own 35.
  The game called a null pointer from `AiActionGroup::update` (0x1034D0), and the EE's main thread stopped. 44 ran; with 8 monsters,
  100 extra (135 in all) ran.
- The cause: a fight's setup allocates from the global memory stack (`MemoryStack::global`, which `g_mem` points at, a 512 KB pool at
  0x800E90..0x880E90) for its monsters and traffic cars, 0x100 bytes more per driving car, and nothing checks the pool's end. RAM
  dumps of frame 0 (`WOTM_STATEDUMP`) put `low` at 0x880E60 with 44 extra cars (48 bytes left) and at 0x880F60 with 45 (0xD0 past
  the end, over the data that follows). The other crash seen, an indirect call from 0x102DDC, had its object register at 0x880F10,
  just past the pool.
- The fix (`native/wotm_bigmap.hpp` `memStackPool`, `wotm_bigmap.inc` `memClearTapped`):
  - while the big-map gate is armed or on, `MemoryStack::clear` of the global stack (before each fight's database load) gives it
    1 MB at 0x6D00000, under the big arena (the spilled files stop under it);
  - the rollback snapshot keeps that pool, and the disc-read guard lets reads into it through (buffers the game takes from it);
  - stock fights keep the retail pool, and the stock 8- and 16-monster fights are identical to before on the 64 and 128 MB builds
    (`tools/fight_ab.sh`: every frame and the whole RAM at frame 1200).
- With the fix, 45 and 100 extra cars run at 16 monsters (about 16 ms of CPU per fight frame). At 100 the pool holds about 526 KB,
  498 KB free. Rollback's synctest there: 1200 checks, no mismatch.
- The cap of 100 is what was run, about half the pool's room. It is also more than CENTRAL's traffic net takes (94 at
  `--drive-gap 50`).

Copy CPU, offline and headless (`tools/headless_cost.sh`, the 128 MB `build_server`, every seat under the AI, 30 Hz; process CPU per
fight frame, median):

| CENTRAL | 8 monsters | 16 monsters (4 players, 12 AIs) |
|---|---|---|
| plain big map (`_bigmap_trial`) | 7.5 ms (23% of a core) | 13.1 ms (39%) |
| dense, 0 driving | 10.4 ms (31%) | 16.1 ms (48%) |
| dense, 40 driving (the default) | | 16.1 ms (15.3 to 16.7) |
| dense, 50 driving | 11.1 ms (33%) | crashes at the start |
| dense, 100 driving | 12.0 ms (36%) | crashes at the start |

A world (`tools/browser_mp_test/bigmap_world.mjs --seats 8|16 --c1 chrome`: the 128 MB copy, a native 128 MB thin player, Chrome and
Firefox 128 MB thin pages; bots in the other seats), 60 s measured:

| World | Seat fps (C1, F1, N1) | Wire per thin player, median (C1, F1, N1) | Copy CPU per fight frame |
|---|---|---|---|
| plain, 8 seats | 30, 30, 30 | 4.9, 4.7, 4.1 Mbit/s | 15.7 ms (45% of a core) |
| plain, 16 seats | 30, 30, 30 | 11.3, 10.6, 9.5 Mbit/s | 24.9 ms (76%) |
| dense 40 driving, 8 seats | 30, 30, 30 | 7.0, 6.9, 5.6 Mbit/s | 20.8 ms (59%) |
| dense 40 driving, 16 seats | 30, 30, 30 | 10.0, 9.6, 9.8 Mbit/s | 28.5 ms (86%, peaks 98%) |
| dense 100 driving, 8 seats | 30, 29.8, 30 | 8.0, 8.1, 6.6 Mbit/s | 22.7 ms (69%) |
| dense 100 driving, 16 seats | none: the copy crashed at the fight's start | | |

The world's copy costs more than the offline run: it also records the thin stream and referees. The Mac was loaded by other jobs
(load average 9 to 13). The dense city at 16 seats leaves the copy about 5 ms of a 33 ms frame. Rollback's synctest on the dense
city with 100 driving and 8 monsters: 1500 checks, no mismatch; with the default 40 driving and 16 monsters: 1200 checks, no mismatch.
