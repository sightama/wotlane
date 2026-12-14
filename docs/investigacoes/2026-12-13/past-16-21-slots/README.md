# Past-16 fights with 21 to 24 slots barely fight

While proving the D8 step 4 review fixes (PRs #427, #428, #429), past-16 fights (`WOTM_PAST16=1`, 128 MB server copy) with 21 or more
slots formed, ran without a crash and wrote nothing past the 24-slot tables, but their monsters barely fought and rounds never ended.
`Past16Gate::tableCap` now stops every player count at 20 monsters (`kMaxPast16Monsters`) until this is found. This note is the
starting point for that task.

## What was measured

128 MB build `wl-c16466ffec2fa105` (the #428 fixes, before the 20 cap), headless, AI on every seat (`WOTM_AIVSAI=1`), `WOTM_SEED=7`,
step 2, Tsunopolis (stage 9), monster list `3,1,2,4,5,7,8,9,10,11` repeated:

| Fight | Slots | Highest `m_monsters` index | Run | Round ends |
|---|---|---|---|---|
| 1 player + 19 AIs | 20 | 22 | 90 s | 44 |
| 3 players + 17 AIs | 20 | 20 | 120 s | 23 |
| 4 players + 16 AIs | 20 | 19 | 180 s | 31 |
| 2 players + 19 AIs | 21 | 22 | 90 s | 1 |
| 4 players + 17 AIs | 21 | 20 | 90 s | 0 |
| 1 player + 20 AIs | 21 | 23 | 120 s | 0 |
| 2 players + 20 AIs | 22 | 23 | 120 s | 0 |
| 4 players + 20 AIs | 24 | 23 | 120 s | 0 |

The slot count decides it: 20 slots end rounds normally whatever the AI count or the highest `m_monsters` index (1p+19AI uses
`m_monsters[22]`), and 21 slots stop them (4p+17AI uses only `m_monsters[20]`).

In 1 player + 20 AIs, RAM dumps at fight frames 1200 and 6000 (`WOTM_STATEDUMP=1200,6000`) show all 21 slots formed with the right
`m_playerNum` (2) and `m_monsterNum` (0 to 20), nobody dead at either frame, and health that barely moves in 4,800 frames (most
monsters lose 0 to 20 points; in a 20-slot fight a round lasts about 340 frames). The monsters gather near the middle of the stage, so
they find each other: hits do not land, or are not attempted. Every dump also had 0 non-zero bytes in the gap `[0x7F88CC0, 0x7F89000)`
and past the tables `[0x7F8F7A0, 0x8000000)`, and `TheGame` +0x1203E4 and `m_viewSlot` held their normal values.

## Where to look

The first slot past 20 is slot 20 (`kExtraSlots[4]`, `0x7F44640`, `m_monsterNum` 20), and every monster in the fight misbehaves, not
only that one, so the suspect is something shared that a 21st monster overflows or that is sized for 20:

- **A per-monster array indexed by another monster's `m_monsterNum`** with 20 entries (a "who this attack already hit" list, a
  per-opponent timer or flag). Monster 20 would write one entry past it, into the next field, on every hit or every frame. Search the
  translated `Monster`, `Ai` and `State*` code for an index by `m_monsterNum` (`+0x28`) with a bound of 20 or a 20-entry stride.
- **A global list of fighting objects or collision pairs** with room for 20 monsters (the attack or collision pass, `hdReparentCsGrid`'s
  grid lists): past it, attacks may stop being tested for everybody.
- **Fields of `TheGame` right after the arrays the remap covers**: the remap moves `m_slots`, `m_monsters` and `m_slotInteractive` for
  16 to 23 (`config/d8_sites.csv`); a fourth per-slot array sized 20 would not be in that list.
- **Tables the step 3b audit covered for 24** (`../../2026-12-06/past-16/README.md`, "Step 3b audit") are not the cause on their own
  (20 slots work with them), but check `Ai::m_opponents` (15 nearest) and the `EnemyInfo` `[24][23]` rows for slot 20 in a dump.

How to reproduce: a 21-slot fight under `WOTM_PAST16=1` on the 128 MB build after raising `kMaxPast16Monsters`, for example
`WOTM_MATCH=3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7,8,9,10,11,3,9 WOTM_PLAYERS=2`, headless with `tools/headless_cost.sh`; count the
`[match] round` lines and compare with the same fight at 20.
