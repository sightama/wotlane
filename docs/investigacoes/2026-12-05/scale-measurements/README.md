# Scale measurements: frame cost past 8 monsters, and the Scene snapshot's bytes per frame (2026-12-05)

The two measurements of the architecture report's section E step 2 (PR #302, `docs/investigacoes/2026-12-05/architecture/README.md`):
(a) what a fight with more monsters really costs per frame, natively and in Playwright's bundled Chromium and Firefox, and what stops
the engine short of 16; (b) how many bytes a frame of the `Scene` snapshot is, raw and compressed against the previous frame, to size
server-authoritative streaming (D5). Lane wants more than 16 monsters eventually, so both end with an estimate for 16 and 30.

A second round (section (c) and "13 monsters for real") then cuts the stream down step by step and pushes the engine past 12.

Base: `wip/browser` at c40c7cc8, then e54e87ec for the second round. The simulation is unchanged: the measurement build's code
changes are in `measure.patch` (this folder) and are not merged.

## Results

1. **The engine runs 12 monsters as it is** (stage plus 12 monster files fill `fileStatus`). 13 and 16 freeze while the level loads.
   Past `fileStatus` the walls are two more retail tables (section "16 monsters for real"):
   - `animMgrs[14]`: the 15th NGP file's animation manager overwrites the curve evaluators, so 14 monsters crash.
   - `EnemyInfo::s_info`, which is `[15][15]` (not the `[16][15]` the header says): the 16th row overwrites the pedestrian groups,
     so 16 monsters freeze.

   With fixes for all three (`measure.patch`, `WOTM_SCALE16=1`), **16 monsters load and fight**, with 0 synctest mismatches on
   native, Chromium and Firefox.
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
6. **The stream can be cut about 40 to 60 times** (section (c), measured on whole-scene records at 8, 12 and 13 monsters). Mbit/s
   per client at 30 Hz, area of interest 600 / 1500 units:

   | step | 8 | 12 | 13 | 16 (est) | 30 (est) |
   |---|---|---|---|---|---|
   | whole-scene snapshot | 6.4 | 9.6 | 8.8 | 11 | 19 |
   | area of interest | 3.7 | 5.6 | 5.5 | 6.9 | 12.5 |
   | quantized | 2.0 | 2.9 | 2.7 | 3.3 | 5.6 |
   | game state (modeled) | 0.28 | 0.29 | 0.25 | about 0.3 | 0.3 to 0.5 |
   | game state at 15 Hz | 0.12 | 0.14 | 0.11 | about 0.13 | 0.15 to 0.25 |

7. **What that costs a 30-player fight**, every client a player, at $0.10 per GB:
   - The snapshot as it is: 290 GB an hour, about $29 an hour.
   - Area of interest plus quantization: about 75 GB an hour, about $7.50.
   - Game-state messages: about 4 to 7 GB an hour, about $0.40 to $0.70.

   A 1 vs 1 at 60 Hz goes from 5.8 Mbit/s to 0.30 with game state, and to 0.13 sent at 30 Hz.
8. **Game state is the cut that matters, and it is the expensive one to build.** The client would have to run animation,
   particles, debris and the HUD itself from monster states and spawn events. Area of interest and quantization only work on the
   render scene; together they cut 3 to 4 times and leave several Mbit/s per client at 30 monsters.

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

What else 30 needs: everything sized 16 (`TheGame::m_slots` with the `Monster`s inline, `EnemyInfo::s_info[15][15]`, `m_monsters`'
room), and RAM. 30 monsters need about 39 MB above 32 MB, and only 28 MB exist below the map reserve, so the runtime RAM must
grow past 64 MiB. That is the architecture report's D8.

### 16 monsters for real: the two tables that stop the engine at 13 and 15

`measure.patch` adds `native/runtime/wotm_scale16.inc` (on with `WOTM_SCALE16=1`, a measurement build only, never merged).

**A 32-slot `fileStatus`.** In the translated game, only the 27 accessors in `file.cpp` use the table's addresses (a scan of every
constant address and `lui`/`addiu` pair in `recomp/retail`). So the hook takes over all 27 and runs them on a 32-slot copy in the last
page of the map creator's reserve. It mirrors slots 0 to 13 back into the retail struct, with counts capped at 13, for the native
layer's readers: texture lookup and the load-end log. Two consequences:
- Native drawing has no textures for monsters past the 12th.
- The `stage load: 13 files` log line undercounts past 12. The `[scale] after LoadMonstersDB` lines give the real table.

The 64 MB loader hook (`loadMonstersDBHigh`) writes the new table's next NGP slot.

**AI costumes.** AI i reads `m_costume[2 + i]`:
- Entry 12 is `m_mode`, which all four loaders read, so it is never written. The AI on it takes costume `m_mode`.
- Entries 13 to 16 are Shell +0x2C14 to +0x2C20: three unnamed words and `m_mono`. None of `LoadMonstersDB`, `LoadTexture`,
  `LoadResTexture` and `InitPlayers` reads them.
- So the match setup writes the asked costumes there, and they stay until `InitPlayers` returns; then the four words get their
  values back.
- With 3 or 4 players, `wotm_split4.inc` moves players 3 and 4 onto the AI path during the load. Under `WOTM_SCALE16` its cap
  goes from 10 to 14 entries, and it never writes entry 12.

**Why 14 crashed: `animMgrs` has 14 slots.**
- `animationSetGlobal` stores each loaded NGP file's animation manager in `animMgrs[slot]` (0x735690, `src/common/animation.cpp`,
  "one per loaded NGP file"). It has 14 entries: the stage and 13 monsters.
- Right behind it, at 0x7356C8, is `animEvalTable[6][3]`, the curve evaluators that `animCurveEvaluate` jumps through.
- The 15th NGP file's manager lands on `animEvalTable[0][0]`, and the next hermite curve jumps into that file's data. Log with
  `WOTM_SCALE16=2`, which logs without fixing:

```
[scale] animationSetGlobal: NGP slot 14's manager 0x2eadda0 goes to 0x07356c8 (animEvalTable word 0)
[guest-branch:missing-target] kind=IndirectCall op=JALR source=0x1f20ac target=0x2eadda0 ... a2=0x7356c8
```

- Only `animCurveEvaluate` and the static initializer use the table (scan of `recomp/retail`). The five other users of `animMgrs`
  loop to `getNgpFilesLoaded()`.
- So the fix keeps a copy of the 18 evaluator words, taken at the first `animationSetGlobal` while the table is still intact.
  `animCurveEvaluate` dispatches through the copy, and the table's 18 words become `animMgrs[14..31]`: room for 32 files.

**Why 16 froze: `EnemyInfo::s_info` is `[15][15]`, not `[16][15]`.**
- The pairwise enemy table (0x7CD570) has rows of 0x2D0 bytes (15 x 0x30: `getInfo` multiplies the slot by 0x2D0). The symbol is
  0x2A30 bytes, which is 15 rows.
- `include/game/enemy_info.h` declares `[16][15]`, and the 16-monster feasibility study copied that. Both are wrong.
- With 16 slots, `EnemyInfo::update` writes the 16th row over 0x7CFFA0 to 0x7D0270: `__ti9FinalBoss`, `PedGroup::s_allPedGroups`
  and the start of `PathNet::ped`.
- The pedestrian groups then hold floats. `PedGroup::squishGlobal` hands `findInRange` a group whose count is 0 (or garbage). Its
  binary search sets `hi = count - 1 = 0xFFFFFFFF`, `lo + hi` wraps, and the loop never ends. The watchdog showed `FROZE` at
  `g_frame` 105.
- Found with a write watch (below):

```
[watch] 0x07cffb0: 00814800 -> 4503f1ee, seen at the call to 0x1fe8c0 from pc 0x1fe8c0 (ra 0x1317cc); previous call 0x131250 ...
```

  0x131250 is `EnemyInfo::update`, and 0x1317CC is inside it.
- The fix: nine functions compute the table's base themselves (`EnemyInfo::update`, `init`, `getInfo`, the five
  `Monster::getClosestMonster*` and `Monster::getLookAtTarget`), so the table can't move. Instead, the 16th row lives in a guest side
  buffer, 0x2D0 bytes in the map reserve. Guest RAM is in every rollback snapshot, so synctest stays exact.
- The row is swapped into place only while one of those nine functions runs, with a depth count for nested calls. The data it
  covers goes back on return.
- If one of them returned somewhere else (an EE checkpoint unwind), the swap would not be safe. That is logged
  (`16th row swap unsafe`), and it never happened.

So without these fixes the engine's real ceiling is **13 monsters** (the stage plus 13 NGP files fill `animMgrs`). With
`animMgrs` fixed, it is **15** (the pairwise table).

**Write watch (`WOTM_WATCH=<hex address>,<bytes>`, in the patch).**
- The runtime has no store barrier (`ps2TraceGuestWrite` is a no-op).
- The watch compares the range at every guest call, through `dispatchGuestBranch`'s call-trace callback. That callback stays null
  when the variable is unset, so the watch costs nothing when off.
- It logs each changed word with the call being made and the call before it. The writer is the function running between the two.
- Armed after `InitPlayers`.

| Monsters (`WOTM_SCALE16=1`, Central, synctest 2 back) | Result |
|---|---|
| 12 (1 player, 11 AIs) | Runs, 0 mismatches |
| 13 (1 player, 12 AIs) | Runs, 0 mismatches in 6 timed runs (native, Chromium, Firefox) |
| 14 (2 players, 12 AIs) | Before the `animMgrs` fix: crash in `animCurveEvaluate`. After it: runs, 1,800 checks, 0 mismatches |
| 16 (4 players, 12 AIs) | Before the `s_info` fix: freezes at `g_frame` 105 in `PedGroup::findInRange`. After it: runs, 2,400 checks, 0 mismatches, 16 monsters in the round log, 6 rounds ended in 150 s. 0 mismatches in 6 more timed runs (native, Chromium, Firefox) |
| 1 player + 15 AIs | Not a layout the engine has: AIs live in `m_monsters[4..15]`, so the 13th AI writes `m_monsters[16]`. 16 is 4 players (here AI-controlled) and 12 AIs |

Frame cost at 16, 4 players (4 quadrant views, so every frame walks the scene 4 times), 2 interleaved rounds, 0 mismatches (`sh
tools/scale_measure.sh --configs 12@2,16@2 --env WOTM_SCALE16=1 --env WOTM_PLAYERS=4`):

| ms per simulated frame, 30 Hz, 4 players | 12 | 16 | per extra monster |
|---|---|---|---|
| Chromium | 17.55 (18.73, 16.37) | 19.69 (19.62, 19.76) | 0.54 |
| Firefox | 25.57 (25.36, 25.77) | 31.38 (31.36, 31.39) | 1.45 |
| native | 12.61 (14.07, 11.14) | 15.77 (18.38, 13.16) | 0.79 |

These are with 4 views. With 1 view, 12 monsters cost Chromium 10.7 ms and Firefox 16.4 ms in the same week (above). Firefox at
16 monsters and 4 views takes 31 ms of the 33 ms frame, on this M1 Max.

Frame cost at 13, 1 player (2 interleaved rounds, 0 mismatches, `sh tools/scale_measure.sh --configs 12@2,13@2 --env
WOTM_SCALE16=1`):

| ms per simulated frame, 30 Hz | 12 | 13 |
|---|---|---|
| Chromium | 10.72 (10.98, 10.46) | 11.02 (11.30, 10.73) |
| Firefox | 16.41 (16.34, 16.47) | 16.44 (15.46, 17.42) |
| native | 11.74 (15.57, 7.91) | 8.32 (8.06, 8.57) |

Native is noise: one 12-monster round sat in a load spike.

**What landing 16 in the game takes (not done here; it forks the simulation id):**
- The three fixes above as real hooks: `fileStatus`, `animMgrs`, and the `s_info` row.
- AI costumes with a real home instead of borrowed Shell words.
- Textures for monsters past the 12th in the native drawing (it reads the retail `fileStatus`).
- The caps: `kMatchMaxAIs`, the menu, `kMaxPlayers`.
- Correcting `include/game/enemy_info.h` to `[15][15]`. That is a header change, so it goes through `gate.sh`.

Past 16, `TheGame::m_slots` (16 `Monster`s inline) and `m_monsters[16]` are the next walls.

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

These are upper bounds for sending the snapshot as it is. Section (c) measures the cuts.

## (c) Cutting the stream

### Method

**Whole-scene records.** A server has no client camera to cull by, so the records for this section are taken with
`WOTM_SCENEBYTES_ALL=1`: view 0 is collected without the game view's culling, the whole scene (654 draw items per frame at
8 monsters against 238 culled). They also carry every monster's position (section 17). Records:
- AI-only, Central, `WOTM_SEED=7`, `WOTM_SCALE16=1`.
- 1 vs 1 at 60 Hz, 60 s.
- 8, 12 and 13 monsters at the 30 Hz step, 75 s each.

**The model.** `tools/scene_cut.py` (tests in `tools/test_scene_cut.py`) treats every monster as a client and builds each client's
message per frame. Each step adds to the one before. Every message is compressed with zstd using the client's previous message as
dictionary, the scheme that won in (b). The model takes one client view: split-screen and chase views in a record are other clients.
The steps, in the order asked:
1. **Area of interest.** Each draw item, sprite and particle system goes at full rate if it is within `near` units of the client's
   monster, every 4th frame if it is within `far` units (staggered per object), and not at all past that. A palette goes with its
   item. The HUD, camera, lights, shadows and every monster's position always go.
   - Two settings: 600 / 1500 and 400 / 1000.
   - Central is about 2,800 units across. The median distance between two monsters is 860 units, and 90% are under 1,640.
   - On a bigger stage the same radii cut more. Central is the worst case for area of interest, because everyone is near everyone.
2. **Quantization.** Transforms of draw items, palette bones, sprites, particles and monsters:
   - Position: 3 x 24 bits, steps of 1/16 unit.
   - Rotation: a smallest-three quaternion in 32 bits.
   - Scale: a byte for unit scale, else three halves.
   - A matrix that is not a rotation and scale (307 of 23,153 sampled) stays raw. The other fields stay as they are.
   - Error measured on the 12-monster record: position at most 0.031 units, rotation at most 0.19 degrees.
3. **Game state instead of the render scene.** This step is modeled; it is not a format the game has. Per client:
   - Every monster: transform, a 4-byte animation key and 4 bytes of state.
   - Every other object (`_cs`) that moved since that client's last message, inside the area of interest: one transform.
   - New particles and new debris pieces inside the area of interest: one spawn event each.
   - The camera, fog and lights block.

   The client would run animation, particles, debris and the HUD itself. The 4-byte animation key is a placeholder for state the
   record does not have. If the real animation state is 32 bytes per monster that change every frame, that adds about 60 kbit/s at
   8 monsters and 230 kbit/s at 30, which is why the estimate for 30 has a range.
4. **Lower rate.** Fights with 3 or more players already run at 30 Hz. The last row sends the game-state message every second
   frame (15 Hz), and the client would interpolate. For the 1 vs 1 at 60 Hz, the same row is the 60 to 30 Hz step.

Each run models 1,500 records (50 s) after the first 200 (the 1 vs 1: 900 after 600). 16 and 30 are least-squares lines through
8, 12 and 13. The 12 and 13 records have about the same fight density, so the slope is uncertain.

### Mbit/s per client

Area of interest 600 / 1500:

| step | 1 vs 1, 60 Hz | 8, 30 Hz | 12 | 13 | 16 (est) | 30 (est) |
|---|---|---|---|---|---|---|
| whole-scene snapshot | 5.76 | 6.42 | 9.55 | 8.77 | 11.0 | 18.9 |
| area of interest | 5.47 | 3.68 | 5.58 | 5.53 | 6.9 | 12.5 |
| quantized | 2.87 | 1.97 | 2.88 | 2.65 | 3.3 | 5.6 |
| game state (modeled) | 0.30 | 0.28 | 0.29 | 0.25 | about 0.3 | 0.3 to 0.5 |
| half rate (15 Hz; 1 vs 1: 30 Hz) | 0.13 | 0.12 | 0.14 | 0.11 | about 0.13 | 0.15 to 0.25 |

Area of interest 400 / 1000:

| step | 1 vs 1, 60 Hz | 8, 30 Hz | 12 | 13 | 16 (est) | 30 (est) |
|---|---|---|---|---|---|---|
| area of interest | 3.94 | 2.62 | 4.10 | 4.24 | 5.3 | 10.1 |
| quantized | 2.11 | 1.42 | 2.16 | 2.06 | 2.6 | 4.6 |
| game state (modeled) | 0.24 | 0.20 | 0.21 | 0.19 | about 0.2 | 0.2 to 0.4 |
| half rate | 0.10 | 0.08 | 0.09 | 0.08 | about 0.09 | 0.1 to 0.2 |

Bytes per message, p95 (600 / 1500, 12 monsters):

| step | bytes |
|---|---|
| snapshot | 62,678 |
| area of interest | 45,854 |
| quantized | 24,040 |
| game state | 4,669 |

The whole-scene snapshot at 8 monsters (6.4 Mbit/s) is above the culled one in (b) (5.7) because it holds the scene behind the
camera too.

What each step is worth:
- **Area of interest** halves the 8 to 13 monster streams on Central, and does almost nothing for a 1 vs 1 (both monsters are near
  each other).
- **Quantization** halves what is left.
- **Game state** is about 10 times smaller again. In the render scene every drawn node of every object goes every frame; in game
  state one transform per moving object goes, and the stage's static nodes not at all.
- **Half rate** halves the rest.

### What it costs at 30 monsters

| per 30-player fight, every client a player | egress | per hour at $0.10 per GB |
|---|---|---|
| snapshot as it is (from (b)) | about 650 Mbit/s, 290 GB an hour | about $29 |
| area of interest + quantization | about 170 Mbit/s, 75 GB an hour | about $7.50 |
| game state | 9 to 15 Mbit/s, 4 to 7 GB an hour | about $0.40 to $0.70 |
| game state at 15 Hz | 5 to 8 Mbit/s, 2 to 3.4 GB an hour | about $0.20 to $0.35 |

What game state needs that does not exist:
- The client runs the game's animation, particle, debris and HUD code from received states. Today that code runs only inside the
  full simulation.
- The animation state of a monster has to be pulled out of the game's structures, and its real size measured. The model's 4 bytes
  are a placeholder.

Area of interest and quantization need neither: they reshape the existing `Scene` snapshot on the server.

## Scripts and how to run them again

- Apply the measurement patch to a scratch worktree, never to a branch that merges:
  `git apply docs/investigacoes/2026-12-05/scale-measurements/measure.patch`. It does three things:
  - raises `kMatchMaxAIs` to 15;
  - adds the scene record, with `WOTM_SCENEBYTES_ALL` and the monster section;
  - adds `native/runtime/wotm_scale16.inc`: the 32-slot `fileStatus` and the lent AI costumes, on with `WOTM_SCALE16=1`.
- Then: `sh tools/build_runtime.sh`, `sh tools/build_web.sh`.
- Frame cost: `sh tools/scale_measure.sh --rounds 2` (defaults: configs `2@1,2@2,8@2,12@2`, engines native, chromium and firefox,
  150 s runs). `--first-round N` resumes a cut-off run into the same `--out`.
- Scene bytes: `sh tools/synctest.sh --match 3,1,2,4,5,7,8,9,1 --step 2 --seconds 120 WOTM_SYNCTEST=0 WOTM_SCENEBYTES=<file>`, then
  `python3 tools/scene_bytes.py <file> --hz 30 --skip 60`.
- 13 monsters: add `WOTM_SCALE16=1` to the game's environment (`synctest.sh ... WOTM_SCALE16=1`, `scale_measure.sh --env
  WOTM_SCALE16=1`). 16 monsters: also `WOTM_PLAYERS=4` (4 players under the AI plus 12 AIs), with the 16-monster list
  `3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7,1`. `WOTM_SCALE16=2` logs the `animMgrs` overflow without fixing it.
- Write watch: `WOTM_WATCH=<hex address>,<bytes>` (up to 256 bytes; armed after `InitPlayers`).
- Stream cuts: record with `WOTM_SCENEBYTES_ALL=1` as well, then
  `python3 tools/scene_cut.py <file> --hz 30 --skip 200 --frames 1500 --near 600 --far 1500` (`--frames` bounds the run time).
- The record files are about 3 to 4 MB per second of fight (5 to 8 with `WOTM_SCENEBYTES_ALL`). They are disposable, and this run's were deleted after reading.
