# Past 24 monsters in one fight (D8): what stops at 25 to 30

Past-16 fights (`WOTM_PAST16=1`, the 128 MB server copy; `docs/investigacoes/2026-12-06/past-16/README.md`) reach 24 monsters. Lane's
goal is 10 to 30 or more players. This note lists what is sized for 24, what a 25th to 30th monster runs into, and the change that
takes past-16 fights to 30.

## 1. The answer in short

- **The wall at 24 is the remap table's size, not the game.** The translated game moves slots 16 and up onto a native table of 8
  `Monster`s, and every remap window (`tools/d8_sites.py`) was sized for 8: slot pointers 16 to 24, `m_monsters` and
  `m_slotInteractive` entries 16 to 23. A 25th slot would form at the table's end, on top of `m_monsters[16..]`. Everything native that
  holds a slot (EnemyInfo, highlights, costumes, the gate, the K/D book, `WOTM_MATCH`) was sized from the same 24.
- **The retail tables past 16 that were audited for 24 also hold 30**: the 32-file `FileTable` and `animMgrs` (30 monsters load 31
  files), `Shell::m_monsterSel` (4 players and 38 AIs), `Ai::m_opponents` (kept at the 15 nearest), the load bar (clamped to 10 files
  in a past-16 fight), `texInfo`, `Interactives`, the sound voices.
- **Memory fits**: 30 monsters load 31 files that end 12.4 MB above the 64 MB layout (0x4C5E800) and use 674 of the 1,000 texture
  ids; the table of 14 `Monster`s takes 0.94 MB. Peak resident memory stays at 214 MB.
- **CPU is the cost that grows**: 20.0 ms of CPU a frame at 30 monsters (60% of a core at 30 Hz), 17.3 ms at 25, against 12.7 ms at
  16 (headless, M1 Max). Below the past-16 note's projection of 27 ms.

## 2. What is sized for 24

| What | Where | At 25 to 30 | Changed |
|---|---|---|---|
| Remap table: 8 `Monster`s, 8 `m_monsters` and 8 `m_slotInteractive` entries | `native/wotm_bigfight.hpp` (`kExtraSlots` at 0x7F00000), windows in `tools/d8_sites.py` (`9 * STRIDE`, `0x20`) | Slot 24 forms on `kExtraMonsters`; `m_monsters[24..29]` land unmoved on `m_numAIs`, `+0x1203E4` and `m_viewSlot[0..3]` | 14 extra slots at 0x7EF0000; the windows come from `kExtraSlotCount` |
| `EnemyInfo` widened to `[24][23]` | `EnemyInfoWide` | Rows 24 to 29 out of range (`infoAddr` returns 0: no target, no line of sight) | `[30][29]` (0xA320 bytes) |
| `s_highlightPickup[16..23]` | `ExtraHighlights` | Slots 24 to 29 never highlight a pickup | `[16..29]` |
| `Past16Costumes` (23 AI-path entries) and the gate (players + 20 AIs) | `Past16Gate::tableCap`, `kMaxPast16Ais` | 25 refused at match setup | 29 entries, players + 26 AIs (27 to 30) |
| `AddMonster` cap | `canAddMonster` | Stops at 24 | 30 |
| Native per-slot tables | `fightbook::kMaxSlots`, `WOTM_MATCH` buffers (`kMatchMaxMonsters`, filled with -1: a shorter list would leave monster 0 in the tail), `wotm_monsters::kFitsCap`, `BodyScope::kMaxMonsters`, split4, lms, arcade, world, custom, orbit, ai, damage numbers | 24 | All follow `kMaxSlots` |
| Rollback range and state hash | `[kExtraSlots, kPast16TablePageEnd)` | Derived | `[0x7EF0000, 0x7FEB000)` |
| Spill cap | `kSpillLimit` | Derived | 0x7EDE000 (was 0x7EEE000) |

What the remap does not need: a scanned `M` site is an access whose base is inside `m_monsters[0..15]` (`+0x120380` to `+0x1203BF`),
so `m_viewSlot[i]` (`+0x1203E8`) is never one, and widening the `M` window to `+0x1203F7` moves only real `m_monsters` entries. The
site list itself (216 sites, `config/d8_sites.csv`) does not change; only their windows do, and `tools/setup_runtime.sh` redoes the
translation when they change.

## 3. Upper RAM

| Range | Owner |
|---|---|
| 0x4000000 up | Files spilled above the 64 MB layout: 4.7 MB at 24 monsters (25 files end at 0x44BA380), 12.4 MB at 30 (0x4C5E800) |
| 0x7E00000..0x7E86000 | The super map's moved tables (`sightama/supermap-phase1`, `wotm_bigmap.hpp`; not merged) |
| up to 0x7EDE000 | Spill cap (`kSpillLimit`) |
| 0x7EDE2F0..0x7EF0000 | The downward-step window under the table |
| 0x7EF0000..0x7FDF650 | 14 `Monster`s, `m_monsters[16..29]`, `m_slotInteractive[16..29]` |
| 0x7FE0000..0x7FEA358 | `EnemyInfo[30][29]`, `s_highlightPickup[16..29]` |

The super map branch asserts its end against the literal 0x7EEE000; the new cap is lower, so that assert still holds but should read
`kSpillLimit`.

## 4. Still open past 30

- **The files:** `FileTable` and `animMgrs` hold 32 files, the stage and 31 monsters. A 32nd monster needs both to grow.
- **Room for the table:** between the super map's tables (end 0x7E86000) and this one there is room for 6 more `Monster`s if the
  table moves down. The spill cap moves with it, and 30 monsters spill 12.4 MB, far under it.
- **Texture ids:** 607 of 1,000 used at 25 and 674 at 30, about 13 a monster: the table runs out near 54.
- **CPU:** about 0.7 ms a frame for each monster past 16.
- Pad seats, the HUD and the match result stay at 16 seats: monsters past 16 are AI or thin players.

## 5. Proof

`build_dev` `wl-27d9aa0d7f7b3f5b` and `build_server` `wl-34a6ab780dcf9953` (this change), against `wl-9364e9ab43e011f6` and
`wl-70b3072a83f69316` built from `wip/browser` `3db52c31` with the 8-slot table. Headless, muted, `heavy-run --exclusive`.

| Check | Result |
|---|---|
| `sh tools/test_native.sh` | 51,381 checks, 0 failures; the new checks (30-slot layout, gate at players + 26, `EnemyInfo` `[30][29]`, 29 costume entries, 15 nearest of 29 opponents, `AddMonster` and `slotOfAddr` at 29 and 30, fight book and `BodyScope` at 30) failed before the header change |
| `tools/test_d8_sites.py`, `tools/d8_sites.py --check`, `tools/guest_write_lint.py` | 44 tests OK (slots 29 and 30 move, 31 stays; entries 29 move, 30 stays); 216 found, 216 listed; 0 hits |
| Flag off, `tools/fight_ab.sh` | 64 MB: 8 monsters identical for 4,465 frames, 16 for 3,173; 128 MB: 8 identical for 4,419 frames, 16 for 3,209; whole RAM at frame 1200 identical in all four. CPU a frame 7.40 then 7.55 ms (8, 64 MB), 12.66 then 12.89 (16, 64 MB), 7.25 then 7.46 (8, 128 MB), 12.74 then 12.74 (16, 128 MB), within the runs' noise |
| Flag on, 128 MB, 120 s each, `WOTM_PAST16=1` | 4p + 21 AI (25): 27 round ends; 1p + 26 AI (27): 103; 2p + 26 AI (28): 33; 3p + 26 AI (29): 29; 4p + 26 AI (30): 19. No crash in any |
| Frame 1200 dumps of those five | `m_numSlots` 25 to 30, `m_numAIs` the AI count, `m_viewSlot` a slot index, `m_monsters[16..29]` on the table, the collision grid's free list inside its pool, 0 non-zero bytes under the table (from the spill cap), in the gap after its arrays and past the highlights |
| 31 monsters, 4 players | refused: `invalid WOTM_MATCH (... up to 30 monsters total ...)` |
| Synctest at 30 (`tools/synctest.sh`, 2 back, step 2, 400 s, 4p + 26 AI, `WOTM_ROLLBACK_VERIFY=1`) | 5,700 checks across 54 round ends, 0 mismatches, 0 written-page verify errors |
