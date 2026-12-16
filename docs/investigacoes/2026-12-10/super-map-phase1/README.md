# Super map Phase 1: the guest-RAM map ceilings, lifted behind a gate (2026-12-10)

Phase 1 of `docs/investigacoes/2026-12-07/super-map/README.md`: the stage tables a large world outgrows move into the server copy's
128 MB RAM above the 64 MB layout while the big-map gate is on. Stock stages keep the game's own code paths and tables.

Code: `native/wotm_bigmap.hpp` (layout, gate, moves, stage relocation, view), `native/runtime/wotm_bigmap.inc` (hooks),
`tools/bigmap_sites.py` + `config/bigmap_sites.csv` (remap sites), the recompiler's `[[remap]]` (ADDIU and LUI sites, a gate per
site) in `tools/runtime_patch/wotm-runtime.patch`, `tools/stage_ptr_check.py`.

## How it works

- **Gate.** `bm::Gate` arms at the match setup (`userintMainDirect`, next to the big-fight tables) and latches at the entry of
  `Shell::LoadLevelFiles`. Only a runtime with RAM for the tables arms it (the 128 MB server copy); `WOTM_BIGMAP=1` asks for it until
  the level patch loader (`wotm::levelpatch::infoFor(stage)`, being ported) asks per stage. A 64 MB game (desktop, browser) refuses
  it, so a stock fight never reaches any of this.
- **Moved tables.** At the latch, `turnOn` copies each retail table into its moved one (clearing the rest), points the three
  PathTools (their `m_net` at +0x4050, set by the boot's static init) at the moved nets and writes the marker `BIGM` at
  `0x7E00000`. `turnOff` copies the retail-size part back. While `g_wotmBigMap` is set, the translated game's 43 table remap sites (and 3 stage ones) form
  the moved addresses. Spilled files (`wotm_bigfight.hpp kSpillLimit`) now stop under the tables.
- **Stage image (not turned on).** Under `g_wotmBigStage` the three bare `lui 0xA0` of `LoadLevelDB` (zipInflateAll's destination,
  fileOnlyNgpFile's address) and `LoadLevelFiles` (dbInitDb's) form `0x4000000`, and at the stage's `dbInitDb` entry
  `relocateStage` moves the image's header roots and the words its `.PTR`'s first list names (as `dbsRelocateViaPtrListFile` does
  for a monster), then `relocateTree` the child slots that list leaves out. The sites are in the translation, but nothing sets
  `g_wotmBigStage`: the `.PTR` lists are not a complete census of a stage's pointers (finding 3), so the stage stays at
  `0xA00000`.
- **.RTX past 4 MB of VRAM.** `texmResRelocate` calls `exit(0)` when a stage's resident textures pass the spackle texture's place;
  the call returns to `0x206B28`, the loop's next step, so with the gate on that one exit returns.
- **Far clip and fog.** `fogSetFogParms` (the stage's reset file) and `fogSetTODFogParms` (every frame on a time-of-day stage) get
  the super map's far clip and fog ranges (`bm::View`, world units, 0 keeps the stage's) while the gate is on.

## The tables, verified in the binary

Sizes from the symbol table (`native/wotm_syms.h`), neighbours the symbols right after; every table ends exactly where its
neighbour starts, so none has slack. Reach from `tools/bigmap_sites.py --scan` over the translated game (every `lui`-based
address inside the table), by hand-read of each hit.

| Table | Address, size | Retail capacity | Next symbol | Reached by | Moved to, capacity |
|---|---|---|---|---|---|
| `Interactives::s_dbInteractive` | `0x7D3620`, `0x1000` | 1024 | `__ti9McMessage` `0x7D4620` | init, add, set, get (value + the error path's `lw`), dispatchHit | `0x7E01000`, **2048** |
| `PedGroup::s_allPedGroups` | `0x7CFFB0`, `0x50` | 20 | `PathNet::ped` `0x7D0000` | the ctor (`s_allPedGroups[s_numPedGroups++] = this`, unchecked), TurnOffAllPeds, start/endCinema, squish/fleeGlobal | `0x7E05000`, 64 |
| `texInfo` | `0x50F100`, `0x3E80` | 1000 | `texBinE` `0x512F80` | 11 texm functions, hierTraverseAsm | `0x7E06000`, 4096 |
| `AiPathNet::monster` | `0x7C3CB0`, `0x5B80` | 300 nodes, 450 paths | `__ti18AiThrashActionList` `0x7C9830` | Monster::init, updateClosestPath, AiNavigator::PathInfo::init, AiPathTool's static init | `0x7E16000`, `0xE000` bytes |
| `PathNet::fodder` | `0x7CA4D0`, `0x3010` | 256 nodes | `__ti6Pickup` `0x7CD4E0` | 5 vehicle pickup ctors, TheGame::genericEventHandler (3), PathTool's static init | `0x7E24000`, `0x31000` bytes |
| `PathNet::ped` | `0x7D0000`, `0x3010` | 256 nodes | `StartPoints::m_instance` `0x7D3010` | the PedGroup ctor, Destructible::doDebris (`lw` of numNodes), the pedestrians' PathTool static init (`0x705BF0`) | `0x7E55000`, `0x31000` bytes |

`s_numInteractives` (`0x6F8DF8`) and `s_numPedGroups` (`0x6F7B00`, gp-relative) stay; only the arrays move. No writer of any table
checks a bound. The three PathTools at `0x25C4F0` (AiPathTool::instance), `0x2AAC00` (PathTool::instance) and `0x705BF0` (an unnamed
BSS PathTool whose static init stores the PathTool vtable `0x6ED870`) are the only holders of a net address formed before a fight.

The stage base `0xA00000` as a bare `lui`: LoadLevelDB (2), LoadLevelFiles (1), and six menu loaders (LoadUserintDB, LoadUserintDB1,
InitialMemCardScreen, DisplayLoadBackground, ps2_main, _start), which stay. No game code forms an address inside the stage area
(`0xA00000..0x1F10000`) other than that base: the scan finds only colour and VIF constants there.

## Findings that change the plan

1. **Interactives stop at 2048, not 4096.** An interactive's id is its slot, and the game keeps it in 11 bits: `_hierhead::id2`
   (`include/hieri_types.h`) and the hat tests' result (`include/hd.h`, `HD_RESULT_SET_IDS` masks `0x7FF`). Slot 2048 would be id 0
   again, so the moved table has 2048 slots and the Interactives guard refuses past it.
2. **The path nets' size is set by their tools, not by their BSS.** Every net is built by a PointToolKit tool: the point file
   loads into a 16 KB buffer and `points[256]` (with `numPoints` compiled in at +0x4000), `PathTool::exportPoints` clamps to 256
   nodes, and `AiPathNet` fixes 300 nodes in its class (paths start at +0x3850) with a compiled 450-path check. Moving the nets
   changes no capacity by itself. The moved nets have room (4096 PathNet nodes, AiPathNet paths to `0xE000` bytes) for a native
   point loader and exportPoints that write past those limits; that is the next piece, and needs no new translation.
3. **A stage image cannot be moved from its `.PTR`.** `dbsRelocateFileZero` skips the `.PTR`'s pointer list (the image is linked for
   `0xA00000`, and the game never moves it), so nothing ever tested those lists. `tools/stage_ptr_check.py`: on all 19 disc stages
   the first list names only words that hold pointers into the image, never offset 0 or a word twice, but it leaves pointers out.
   A gate-on fight with TOKYO moved to `0x4000000` hung in `dbInitDb`'s `dbsTraverse`: every INTERACTIVE_STATE's child (+0xC) is
   unlisted (16 to 206 a stage on 16 stages, `--tree`). With those moved (`relocateTree`) it went on to stop in `checkTriggerTree`
   on a collision result at the old address: every collision path's node array (path +0x24) is unlisted too (2,374 in TOKYO).
   Past those two, about 4,250 words of TOKYO still hold an address in its range with no list entry, in pointer-shaped places
   (DESTRUCTIBLE and INTERACTIVE_STATE +0x1C, op 9 nodes at a 48-byte stride, many inside objects). Moving a stage needs a census
   of every node type's pointer fields first; until then the gate leaves the stage at `0xA00000` (about 21 MB of image, the
   `kLoadCeiling` of `wotm_overrides.cpp`) and `kMaxNode` stays. The monsters' images, which the game relocates with the same
   kind of list, work at `0x2000000`, so their lists are complete.
4. **Resident VRAM past 4 MB still wraps in the 14-bit TBP.** Skipping the exit lets a stage load; two resident textures past
   4 MB can share a VRAM key in the native drawing. A super map should keep its `.RTX` under the budget until the drawing keys
   resident textures by file instead of VRAM block.
5. **The old map creator does not apply on a moved stage.** Its node offsets are relative to `0xA00000` (`wotm::stagemap::kBase`,
   `kMaxNode`): `dbInitDbTapped` sees a stage at another address and applies nothing (logged). Super map edits come through the
   level patch format (issue #10), so `kMaxNode` stays.

## Tests

- `native/tests`: `bigmap_*` (layout and spill cap, gate, moves and back, stage relocation, the exit predicate, view parsing).
- `tools/test_bigmap_sites.py` (scan snippets, windows, TOML, and the scan of the translated game equals the list).
- PS2Recomp's suite (`tools/run_ps2x_tests.sh`): ADDIU and LUI sites, a site's gate, config parsing of `gate`.

## Results (wip/browser 3db52c31, then again on d523f215 after D8 past-24; 46 sites, one retranslation)

- **Stock unchanged, native.** `tools/fight_ab.sh` on base `3db52c31` and on this branch (gate off), AI on every seat, seed 7, 30 Hz,
  under `heavy-run --exclusive`, twice: the 8-monster fight's state is identical on every frame both runs reached (4,387 and 4,195),
  the 16-monster fight's too (3,023 and 3,045), and the whole 64 MB RAM at fight frame 1200 is identical byte for byte each time.
- **Stock unchanged, browsers.** `tools/browser_mp_test/server_copy.mjs --members 2 --firefox 1 --native` (Chromium and Firefox
  headless and muted, a native member, the server's headless copy): 15 of 15 checks; the copy decided 106 frames of hashes with no
  desync, and a joiner took its state from the copy alone. The copy compares every member's state hash, so the browsers hold the
  native game's state.
- **Cost of the remap checks.** Process CPU per fight frame, base against branch, exclusive: 7.48 / 7.81 ms and 7.98 / 8.07 ms at 8
  monsters, 12.63 / 13.03 ms and 13.37 / 13.36 ms at 16. Base alone moved 0.5 ms between its two runs, so the 46 gated checks cost
  nothing this measures.
- **Gate on, 128 MB copy.** `WOTM_BIGMAP=1` with far clip 9000 and fog 1500..8000 on the same two fights, RAM dumped at fight frames
  300 and 1200, `tools/bigmap_check.py`: the marker and the five net pointers are in place, the stage stays at `0xA00000`, every
  retail table region is byte for byte the same in both dumps (nothing wrote a retail table during the fight), the moved
  Interactives hold their registered pointers (179 and 229) and the moved texInfo its textures (372 and 511).
- **How the site list got there.** The first gate-on check caught the retail texInfo (234 words) and AiPathNet::monster (2 words)
  still written: a lui in a branch's delay slot used at its target (texmGetTextureAddrs, texmParticleTexture), the lui's register
  copied before use (texmFindVramSpace), and two initialized pointers in `.sdata` (Ai::s_pathNet, AiNavigator::s_net). The scan now
  follows branches, moves, adds and stack spills, `--data` reads the ELF's data, and one false site (doDebris read a call's
  result) left the list.
- **Rollback with the gate on.** `upperRamRanges` did not hold the moved tables, so a rollback on the copy restored the guest RAM
  but not them: `WOTM_BIGMAP=1 WOTM_SYNCTEST=4` gave 40 mismatches in 40 s, the first at `0x514BA4` (texBinE, which follows texInfo's
  residency). With `bigmap::rollbackRange` in the ranges, `tools/synctest.sh --build build_server` on 8 monsters, gate on: 2,700
  checks, 0 mismatches.
- **On d523f215.** Stock identity again (8 monsters: 4,323 frames; 16: 3,129; RAM at frame 1200 identical; 7.75 / 7.83 and 12.84 /
  12.77 ms a frame, branch / base, exclusive), the gate-on RAM check clean, net tests 18,244 checks.
- **Stage metadata.** A stage's level patch (`"bigMap"`, `"view"`, `wotm::levelpatch::infoFor`) arms the gate and sets the view at
  the match setup; `WOTM_BIGMAP` and its two variables stay for test runs.

## Open (from the review of #481)

- **A level patch writes the tables the game reads.** With the gate on, `applyFor` (`wotm_levelpatch.inc`) cut the retail
  `PathNet::fodder` and `::ped` and filled the retail `texInfo` for props, which the game no longer reads. It now takes
  `bigmap::patchTargets(g_wotmBigMap)` (test `bigmap_a_level_patch_writes_the_tables_the_game_reads`). The patch library still
  budgets 1024 Interactives; the big arena's PR (#489) raises that to 2048 with the gate.
- **Drawing on a gate-on stage with more than 1000 textures.** Not the simulation, the native drawing:
  - `wotm_native.hpp` `modTexture`'s prop texture reads `addr::texInfo` (the retail table) instead of `Ram::texInfo`;
  - `modTexture`, the object texture lookup and the resident-texture scan stop at texId 1000 (`texId >= 1000`), and
    `wotm_vu1check.inc` scans ids below 1000.
  Each needs `Ram::texInfo` and `bigmap::texIdCount(inUse)`; the copy only draws for thin streams, so these show only on a big map
  with more than 1000 texIds or with props.
