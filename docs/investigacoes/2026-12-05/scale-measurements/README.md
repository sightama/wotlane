# Scale measurements: frame cost past 8 monsters, and the Scene snapshot's bytes per frame (2026-12-05)

The two measurements of the architecture report's section E step 2 (PR #302, `docs/investigacoes/2026-12-05/architecture/README.md`):
(a) what a fight with more monsters really costs per frame, natively and in Playwright's bundled Chromium and Firefox, and what stops
the engine short of 16; (b) how many bytes a frame of the `Scene` snapshot is, raw and compressed against the previous frame, to size
server-authoritative streaming (D5). Lane wants more than 16 monsters eventually, so both end with an estimate for 16 and 30.

Base: `wip/browser` at c40c7cc8. The simulation is unchanged: the measurement build's code changes are in `measure.patch` (this
folder) and are not merged.

## Results

1. **The engine runs 12 monsters as it is** (stage plus 12 monster files fill `fileStatus`). 13 and 16 freeze while the level loads.
2. **Simulated frame at 12 monsters, 30 Hz step, this Mac under load:** Chromium 11.8 ms, Firefox 19.3 ms, native 13.0 ms (wall
   clock). From 8 to 12 monsters each extra monster costs Chromium 0.76 ms, Firefox 1.0 ms, native 0.95 ms. Per monster it is
   cheaper from 2 to 8 (Chromium 0.60, native 0.65), so the cost grows faster than straight-line.
3. **Estimate for 16 and 30 monsters (30 Hz step, this Mac):** 16 costs about 15 ms in Chromium and 23 ms in Firefox. 30 costs
   25 to 32 ms in Chromium and about 38 ms in Firefox. A 30 Hz frame has 33.3 ms for simulation, drawing and any rollback redo.
   Players' Windows PCs run Firefox 3 to 4.5 times slower (`docs/investigacoes/2026-12-01/sim-speed/README.md`). There, 16
   monsters would need 70 to 105 ms per frame.
4. **Scene stream per client.** The best simple scheme is zstd with the previous frame as dictionary. 1 vs 1 at 60 Hz is
   11.2 KB per frame, 5.4 Mbit/s mean, p95 32 KB. 8 monsters at 30 Hz is 23.5 KB, 5.7 Mbit/s. 12 monsters at 30 Hz is 35.8 KB,
   8.6 Mbit/s. Raw is 72, 100 and 134 KB per frame.
5. **Estimate for 16 and 30 monsters at 30 Hz (no quantization, no area of interest).** 16 monsters is about 48 KB per frame, or
   11.5 Mbit/s for each client. 30 monsters is about 91 KB per frame, or 22 Mbit/s for each client. With 30 clients that is about
   650 Mbit/s of server egress, about 290 GB an hour.

## (a) Frame cost

### Method

`tools/scale_measure.sh` (in `tools/`) runs rollback's synctest on AI-only direct fights on Central (`WOTM_MATCH`, `WOTM_AIVSAI=1`,
`WOTM_SEED=7`, 2 frames back). In synctest every fight frame is redone twice from a snapshot. A redone frame is pure simulation, with
no drawing and no waiting, so its cost line (`resimulated frame`, averaged over 300-frame windows, first window dropped by
`tools/synctest_cost.py`) is the simulated frame's cost. It is the same figure `docs/investigacoes/2026-12-01/sim-speed/README.md`
uses.
- Engines: native (hidden window, `WOTM_BACKGROUND=2`, muted), Playwright's bundled Chromium and Firefox (headless, muted), each from
  the same commit's builds.
- Configs: 1 vs 1 at 60 Hz (step 1), and 1 vs 1, 8 and 12 monsters at the 30 Hz step that online fights with 3 or more players use.
  Monster lists are the first N of `3,1,2,4,5,7,8,9,10,11,3,1`.
- Interleaving: 2 rounds; in each round every engine runs every config once, in an order rotated per round, each engine round one
  `heavy-run` job (gtimeout inside the job). Runs are 150 s.
- Every run: 0 synctest mismatches.
- Timing is wall clock. The machine was shared with other workers during the runs (load average 10 to 35), so the absolute numbers
  sit above sim-speed's quieter ones. Native was hit hardest: its 1 vs 1 at 60 Hz is 4.7 ms here, against 2.3 ms by thread CPU in
  sim-speed. Compare counts within one engine. Do not compare native with the browsers.

### Simulated (redone) frame, ms, mean of the two rounds

| | 1 vs 1, 60 Hz | 1 vs 1, 30 Hz step | 8 monsters, 30 Hz | 12 monsters, 30 Hz | ms per monster 2 to 8 | ms per monster 8 to 12 |
|---|---|---|---|---|---|---|
| Chromium | 4.24 (4.18, 4.29) | 5.19 (5.10, 5.28) | 8.77 (8.62, 8.91) | 11.80 (11.64, 11.96) | 0.60 | 0.76 |
| Firefox | 6.97 (6.88, 7.06) | 9.23 (8.19, 10.26) | 15.29 (15.54, 15.03) | 19.32 (20.78, 17.86) | 1.01 | 1.01 |
| native (loaded) | 4.70 (3.98, 5.42) | 5.30 (4.45, 6.15) | 9.22 (7.66, 10.78) | 13.02 (11.44, 14.59) | 0.65 | 0.95 |

The played frame (`present frame`: simulation plus snapshot capture, still no drawing) is 0.3 to 0.6 ms above the redone frame in
every cell. Logs: `<runtime>/scale/timing/` (not in the repo); per-run tables in its `summary.txt`.

### 16 and 30 monsters (estimate)

Two models on the 30 Hz series, both unmeasured past 12:
- Low: straight line from the 8 to 12 slope.
- High: the parabola through 2, 8 and 12, which follows the pair checks that grow with n squared (`EnemyInfo` rebuilds a 16 x 15 pair
  table every frame).

| ms per simulated frame, 30 Hz step | 16 monsters | 30 monsters |
|---|---|---|
| Chromium | 14.8 to 15.4 | 25.4 to 31.8 |
| Firefox (the two models agree: the per-monster cost stayed flat) | 23.4 | 37.5 |
| native (loaded) | 16.8 to 17.8 | 30.1 to 41.9 |

The budget at 30 Hz is 33.3 ms per frame, which also has to cover drawing (on another thread, but on the same device), the snapshot
copy and any rollback redo (a 2-frame window triples the simulation). On this M1 Max, 16 monsters fit in Chromium and Firefox with
no rollback. 30 do not fit in Firefox even without drawing. On players' Windows PCs (Firefox 3 to 4.5 times slower, from sim-speed's
live sample), 16 monsters are 70 to 105 ms per frame, so lockstep at 16 is limited to fast devices.

### What the engine needs to run 16

Probe runs (`measure.patch`: `WOTM_MATCH` takes up to 15 AIs), synctest 75 to 100 s each, Central:

| Monsters | Result |
|---|---|
| 12 | Loads and fights: `13 files, monsters and textures end at 0x2F90E00 (15.6 MB above 32 MB, 12.4 MB to the map reserve 0x3BFF000)`, `467 of 1000 texIds`. 0 synctest mismatches |
| 13 | Freezes at `g_frame` 1, while the level loads: EE `pc=0x002000`, `ra` in `PointToolKit::loadPoints` |
| 16 | Freezes the same way: `pc=0x000000`, `ra` in `PointToolKit::loadPoints` |

What blocks more than 12, in the order a 16-monster fight hits it:
1. **`fileStatus` has 14 slots** (`FILE_MAX_SLOTS`, `src/common/file.cpp:4`): the stage plus 12 monster files plus the end mark.
   The 13th file's `fileAddNgpFile` writes `ngpAddr[14]`, which is the `ngpLoaded` counter itself (offset 0x74), and the load runs
   on with corrupted file addresses. That matches the jump to address 0 inside `loadPoints`. This cause is read from the layout,
   not traced in a dump. Fix: a native `fileStatus` with 32 slots behind the accessors in `src/common/file.cpp`
   (`getNgpAddr`, `fileAddNgpFile`, `getIdxOfName` and the others, all small and already decompiled). Check that nothing outside
   `file.cpp` reads the table directly.
2. **AI costumes past the 10th AI.** `m_costume` holds 12 entries (players 0 to 1, AIs 2 to 11). `m_costume[12]` is `m_mode`
   (Shell +0x2C10). In the 12-monster run the 11th AI got no costume slot (`[scale] AI 10: no m_costume slot`) and loaded with
   whatever `m_mode` holds (2). It ran, but the costume was not the one asked for. Fix: give AIs 11 and up their costumes from a
   native table, through a hook where the Shell reads them (the 16-monster feasibility study, step 3).
3. **The caps above the engine:** `kMatchMaxAIs` 7 (`native/runtime/wotm_overrides.cpp`), the menu's 8 monsters
   (`native/wotm_menucpus.h`), and online `kMaxPlayers` 8 (`native/net/wotm_net_proto.hpp`).
4. **Memory and tables are not the blocker at 16.** These are estimates from the 12-monster load, unmeasured past 12:
   - RAM: each monster adds about 1.3 MB above 32 MB, so 16 ends near 21 MB above 32 MB, with about 7 MB left to the map reserve.
   - `texIds`: about 14 per monster, so 16 need about 525 of 1,000.
   - Tables: `TheGame::m_slots` and `EnemyInfo` are sized for 16.

What else 30 needs: everything sized 16 (`TheGame::m_slots` with the `Monster`s inline, `EnemyInfo::s_info[16][15]`, `m_monsters`'
room), and RAM. 30 monsters need about 39 MB above 32 MB, and only 28 MB exist below the map reserve, so the runtime RAM must
grow past 64 MiB. That is the architecture report's D8.

Seen in passing, not investigated: the 12-monster runs log `[match] round N ended` a few times with the same health values (4 in the
120 s scene run).

## (b) Scene snapshot bytes

### Method

`measure.patch` adds `native/wotm_scenebytes.hpp` and one call where `wotm_live.inc` publishes the frame's snapshot (`wotmCaptureFrame`).
With `WOTM_SCENEBYTES=<file>` each published snapshot is appended as one flat record of what the drawing reads:
- Draw items, with their full matrices and draw state. The palette pointer is left out.
- Each skinned item's 32-matrix palette, once per block.
- Debris sprites, and each particle system with its live particles' positions and ages.
- Lens flares, shadow casters, HUD polygons, fades, anchors, lights, fog, camera.
- Split-screen and chase views, nested.

Everything is full-precision floats, as the snapshot holds them. `tools/scene_bytes.py` (tests in `tools/test_scene_bytes.py`) reads
the file and reports, per frame:
- `raw`: the record.
- `zstd`: the frame compressed alone. This is the cost of a keyframe.
- `zstd_xor`: each section XORed with the previous frame's section of the same kind, then compressed. This is a simple delta.
- `zstd_prev`: the frame compressed with the previous frame as a raw dictionary. This also catches items that moved within the list.
- `brotli`: brotli quality 5 on the frame alone.

zlib columns are printed too. zlib's 32 KB dictionary window is too small for the previous frame, so its `_prev` column is no better
than zlib alone.

Recorded natively, AI-only, Central, `WOTM_SEED=7`, 120 s each: 1 vs 1 at 60 Hz, 8 and 12 monsters at the 30 Hz step. The first 60
records are dropped. The direct match skips the intro, so every record is a fight frame.

### Bytes per frame

| | 1 vs 1, 60 Hz (7,011 frames) | 8 monsters, 30 Hz (3,479) | 12 monsters, 30 Hz (3,481) |
|---|---|---|---|
| raw, mean / p95 | 71,547 / 176,867 | 99,519 / 230,911 | 133,619 / 226,483 |
| zstd alone (keyframe) | 23,497 | 38,113 | 54,118 |
| brotli alone | 21,672 | 35,178 | 50,180 |
| XOR delta + zstd | 17,936 | 34,855 | 52,606 |
| zstd, previous frame as dictionary: mean / p95 / max | 11,155 / 32,201 / 47,759 | 23,549 / 48,307 / 62,953 | 35,786 / 59,003 / 85,042 |
| that, in Mbit/s (mean) | 5.4 | 5.7 | 8.6 |

The simple XOR delta gains little over compressing the frame alone (8 and 12 monsters: 3 to 9%). The order of items and sprites
shifts between frames, and XOR assumes they stay in place. Previous-frame dictionary compression halves the bytes.

Where the raw bytes go (mean per frame, 12 monsters):

| Section | Bytes |
|---|---|
| Draw items (293 per frame) | 37.5 KB |
| Debris sprites (434) | 32.5 KB |
| Palettes (12.4 blocks of 2 KB) | 25.5 KB |
| Particles (31 systems) | 23.3 KB |
| Photo-mode lights | 6.3 KB |
| Shadows | 4.0 KB |
| HUD and text | 2.9 KB |
| Everything else | under 1.5 KB |

At 1 vs 1 the items are 28.7 KB, the sprites 18.4 KB and the particles 14.6 KB. The photo-mode lights are only read by photo mode,
so a stream would leave them out.

### 16 and 30 monsters (estimate)

The previous-frame-dictionary bytes grow about 3.1 KB per monster from 8 to 12 at 30 Hz. Straight line, unmeasured past 12:

| per client, 30 Hz | 16 monsters | 30 monsters |
|---|---|---|
| bytes per frame | about 48 KB | about 91 KB |
| Mbit/s | about 11.5 | about 22 |
| server egress, one fight, every client a player | 16 clients: about 185 Mbit/s, 83 GB an hour | 30 clients: about 650 Mbit/s, 290 GB an hour |

At the architecture report's $0.10 per GB figure (`GW` 3.9, to be checked), that is about $8 an hour for a 16-player fight and $29 an
hour for a 30-player fight.

These are upper bounds for sending the snapshot as it is. Three cuts are unmeasured:
- Quantization. A matrix as position plus a 16-bit quaternion and scale is about 14 bytes instead of 64; items and palettes are
  about half of the raw record.
- Particles and debris simulated on the client from spawn events, instead of streamed.
- Area of interest: each client gets full rate only for what is near its camera.

Without these cuts, 30 monsters at 22 Mbit/s per client do not fit the connections of many players.

## Scripts and how to run them again

- Apply the measurement patch to a scratch worktree, never to a branch that merges:
  `git apply docs/investigacoes/2026-12-05/scale-measurements/measure.patch`. It raises `kMatchMaxAIs` to 15, skips the costume
  write past `m_costume[11]`, and adds the scene record.
- Then: `sh tools/build_runtime.sh`, `sh tools/build_web.sh`.
- Frame cost: `sh tools/scale_measure.sh --rounds 2` (defaults: configs `2@1,2@2,8@2,12@2`, engines native, chromium and firefox,
  150 s runs). `--first-round N` resumes a cut-off run into the same `--out`.
- Scene bytes: `sh tools/synctest.sh --match 3,1,2,4,5,7,8,9,1 --step 2 --seconds 120 WOTM_SYNCTEST=0 WOTM_SCENEBYTES=<file>`, then
  `python3 tools/scene_bytes.py <file> --hz 30 --skip 60`.
- The record files are about 3 to 4 MB per second of fight. They are disposable, and this run's were deleted after reading.
