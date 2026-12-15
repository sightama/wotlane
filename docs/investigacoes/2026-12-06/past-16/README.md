# Past 16 monsters in one fight (D8): design spike

The architecture report (PR #302, D8) puts 17 to 30 monsters in one fight behind a rewrite of `TheGame`, server-only. This spike
measures what is sized for 16, which of the part-1 techniques (#325: tables moved to a side page, copies, hooks around the users)
extend past 16, the memory and CPU budget at 20, 24 and 30, and what a "thin only above 16" rule means for the clients. The numbers
come from the recompiled game (`recomp/retail`, read by `slotrefs.py` and `slotfields.py` in this folder), the game headers in
`include/game/` and the runs of D2 (part 1: #325, #329, #330; part 2: #343, #348, #352).

## 1. The answer in short

- **16 is a hard wall in `TheGame` itself.** Its 16 `Monster`s are inline (`m_slots[16]`, stride 0x11190, from +0xB80) and the 16
  pointers that every loop walks (`m_monsters`, +0x120380) are followed at once by live fields. A 17th to 20th pointer lands on
  `m_defaultHeight`, `m_gravity`, `m_gameMode` and `m_matchMode`; a 17th inline `Monster` lands on `m_monsters` and runs past the end of
  `TheGame` (0x2B35A0, size 0x122800). Neither can be moved aside the way part 1 moved `fileStatus` or the 16th `EnemyInfo` row: those
  had a few users each, these have about a hundred, and the guest code reaches them by raw offset with no remap point (every guest load
  and store is `rdram[addr & mask]`, inline).
- **So the smallest proof at 20 is most of D8 itself:** the functions that reach the slots, `EnemyInfo` widened, and `Ai::m_opponents`
  capped. Section 5 sizes it at about 4,000 to 8,000 lines.
- **Memory:** 20 monsters fit the 64 MB runtime; 24 and 30 do not without a larger runtime or a smaller map reserve.
- **CPU:** linear from the measured 8 and 16, about 17 ms a frame at 20, 21 ms at 24 and 27 ms at 30 on an M1 Max core (headless, the
  server's copy), under the 33 ms of a 30 Hz frame. Not measured on C4D.
- **"Thin only above 16" makes the clients simpler,** and it is required anyway: no client build has the slots past 16. But it needs
  thin players, which do not exist yet (only thin spectators do).

## 2. What is sized for 16

| Structure | Size today | Users (recompiled functions) | Past 16 |
|---|---|---|---|
| `TheGame::m_slots`: the `Monster`s, inline | 16 x 0x11190 at +0xB80 | 60 compute a slot by the stride (`lui 1` + `0x1190`) | Rewrite: a 17th slot lands on `m_monsters` and past `TheGame` |
| `TheGame::m_monsters` | 16 pointers at +0x120380 | 72 reach +0x1203xx from `this`; 21 the array itself, 15 `m_numMonsters`, 21 `m_numSlots` | Rewrite: pointers 17-20 land on 4 fields with 2, 1, 24 and 4 users |
| `TheGame::m_slotInteractive` | 16 words at +0x1203FC | 1 (`AddMonster`) | Moves with the rewrite |
| `EnemyInfo::s_info` | [16][15], rows of 0x2D0 | 9 (`update`, `init`, `getInfo`, the `getClosestMonster*` family, `getLookAtTarget`) | Rewrite: [20][19] changes the row stride every user computes; part 1's swapped side row serves one extra row only |
| `Ai::m_opponents` (inside each `Monster`, +0x4E0) | 16 pointers, null-terminated | the AI's target pick | 19 opponents and the null run onto `pad` (+0x44): cap the list at the 15 nearest (a hook, area of interest) |
| `Shell::m_costume` | 12 entries, plus 4 lent words (part 1) | match setup, `InitPlayers` | Needs 4 more words lent, or the readers given a side table |
| `fileStatus` (part 1's table) | 32 files a kind | 27 accessors, hooked | Extends: 20 monsters load 21 NGPs, 30 load 31 |
| `animMgrs` (part 1: 14 plus the evaluator words) | 32 managers | `animCurveEvaluate`, hooked | Extends to 31 NGPs; past that, another copy |
| `texInfo` | 1,000 texture ids | | Extends: 416 used at 8, 526 at 16, about 14 a monster: about 720 at 30 |
| `Interactives` | 1,024 slots | `addInteractive` (guarded) | Extends |
| Sound | 128 voices | | Extends: at most 54 used at 16 |
| HUD | the game's 4 players; seats 5 and up native (`emitChaseHud`) | | Extends (native) |

## 3. Which part-1 techniques extend

- **Extend as they are:** the 32-file `fileStatus` table, the evaluator copy behind `animMgrs`, `texInfo`, `Interactives`, sound, the
  native HUD and chase camera, the input path of seats 9 to 16 (a borrowed library port works for any seat number).
- **Extend with more of the same:** the lent costume words (4 more), the cap on `Ai::m_opponents` (a hook on whoever fills it, keeping
  the 15 nearest).
- **Need real rewrites:** `TheGame`'s slots and monster pointers, and `EnemyInfo`. Part 1's side row worked because one row was missing
  and its 9 users could be wrapped while they ran; four rows and four more columns change the stride inside those 9 functions.

## 4. Memory budget (64 MB runtime, monsters' files above 32 MB)

Measured: 9 files end 10.9 MB above 32 MB at 8 monsters, 17 files end 20.4 MB above at 16, so about 1.19 MB a monster. The room up to
the map reserve (0x3BFF000) is 28 MB, minus the big-fight page.

| Monsters | Files above 32 MB | Left before the map reserve |
|---|---|---|
| 16 | 20.4 MB | 7.6 MB (measured) |
| 20 | about 25.2 MB | about 2.8 MB |
| 24 | about 30 MB | about -2 MB: does not fit |
| 30 | about 37 MB | about -9 MB: does not fit |

Past about 22 the runtime's RAM grows (a PS2Recomp seam) or the map reserve moves; either grows the rollback snapshot and the state the
copy donates to joiners. The `Monster`s themselves (0x11190 each, 70 KB) are small next to their files.

## 5. CPU (the server's copy, headless)

Measured on an M1 Max (`docs/investigacoes/2026-12-06/headless-profile/README.md` and D2 part 2's `headless_cost.sh`): 5.1 ms a frame
at 8 monsters, 12.9 ms at 16 (4 players, 12 AIs), 11.9 ms at 16 humans (pad seats skip the AI's thinking); about 1 ms a monster. The
walk of the 4 views is 43% at 16. Straight-line from those:

| Monsters | ms a frame | Share of a core at 30 Hz |
|---|---|---|
| 20 | about 17 | about 51% |
| 24 | about 21 | about 63% |
| 30 | about 27 | about 81% |

A lower bound: `EnemyInfo::update` grows with the pairs (240 at 16, 552 at 24, 870 at 30) and is not separated in the profile. C4D is
not measured; the copy's Linux build (`tools/linux_copy.sh`) on one is the next number to take.

## 6. "Thin only above 16"

A fight past 16 runs only on the server's copy; every player in it is a thin client (tier 2) that sends inputs and draws the copy's
stream. That keeps the clients as they are: their builds never need the slots past 16, the 16-seat input path, rollback and drop-in stay
as tested, and a fight's size never forks what a client runs. It also means:

- **Thin players are a prerequisite.** Today only thin spectators exist (#333, #335). A thin player adds its inputs on the clock and a
  stream that follows its own monster (`docs/investigacoes/2026-12-06/thin-client/README.md` section 5). Without them nobody can take
  a seat in a fight past 16.
- **The copy draws for each followed seat:** one chase collection per distinct seat a thin player follows, up to 30 a frame, on top of
  section 5's simulation cost. Not measured.
- **No hash quorum:** with no tier-1 member, the copy is the only state; desync checks have nothing to compare (a second copy could).

## 7. What the 20-monster proof takes

1. `TheGame`'s slots and pointers in a native table: replace the about 105 functions that reach them (section 2) with decompiled C++
   that reads the table, keeping 16 and fewer on the retail layout so part 1's fights do not change.
2. `EnemyInfo` widened to [20][19]: its 9 users decompiled (`update` is 1,732 bytes of asm).
3. `Ai::m_opponents` capped at the 15 nearest, the costume words lent past 16, the files and texture ids above.
4. Proof: 20 monsters on native headless with `WOTM_SYNCTEST`, behind a flag, 0 mismatches.

Size: about 4,000 to 8,000 lines (the report's 5,000 to 10,000 included area of interest inside the simulation). Risk: a missed raw
offset corrupts memory silently, which `WOTM_WATCH` and the synctest find only when that path runs.

## 8. The method chosen: remap sites in the recompiled code (Lane, 2026-12-06)

The functions of section 2 are 23,311 MIPS instructions (`slotsizes.py`). Rewriting them by hand would have to reproduce the PS2's
float rules bit for bit in functions such as `Hud::update` (3.6 KB) and `StateZapAttack::update` (4.6 KB). Instead, the recompiled code
stays as it is, and only the instructions that turn a slot index into an address get a remap:

- **Value sites (slots):** the instruction that forms `this + i * 0x11190 + K` (a `Monster` pointer, or a field of one). Right after it,
  a value in slots 16 to 23 (`this + K + 16 * 0x11190` up to `+ 24 * 0x11190`) is rebased onto a native table of 8 more `Monster`s.
  Everything that follows (field accesses, the pointer stored into `m_monsters`, the calls it is passed to) uses the rebased pointer.
  Some loops step a slot pointer by the stride, up or down (`InitAfterDbLoad` walks from the last slot to the first), so the remap
  goes both ways: a step down from the table's first entry (the table minus one stride) lands back on slot 15.
- **Address sites (`m_monsters`, `m_slotInteractive`):** the load or store whose address is entry 16 to 23 of those arrays (`this +
  0x1203C0` and up, where the fields after them start) is rebased onto native arrays of 8 more entries.
- **The check is inline, its constants fixed at recompile time** (`TheGame` is at 0x2B35A0): `if (g_wotmSlotsPast16 && v - lo < span)
  v += delta`. The flag is set only for a fight past 16, so every other fight runs the original code to the bit, with no call. Without
  it a fight of exactly 16 could move a value: a loop over 16 slots ends on slot 16's address, and `m_monsters[16]` is a live field.
- **`EnemyInfo` (`s_info[16][15]`) and `Ai::m_opponents` (16 entries inside each `Monster`)** get hooks: the first widens to [24][23]
  behind its 9 users, the second keeps the 15 nearest.
- **Safety nets:** the dataflow scanner and its site list are in the repo, with a test that fails (where the translated game is present)
  when a listed site disappears or an unlisted access appears; runs at 20 and more guard the slot block with `WOTM_WATCH`; synctest at 8 and 16 stays byte-identical by
  state hash, and at 20 runs with 0 mismatches.

Steps (small PRs):

1. The scanner (`tools/d8_sites.py`), its site list (`config/d8_sites.csv`) and its tests.
2. The recompiler seam: a remap patch (value or address, `lo`, `span`, `delta`) in the runtime patch; setup merges the site list into
   the recompiler's configuration and regenerates the translated game when the list changes. Frame time at 8 and 16, headless and in a
   browser, before and after.
3. The native table at 24 (`Monster`s, `m_monsters`, `m_slotInteractive`), the `EnemyInfo` and `m_opponents` hooks, the 20-monster
   flag. The flag sets `g_wotmSlotsPast16` (nothing sets it yet, so every fight runs the original code), and must:
   - be set only in a runtime with the 128 MB RAM (in a 64 MB one the table's addresses fold onto the map creator's reserve), and
     refuse otherwise;
   - be set from the game's thread before the first slot is formed (`InitBeforeDbLoad`), and cleared only after the fight's teardown,
     so moved and unmoved addresses never mix;
   - come with the table in the rollback snapshot and the state hash (both cover 32 MB today);
   - come with a cap on the files spilled above the 64 MB layout, under the table and its one-slot window below it.
4. 20 monsters fighting on the 128 MB server copy, with a check that nothing past the table's 24 slots is written.

### The site list

The scan follows each function's control flow (branches, delay slots, likely branches, jump tables, calls) and stack spills, and joins
register values where paths meet. `python3 tools/d8_sites.py --summary` prints the counts and the functions that form an array offset or
the stride with no site. `tools/test_d8_sites.py` checks the dataflow on made-up snippets in CI and, where the translated game is present,
fails when the scan and `config/d8_sites.csv` differ.

Precision matters both ways. A missed site corrupts memory past 16. An extra value site can too: its window starts at `this + k + 16 *
0x11190`, inside `TheGame`'s own fields after the slots (`this + 0x112490` is one, passed to calls in `InitBeforeDbLoad`), so a pointer to
one of them going through a false site would be moved. An extra address site cannot fire: its address is a fixed entry below 16.

Checked by hand:

- S: `AddMonster`, `SetPlayerMonster` (a slot pointer stepped up, its stride register reloaded only on a path that returns),
  `InitAfterDbLoad` (stepped down from the last slot), `StateDeath::transitionInto` and `Shell::EvaluateOnePlayerChallengeStatus` (index
  times the stride plus `TheGame` from a global).
- M: `GetNumAIsAlive`, `AiScript3Mile::update`, `setReticles`, `vegasUpdate`, `Pickup::isTargetClear`, `doGroup`, `triggerAnimation`,
  `gameCheckForCloseCombat`, `pauseLevelOverlay` (`m_monsters[i]` or `m_monsters[4 + i]`), `SetAIMonster` (its index spilled to the
  stack and reloaded).
- I: `AddMonster`'s three `m_slotInteractive` stores.
- No site, by design: 22 functions read only `m_gameMode`, `m_matchMode`, `m_levelId`, `m_numMonsters` or `m_defaultHeight`; 5
  (`gameGetStartPoint`, `RigidPickup::takeHit` and `updateActive`, `Hud::updateTextBoxMessage`, `StateCannonHands::update`) read fixed
  entries (`m_monsters[0]`, `[1]`, `[4]`).
- Not scanned: what follows the 4 jumps through a register with no case list (`--summary` lists them). In `InitBeforeDbLoad` (0x136A70)
  that is the per-level setup calls, with no slot access; the other 3 are the C++ runtime's `__throw`, `__rethrow` and `__sjthrow`.

Loops with a fixed trip count are a separate gap that no remap closes: `InitBeforeDbLoad` clears `m_monsters` 4 entries and then 12
(down from entry 15), so entries 16 and up need native code in step 3. Step 3 starts with an inventory of the loops over the slots and the
two arrays whose bound is a constant rather than `m_numSlots` or `m_numMonsters`. The same inventory confirms the index of the small
table at `this + 0x1203E8` (5 words before `m_slotInteractive`; written by `gameInitCamera`, read by `Hud::initForReplay`,
`registerStaminaCredit` and `updateMessage`): a player or camera index keeps it below 5, while a slot index would already run into
`m_slotInteractive` at 16.

### The recompiler seam

The table sits at the top of the 128 MB server copy's RAM: 8 `Monster`s at 0x7F00000, then `m_monsters[16..23]` and
`m_slotInteractive[16..23]` (`kExtraSlots`, `kExtraMonsters`, `kExtraInteractives` in `native/wotm_bigfight.hpp`). Files spilled above
the 64 MB layout grow up from 0x4000000 toward it; step 3 stops them under it. `tools/fight_ab.sh` records an 8-monster and a
16-monster headless fight (state hash per frame, the whole runtime RAM at frame 1200, then frame cost) on one build and compares two
recordings.

Before and after the remaps: the same sources and recompiler, translated without `[[remap]]` (`recomp/retail_pre`, 100 files differ:
the functions with a site) and with them (M1 Max, 60 s runs, `heavy-run --exclusive`; costs are medians of 3 interleaved 45 s pairs,
which swing up to 10% each):

| | 8 monsters | 16 monsters |
|---|---|---|
| state, `build_dev` (64 MB) | identical for 4,277 frames; whole RAM identical | identical for 3,103 frames; whole RAM identical |
| state, `build_server` (128 MB) | identical for 4,363 frames; whole RAM identical | identical for 3,145 frames; whole RAM identical |
| headless CPU per frame, `build_dev` | 7.43 ms, then 7.40 | 13.56 ms, then 13.33 |
| headless CPU per frame, `build_server` | 7.38 ms, then 7.47 | 13.59 ms, then 13.35 |
| page work per frame, Firefox (`drawbench.mjs`, 3 rounds) | 1.89 ms, then 1.93 | 3.67 ms, then 3.64 |
| synctest after (`tools/synctest.sh`, 2 back, 90 s, headless) | 0 mismatches in 2,700 checks (`build_dev`), 3,600 (`build_server`) | 0 in 1,800 on each |

The remaps cost nothing measurable. A first build without `g_wotmSlotsPast16` measured the same in Chrome (4.31 then 4.29 ms at 8,
8.44 then 8.08 at 16).

### Step 3a inventory: constant-bound loops and `this + 0x1203E8`

Audited all 100 functions in `config/d8_sites.csv` (118 distinct site-containing loop headers across 75 functions; 25 functions have no site in a loop), the 27 remaining `reaching()` functions and all 38 `TheGame` methods in `recomp/retail`.

**Constant-bound loops over `m_slots`, `m_monsters` or `m_slotInteractive`:**

1. **Need native extension to slots 16 to 23 (2 functions, 4 loops):**
   - `ps2___7TheGame` (`TheGame::TheGame`, static constructor at startup): `0x1ABD38..0x1AC130` runs 16 times (`$s2 = 15` down to `0`), constructing `m_slots[0..15]` inline with the exact same 65 sub-object calls as standalone `ps2___7Monster` (`0x163078`). Because this runs once at process startup before `g_wotmSlotsPast16` is set, `kExtraSlots` (`m_slots[16..23]`) is never constructed unless native code calls `ps2___7Monster` on each extra slot.
   - `InitBeforeDbLoad__7TheGame`:
     - `0x136608..0x13661C`: runs 16 times (`$s1 = 15` down to `0`), calling `Monster::initBeforeDbLoad` (`0x165AC0`) on `m_slots[0..15]`. Native code must call `initBeforeDbLoad` on `m_slots[16..23]`.
     - `0x136648..0x13665C`: runs 4 times (`$s2 = 3` down to `0`), zeroing `m_monsters[0..3]` alongside `TokenManager::init` on `m_tokens[0..3]`.
     - `0x136678..0x13668C`: runs 12 times (`$v1 = 11` down to `0`, stepping `-4` from `+0x1203BC`), zeroing `m_monsters[15..4]`. Native code must zero `m_monsters[16..23]` at `kExtraMonsters` (and `m_slotInteractive[16..23]` at `kExtraInteractives` for clean state).
2. **Fixed subset loops that do not need extension (11 functions, 14 loops; all stay below 8):**
   - Player and 2-player minigame subsets (`m_monsters[0..3]` or `[0..1]`): `oldStyleRead__5resetPc` (`0x189378..0x1893B8`, `< 4`), `CrushLevel::initAfterDbLoad` (`0x12E008..0x12E024`, `< 2`), `CrushLevel::initSuddenDeath` (`0x12E348..0x12E37C`, `< 2`), `DodgeBallLevel::initAfterDbLoad` (`0x12EB98..0x12EBB4`, `< 2`).
   - Story-mode AI subsets (`m_monsters[4..]`): `vegasUpdate__Fv` (`0x1DDA10..0x1DDA50`, `< 2`); `canyon2BossIntro__Fv` (`0x1223C8..0x122404`, `< 3`), `canyon2Update__Fv` (`0x1215D8..0x1215FC`, `0x121670..0x121684`, `0x121B90..0x121BE0`, 3), `updateRespawn__Fv` (`0x121D90..0x121EA4`, `< 3`), `ufoUpdate__Fv` (`0x1D76C0..0x1D76EC`, `< 3`); `threeMileStackDestroyed__Fi` (`0x1D2F10..0x1D2F48`, `< 4`), `threeMileUpdateCountDown__Fv` (`0x1D2260..0x1D2284`, `0x1D2458..0x1D2494`, `< 4`), `threeMileUpdateRespawn__Fv` (`0x1D27F8..0x1D280C`, `0x1D2860..0x1D2AA4`, 4).
3. **All other loops over slots or arrays:**
   - Every remaining slot or `m_monsters` loop (95 loops across 63 functions, including `StateZapAttack::update` which caches `m_numSlots` on the stack at `0xB4($sp)`) is bounded dynamically by `m_numSlots` (`+0x1203D4`), `m_numMonsters` (`+0x1203D8`), `m_numAIs` (`+0x1203E0`), `Shell::m_numPlayers` (`+0x2BB4`) or `Shell::m_numAIs` (`+0x2BB8`). (The other 5 site-containing loop headers are outer loops over flames, level sound objects, cameras or `ActGroup` actions, plus one non-loop backward jump in `EvaluateOnePlayerChallengeStatus`.)
   - `m_slotInteractive` (`+0x1203FC`) has no loops anywhere; only `AddMonster` indexes it by `m_numSlots`.

**Small table at `this + 0x1203E8` (`m_viewSlot`, 5 words before `m_slotInteractive` at `+0x1203FC`):**

- **Confirmed: indexed by camera/player view (always 0..3, below 5), never by slot index.** No remap or move needed.
- **1 writer:** `TheGame::gameInitCamera(int view, int slot)` (`0x137E48`) stores `slot` at `this + 0x1203E8 + view * 4`. Its only callers are `SetPlayerMonster` (passes camera/HUD `view` when `>= 0`, at most 3) and `SetAIMonster` (passes literal `1` when `m_numMonsters < 2`, else literal `3`).
- **11 readers:** 5 `Hud` methods (`Hud::initForReplay`, `Hud::update`, `Hud::addHealthIndicators`, `Hud::registerStaminaCredit`, `Hud::updateMessage`) index by `Hud::m_view` (`*(int *)this`, 0..3 for `TheGame::m_huds[4]`); 5 fixed `[0]` readers (`Shell::EvaluateOnePlayerStoryStatus`, `AiPathTool::init`, `PowerUpTool::init`, `StartPointTool::init`, `PathTool::init`); and `Shell::EvaluateMultiPlayerBattleStatusNoAI` loops `0 .. shell->m_numPlayers - 1` (human split-view players, at most 4). Every user multiplies the loaded slot value by `0x11190` at an `S` site already in `config/d8_sites.csv`.

### Step 3b audit: per-monster tables outside `TheGame` (sized 16 or less)

Before `WOTM_PAST16=1` can form slot 17, every per-monster or per-seat table outside `TheGame` that is indexed by slot or monster number must either hold the requested slot count or clamp safely; the flag refuses to form slots that its active tables cannot hold.

| Table | Location and size | Indexed by | Step 3b vs step 4 |
|---|---|---|---|
| `EnemyInfo::s_info` | Guest RAM `0x7CD570`, retail `[15][15]` + part-1 `RowSwap` = 16 slots | Slot (`0..m_numSlots - 1`) | **Step 3b (PR 2):** widened to `[24][23]` in upper 128 MB RAM behind its 9 users |
| `Ai::m_opponents` | Inside each `Monster` (`+0x4E4`), 16 pointers null-terminated (15 opponents max = 16 monsters) | Opponent list fill (`Ai::updateOpponentList`) | **Step 3b (PR 2):** hooked to keep the 15 nearest opponents plus null |
| `fileStatus` | Guest RAM `0x445390`, retail 14; part-1 `FileTable` = 32 files (stage + 31 monsters) | File index (`0..31`) | **Covered (part 1);** **Step 3b (PR 3)** caps files spilled above 64 MB under `kExtraSlots` and its one-slot window below it |
| `animMgrs` | Guest RAM `0x735690`, retail 14 + 18 borrowed `animEvalTable` words = 32 managers | NGP file index (`0..31`) | **Covered (part 1)** (holds stage + 31 monsters) |
| `Shell::m_monsterSel` | Guest RAM `Shell + 0x2938`, header `[8]` + unused `pad2958` up to `m_levelNumAIs` (`+0x29E0`) = 42 words | Player `[0..3]`, AI `[4..]` | **Covered** (holds 4 players + up to 38 AIs) |
| `Shell::m_costume` | Guest RAM `Shell + 0x2BE0`, retail 12 + `m_mode` `[12]` + part-1 `CostumeLend` `[13..16]` = 17 entries (up to 15 AI-path loads: 16 monsters with 1 player, 17 with 2..4 players) | Player `[0..1]`, AI `[2 + ai]` | **Step 4 (PR 1):** `bf::Past16Costumes` (23 AI-path entries, play + split4 load layouts) behind `formatFilename1`, `sprintf` (`0x1AA010`), and `SetAIMonster`; guest writes never touch `m_mode` (`+0x2C10`), `+0x2C14..+0x2C20`, or `SoundManager` (`+0x2C30`) |
| `LevelPickups::s_highlightPickup` | Guest RAM `0x2AEC60`, retail 16 pointers (`0x40` bytes), immediately followed by `s_activeList` (`0x2AECA0`) and `s_inUseList` (`0x2AECB0`) | Slot (`Monster::m_monsterNum`) | **Step 4 (PR 1):** widened to `kExtraHighlights[8]` (`0x7F8F780..0x7F8F7A0`, inside the already-snapshotted `[0x7F00000, 0x7F90000)` page) behind its 9 guest users (`init`, `prunePickup`, `killPickup`, `computeHighlight`, `StatePickUp`, `AiSeekPickup`), keeping `s_activeList` untouched |
| `WOTM_MATCH` lists and `wotm_monsters::kMaxList` | `native/runtime/wotm_overrides.cpp` (`kMatchMaxMonsters = 16`), `native/net/wotm_monsters.hpp` (`kMaxList = 16`, `maxInFight = players + 12`) | Monster index in `WOTM_MATCH` | **Step 3b (PR 1/PR 2)** raises the parser and `fits()` limit to 24 behind the flag; **Step 4 (PR 1)** raises `Past16Gate::tableCap` to players + 20 (21 to 24; AIs stop at 20 because they live at `m_monsters[4 + ai]`) and guards `TheGame::AddMonster` against `m_numSlots >= 24` |
| Pad seats and controllers | `native/runtime/wotm_multi.inc` (`kPadSeats = 12`, `g_seats[12]`, `g_padMove[12]`, `g_padPorts[12]`), `native/runtime/wotm_sync.inc` (`kControllers = 16`) | Pad seat `4..15` | **Kept at 16** (safe while `WOTM_PLAYERS <= 16`: extra monsters are pure AI and `padAI` checks `k < g_padAIs`; human seats past 16 belong to thin players, section 6) |
| Native HUD and chase HUD | `emitChaseHud` (`wotm_overrides.cpp`, seats `5..min(4+g_padAIs, 8)`), `wotm::hudedge::barView` (`0..15`), `wotm_netstatus::localViewOf` (`1..16`) | Seat `0..15` | **Kept at 16** (clamped to `<= 16`, unfollowed seats emit no chase HUD; `wotm_split4::initCamera` widened in Step 4 PR 1 so AI slots `16..23` never steal player 4's camera/HUD) |
| K/D and respawn arrays | `wotm::fightbook::Book` (`kMaxSlots = 24`), `wotm_lms::g_aiOut[24]`, `wotm_arcade::g_aiOut[24]`, `wotm_world` (`kSlots = 24`) | Slot `0..23` | **Step 4 (PR 2):** widened to 24 and routed through `bf::slotAddr` / `bf::slotOfAddr` (alongside `evaluateGameStatusLogged`, lock-on target scans, `wotm_custom`, `wotm_orbit`, `wotm_ai`, `wotm_split4::evaluateBattle` respawns and kill-target scan, the `okToUnify` `m_camUnify` clears in `wotm_split4` and `wotm_coop`, split4's start-point checks, the debug cheat win and `killPlayer`, and the damage-number tracker) |
| Match result and voice pos | `wotm::matchresult` (`kMaxFighters = 8`, `kMaxSeats = 16`), `wotm::voicepos` (`kSlots = 16`) | Slot `0..15` | **Kept at 16** (browser JS shared-memory cell ABI; both clamp reads and writes to `<= 16`) |
| Modifiers (`BodyScope` and fast clips) | `native/net/wotm_modifiers.hpp` (`BodyScope::kMaxMonsters = 24`), `native/runtime/wotm_modifiers.inc` (`monsterInstance`) | Monster index | **Step 4 (PR 2):** widened to 24 via `bf::monsterEntryAddr` when `g_wotmSlotsPast16` is active. Flag off, the Fast modifier's `monsterInstance` walks `m_monsters[0..15]` (it walked `[0..7]`), so it also speeds AIs at `m_monsters[8..15]` in fights of more than 4 AIs; `fight_ab.sh` runs without modifiers and does not cover it |
| Load bar (`initProgressBar`) | Guest RAM `0x7B2E98`: five phase arrays of 20 floats, then 5 counts at `0x7B3028`; the collision grid's `ColGridCsListNode` pool (1,024 nodes, free head at `0x6F8DF4`) starts at `0x7B3050` | Loaded file (`n` = the fight's monsters) | `initProgressBar(n)` writes 2n, n + 1 and n + 10 floats with no bound: from 11 monsters the last phase runs over the counts, and at 21 it reaches the pool's first link, the grid's free list ends at 0 and no attack finds a monster again (fights of 21 to 24 barely fought, no round ended). **Past-16:** `initProgressBar` gets `n = 10` (`bf::progressBarFiles`); flag off keeps the game's count (11 to 16 overrun only the counts) |

### Step 3c proof

Measured on the final step 3 tree (`build_dev` 64 MB and `build_server` 128 MB, headless):

| Check | Result |
|---|---|
| `sh tools/test_native.sh` | `wotm_native_test`: 47,429 checks, 0 failures (`EnemyInfo24`, 15-nearest `Ai::m_opponents` in slot order, `Past16Gate` `needsPast16`/rematch lifecycle, `spillCap`, paged rollback of `[0x7F00000, 0x7F90000)`, `memhash::foldRange`); `wotm_vu0_test`: 0 failures |
| `tools/wotm_env.py` / `tools/guest_write_lint.py` / `tools/d8_sites.py --check` / `tools/test_d8_sites.py` | 272/272 env vars; 0 lint hits; 216/216 sites; 44/44 tests OK |
| Flag off, `build_dev` (64 MB), `tools/fight_ab.sh` vs pre-step-3 baseline | 8 monsters: identical for 1,455 frames, whole 64 MB RAM at frame 1200 identical; 16 monsters: identical for 1,967 frames, whole 64 MB RAM identical |
| Flag off, `build_server` (128 MB), `tools/fight_ab.sh` vs pre-step-3 baseline | 8 monsters: identical for 3,665 frames, whole 128 MB RAM at frame 1200 identical (134,217,728 bytes); 16 monsters: identical for 3,155 frames, whole 128 MB RAM identical (134,217,728 bytes) |
| Flag on, 128 MB, >12 AIs with 1 to 2 players (`WOTM_PAST16=1`, 2p+14AI and 1p+15AI) | Both arm `g_wotmSlotsPast16`; frame 600 dumps confirm `m_defaultHeight` (`0xC2C80000`), `m_gravity` (`0xC420D998`), and `m_gameMode` are intact and `m_monsters[16+]` live in `kExtraMonsters` (`0x7F88C80+`) |
| Flag on, 128 MB, 17 monsters (`WOTM_PAST16=1`, `WOTM_PLAYERS=2`, 2 players + 15 AI) | 3,815 fight frames at 64.1 frames/s median (15.94 ms CPU/frame, 203 MB RSS), no crash; frame 1200 dump confirms `m_numSlots == 17`, `slot[16]` active at `0x7F00000` (`pnum=2`, `mnum=16`), `m_slotInteractive[16] == 0x54`, `EnemyInfo24` row 16 populated (`dist(16,0) == 663.78`), and `stateHash` frame 1200 equals the folded hash over `[0x7F00000, 0x7F90000)` |
| Synctest (`tools/synctest.sh`, 2 back, step 2, headless) | 17 monsters (`build_server`, `WOTM_PAST16=1`, `WOTM_ROLLBACK_VERIFY=1`): 1,500 checks (and 2,400 prior), 0 mismatches, 0 written-page verify errors; 16 monsters flag off (`build_server`): 300 checks, 0 mismatches; 8 monsters flag off (`build_dev`): 600 checks, 0 mismatches |

### Step 4 proof

Measured on the step 4 tree after the review fixes (`build_dev` 64 MB `wl-29bb175532c673e4`, `build_server` 128 MB
`wl-d42b40610c769717`, headless, Tsunopolis stage 9, AI on every seat). The machine ran at load 60 to 85 from other jobs, so the frame
rates below are low and only the counts matter.

| Check | Result |
|---|---|
| `sh tools/test_native.sh` | `wotm_native_test`: 48,732 checks, 0 failures (`Past16Gate` cap at 20 for 1..4 players and 21..24 refused, `Past16Costumes` play/split4 load layouts, `ExtraHighlights` + `HighlightBorrow`, `canAddMonster` 24-slot cap, `slotOfAddr`, `fightbook::Book` 24 slots, `BodyScope` 24 monsters); `wotm_vu0_test`: 0 failures |
| `tools/wotm_env.py` / `tools/guest_write_lint.py` / `tools/d8_sites.py --check` / `tools/test_d8_sites.py` | 273/273 env vars; 0 lint hits; 216/216 sites; 44/44 tests OK |
| Flag off, `build_dev` (64 MB), `tools/fight_ab.sh` vs pre-step-3 baseline | 8 monsters: identical for 1,455 frames, whole 64 MB RAM at frame 1200 identical; 16 monsters: identical for 1,967 frames, whole 64 MB RAM identical |
| Flag off, `build_server` (128 MB), same | 8 monsters: identical for 3,665 frames, whole 128 MB RAM identical; 16 monsters: identical for 3,175 frames, whole 128 MB RAM identical |
| Flag on, 128 MB, 20 monsters, `WOTM_PAST16=1` | 1p + 19 AI, 90 s: 17 round ends; 2p + 18 AI, 90 s: 6; 3p + 17 AI, 90 s: 1; 4p + 16 AI, 180 s: 9 (each round end of a 3- or 4-player fight goes through `wotm_split4::evaluateBattle`); no crash in any. Before the `evaluateBattle` fix, 4p + 16 AI died at its first round end (`[guest-branch:missing-target] source=0x1623b4`) |
| Memory check, frame 1200 dumps of those four fights | `m_numSlots == 20`, `m_monsters[16..23]` in `kExtraMonsters` (`m_monsters[22] == kExtraSlots[3]` with 1 player), `TheGame` +0x1203E4 `== 0`, `m_viewSlot` a slot index in every entry (`[0, 1, 2, 3]` with 4 players), gap `[0x7F88CC0, 0x7F89000)` and tail `[0x7F8F7A0, 0x8000000)` 0 non-zero bytes |
| Flag on, 128 MB, 21 to 24 monsters (`wl-6c4047d7b9d0d0c1`, with the `initProgressBar` clamp) | 2p + 19 AI, 90 s: 22 round ends; 4p + 17 AI, 90 s: 18; 1p + 20 AI, 90 s: 58; 2p + 20 AI, 90 s: 21; 3p + 20 AI, 90 s: 16; 4p + 20 AI (24), 120 s: 16; frame 1200 dumps keep the collision grid's free list inside its pool and 0 bytes past the 24-slot tables. Before the clamp, the same fights ended 0 or 1 round and the grid's free head was 0 |
| 25 monsters | refused for 4 players: `invalid WOTM_MATCH (... up to 24 monsters total ...)` |
| Synctest at 21 and 24 monsters (`tools/synctest.sh`, 2 back, step 2, 400 s, headless, `WOTM_PAST16=1 WOTM_ROLLBACK_VERIFY=1`) | 2p + 19 AI: 9,300 checks across 87 round ends; 4p + 20 AI: 6,600 checks across 51 round ends; 0 mismatches, 0 written-page verify errors |
| Flag off after the clamp (`build_dev` `wl-3aa7df3ccc095320`, `build_server` `wl-6c4047d7b9d0d0c1`) | `tools/fight_ab.sh` at 8 and 16 monsters on 64 MB and 128 MB: identical frames and whole RAM at frame 1200 |
| Synctest at 20 monsters (`tools/synctest.sh`, 2 back, step 2, 400 s, headless, `WOTM_PAST16=1 WOTM_ROLLBACK_VERIFY=1`) | 2p + 18 AI: 9,600 checks across 78 round ends, 0 mismatches; 4p + 16 AI: 7,200 checks across 54 round ends, 0 mismatches; 0 written-page verify errors in either (`save 0.5 ms`, `restore 0.5 ms`, `resimulated frame 10 to 15 ms`, snapshot `65.6 MB`) |

### Progress

| Step | Functions | Sites listed | State |
|---|---|---|---|
| 1. scanner and site list | 107 reach the slots (lui forms): 80 have a site, 22 read only the scalar fields, 5 only fixed entries; 100 have a site in all (20 more reach `m_monsters` through a loaded `TheGame` pointer, which the lui count misses) | 216: 109 value (S), 104 `m_monsters` (M), 3 `m_slotInteractive` (I) | done |
| 2. recompiler seam | 100 functions carry the remaps | 216 translated (`remap sites translated: 216`) | done |
| 3. native table, hooks | 2 constant-bound ctor/init hooks (`ps2___7TheGame`, `InitBeforeDbLoad`), 9 `EnemyInfo` hooks (`[24][23]` at `0x7F89000`), `Ai::updateOpponentList` (15 nearest), rollback range `[0x7F00000, 0x7F90000)`, folded state/net hash, spill cap at `0x7EEE000`, `WOTM_PAST16=1` gate | 216 translated; 17 slots formed and synctested at 0 mismatches | done (PRs #379, #389, #400) |
| 4. 20 to 24 monsters | `Past16Costumes` (23 AI-path entries across `formatFilename1`/`sprintf`/`SetAIMonster` + `wotm_split4`), `ExtraHighlights` (9 `LevelPickups`/`StatePickUp`/`AiSeekPickup` hooks keeping `s_activeList` intact), `AddMonster` 24-slot cap, the gate at players + 20, the `initProgressBar` clamp, native per-slot tables widened to 24 (`fightbook`, `lms`, `arcade`, `world`, `modifiers`, lock-on, `custom`, `orbit`, `ai`, `split4`, `coop`) | 216 translated; 20 to 24 monsters fighting through round ends with 1 to 4 players on 128 MB, 0 bytes written past the 24-slot tables, synctest at 20, 21 and 24 with 0 mismatches | done |
| 5. 25 to 30 monsters | The table grows to 14 extra slots at `0x7EF0000` (`kExtraSlotCount`), its remap windows sized from that count, `EnemyInfo` `[30][29]`, highlights `[16..29]`, the gate at players + 26, native per-slot tables at 30 (`../../2026-12-15/past-24/README.md`) | 216 translated with the wider windows; 25 to 30 monsters fighting with 1 to 4 players, synctest at 30 with 0 mismatches | done |
