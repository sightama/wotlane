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

## Results (on #481 as of 8a9c3f20, with #479 under it)

- The Maua corpus on the 128 MB build with `WOTM_BIGMAP=1` (headless, muted, AI on every seat): no prop model skipped, all 576 props
  placed, `interactives: 926 of 2048 with the props (568 destructible props, one slot each)`. Process CPU per fight frame: 5.77 ms
  with 2 monsters, 20.01 ms with 8 (60% of one core at 30 Hz). The same build without the gate: 21 prop models skipped and 358 of
  1024, as on wip/browser.
- A past-24 fight on the 128 MB build (24 monsters, files spilled above the 64 MB layout) is identical to the base build's on every
  frame both reached (2416): lowering the spill cap moves no file.
- `tools/levelpatch_golden.py`: 139 of 139 patches the same in lvl.py and native, the `objects_big` and `props_big` runs included.
- The gate-on synctest (`WOTM_SYNCTEST=4`, `WOTM_ROLLBACK_VERIFY=1`) mismatches, 40 times in 40 s, on stock CENTRAL with no patch and
  on the base build too: the moved tables are missing from the rollback ranges in #481 as of 8a9c3f20, which its owner is fixing.
  To redo on the rebased #481.
- `tools/levelpatch_proof.sh` against the base build (8a9c3f20's native, 64 MB): stock 8, 2 and 16-monster fights identical, the
  patch applied at 2 and 16 monsters, the 64 MB synctest on the patched stage clean, and the world fight (Chromium, Firefox, a
  native member, the server's copy) 15 of 15 with the patch and without.
