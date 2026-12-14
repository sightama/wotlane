# Port of upstream's level patch loader (super map Phase 2, item 1.6)

Jake stepped back on #10 (comment of 2026-12-07) and asked to standardize on Yan's format: `mods/<mod>/levels/<STAGE>.json` read by
upstream's `native/runtime/wotm_levelpatch.inc`. `stage.json` gets no new work. Upstream reference: `upstream/master` 64ddee6e
(2026-11-18). Claim check: no open PR or branch on the loader upstream or in this fork; the only open upstream PR is #65 (eat mod).

## What upstream has

| piece | upstream file | lines | keys |
|---|---|---|---|
| core | `native/runtime/wotm_levelpatch.inc` | 2478 | `objects` (move, heading, delete, deep `copies`, `hp`, `scale`, `traffic`), `grid`, `walls`, `clear`, net cuts (`.FOP`/`.PED` around boxes) |
| props | `native/runtime/wotm_levelprops.inc` | 759 | `props` (Blender models as mini `.NGP`: terrain as a `coll_*` prop, hulls, destructible states, debris, smoke, own textures, `sky` dome and clouds) |
| peds | `native/runtime/wotm_levelpeds.inc` | 244 | `peds` (segments, groups) |
| reload | `native/runtime/wotm_levelreload.inc` | 275 | F10 / file-triggered RESTART that rereads the patch, `WOTM_SPAWN` |
| custom stages | `native/wotm_mods.hpp` (registry), `wotm_mods.inc` (`discAlias`, `fixedCap`) | | `mods/<mod>/stages/<id>/stage.json` (upstream schema), slots 18-23, `PTS/<ID>.*` (spawns `.SPT`, power-ups `.PUP`, AI net `.AIP`, traffic `.FOP`, peds `.PED`) and `RST/<ID>.MRS` |
| reference | `tools/lvl.py` (same math, same order, same log lines) | | already in this fork, identical to upstream |

Spawns and AI nets come in through the custom-stage folder (`PTS/<ID>.*`), not through the patch JSON. There is no stage lighting
key; "light" is a per-prop setting in `prop.json` (stage sun or baked vertex colors).

## What conflicts with this fork

1. **Guest memory layout.** Upstream's arena is 8 MB at `0x3700000..0x3F00000` (`PS2_RAM_SIZE - 1 MB - 8 MB`). Here that range
   holds the map creator's reserve (`0x3BFF000..0x3FFF000`), the big-fight tables (`0x3BFE000`) and sits under the top-of-RAM slots;
   in the 128 MB server copy `PS2_RAM_SIZE` differs, so the address would differ from the browsers'. The arena is a fixed 4 MB
   at `0x37FE000..0x3BFE000` (right under the big-fight page, below `kLayoutTop` in every build); see "Arena and big fights". The loader refuses the patch (stock stage, one log line) when the load end reaches the arena, as
   `wotm_stagemap` does with its reserve. `tools/lvl.py` takes the arena base as a constant; it moves with it.
2. **Rollback.** Every guest write goes through `wotm::guestmem` (written-page marks; `tools/guest_write_lint.py`). Upstream writes
   with `memcpy` into `rdram`. The arena is above the 32 MB the per-frame state hash covers, so a patched load is proven with
   image + arena dumps (the `WOTM_STAGE_DUMP` precedent in `tools/net_checks.py`, `map_copy_online`).
3. **Float determinism across machines.** Upstream computes matrices in `double` with `std::sin/cos/sqrt` inside the `.inc`. What
   is written to guest RAM must be the same bits on macOS, Windows, the Linux server copy and wasm. The pure part moves to its own
   TU with strict float rules and `wotm_detmath` (as `wotm_stagemap.cpp`), reading guest RAM through a `Mem` view.
4. **Which file is read, and when.** Upstream rescans the mods folder at every stage load (the editor writes during a fight).
   Online, every peer and the server copy must apply the same bytes, so the patch is taken from the registry snapshot that the mod
   digest covers; the rescan stays for offline only. Browser: the patch comes through `wotm_webfs` like other mod files.
5. **Diverged shared code.** Our `wotm_mods.hpp` (643+/391-) and `wotm_json.hpp` (42+/90-) differ from upstream's; the port uses
   ours and adds only what the loader needs.
6. **Hook point.** `wotm_stagemap.inc` already owns the resume-safe `dbInitDb`/`LoadLevelDB` taps. The level patch runs from the same
   tap. A load never applies both: a stage with a `levels/<STAGE>.json` skips the `stage.json` map, with a log line.
7. **Simulation id.** The new runtime files are `SIMULATION` in `tools/build_id.py`; the id changes once, when the hook lands.
8. **F10 reload** restarts one side's fight; it stays offline only (not in online or thin matches).
9. **Language.** Upstream's comments and logs are Portuguese; ported in English. `lvl.py` log lines and the native ones stay equal.

## Tests

- Unit tests (`native/tests`) on the pure part, written first.
- Golden: for each stock stage and a set of patches (move, turn, delete, deep copy, hp, scale, traffic, grid, walls, clear, props,
  peds), the native applier's image + arena equal `tools/lvl.py`'s byte for byte (`lvl.py` gets a dump option).
- Stock stays bit-identical: with no patch the loader writes nothing; state hashes of a fixed fight match the base build, native and
  headless muted Chromium and Firefox.
- A patch loads the same everywhere: image + arena dumps and state hashes equal across native, Chromium, Firefox and the server copy.

## Pull requests (each small, stacked on `wip/browser`)

1. Pure core: `native/wotm_levelpatch.{hpp,cpp}` (`objects` with all fields, `grid`, `walls`, `clear`, net cuts) + unit and golden
   tests. Not compiled into the runtime yet, so the simulation id does not change.
2. Runtime hook: arena, registry lookup, `WOTM_LEVELPATCH`, logs; stock and patched proofs on native, browsers and server copy.
3. `props` (terrain, sky, own textures, destructible props) and `peds`.
4. Stage metadata for the big map (below).
5. Custom stage registry (upstream schema, `PTS/<ID>.*` spawns and nets), the `stage.json` converter and deprecation note in `MODS.md`;
   offline F10 reload.

## Stage metadata for the big map

The big-map gate (`native/wotm_bigmap.hpp`, `WOTM_BIGMAP`) must be decided before `Shell::LoadLevelFiles`, since the tables it
moves are written during the load. So `native/wotm_levelpatch.hpp` declares a lookup it calls at match setup (`userintMainDirect`,
game thread): `const StageInfo *wotm::levelpatch::infoFor(const char *stage)`, `nullptr` for a stage with no patch, with
`struct StageInfo { bool bigMap; float farClip, fogMin, fogMax, fogMaxVal; }` (world units, the values `fogSetFogParms` takes; 0
keeps the stage's value). It reads the patch from the registry snapshot and never touches guest RAM. The keys are new and top-level:
`"bigMap": true` and `"view": {"farClip": n, "fog": [min, max], "fogMaxVal": n}`. `lvl.py` and the editor ignore them; they are offered
to Yan upstream so the format stays one.

## Arena and big fights

A 16-monster CENTRAL fight's files end at `0x3460100` (measured), past an 8 MB arena's start (`0x33FE000`), so the arena is 4 MB
(`0x37FE000`): 16 monsters keep 3.5 MB of room. A load whose files reach the arena gets no patch, with a line that says so. The
128 MB server copy puts a file that would start past `0x37FE000` above the 64 MB layout (`wotm_bigfight.hpp` `kSpillMargin`), so its
load end passes the arena exactly when a game's does, and every peer applies or refuses alike. Fights past 16 monsters run only on
the server copy and spill there, so a patched stage is refused for them in v1. The arena joins the rollback snapshot's
ranges (`upperRamRanges` in `wotm_rollback.inc`) and the upper-RAM hash.
