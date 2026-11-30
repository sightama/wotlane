# Upstream v0.3.0 inventory: what to take from Yan's repo, and in what order

Lane asked for this on 2026-11-30 (issue #31, slice "v0.3.0"). Upstream is `yanm1103/War_of_the_Monsters_recomp`
(remote `upstream`). Both our `master` and `wip/browser` share the merge base `b2fb7771` (2026-10-27) with it.

- upstream/master is 377 commits past the base (342 without merges). Tag `v0.3.0` is 2026-11-16 (`23401f4e`);
  seven more commits to 2026-11-18 are all level editor work (menu bar, object deletion, scripted parts).
- Our `wip/browser` is about 1000 commits past the base on its own side (about 275 on the first-parent line). A trial `git merge upstream/master` conflicts in 91 files
  (counts below), mostly because we translated and then rewrote the same files. A whole-branch merge is the wrong tool:
  each feature below is ported as its own change, keeping upstream's logic.
- Nobody else has this slice: issue #31 has no assignee, no open PR or recent branch touches these features, and the
  `TODO.md` items do not name an owner. Jake's areas (#10, #42, #77, level editor loader B0.3) are excluded below.

## What the features depend on

Arcade and Last Monster Standing (LMS) are not standalone. Both call into `native/runtime/wotm_coop.inc` (2083 lines, the
campaign for 2 to 4 players: `wotm_coop::revive`, `eliminate`, `call`, `kSlots`, the slot table) and the army code
(`wotm_army.inc`) reuses its `Hook`, `call` and list helpers. We have none of `wotm_coop.inc`, `wotm_army.inc`,
`wotm_arcade.inc`, `wotm_lms.inc`, `wotm_ai.inc` (325 lines: `WOTM_AILOG`/`WOTM_CARLOG` logging and the teammate targeting of the co-op, Arcade and LMS sides). Arcade and LMS call
`wotm_coop::revive`, `eliminate`, `retryTest` and `retryCross` directly, and the dependency runs both ways: `wotm_coop.inc` includes
`wotm_lms.h` and calls `wotm_arcade::on()` and `wotm_lms::on()`, so the co-op PR must bring those two small headers (or stubs) with it,
and the later Arcade and LMS commits edit `wotm_coop.inc` again. `wotm_ai.inc` depends on Arcade (`wotm_arcade.h`), not on the co-op.
The army uses the co-op's helpers (`Hook`, `call`, `callVirtual`, `kSlots`, `rd32`, `hatTest`, `inList`, `snapList`) and also
`wotm_stages.h` plus `wotm::mods::Registry::stageBySlot` from upstream's custom stages (Jake's area, absent here): the army port is
blocked on those unless they are stubbed, which needs Jake's say.
The order therefore is options, then the co-op platform, then LMS and Arcade, with the army last and conditional.

Trial merge conflicts in files the features touch (hunks): `wotm_padsel.inc` 39, `wotm_overrides.cpp` 39,
`wotm_mainmenu.inc` 31, `wotm_live.inc` 29, `wotm_split4.inc` 14, `wotm_settings.hpp` 6, `wotm_levelsel.inc` 7,
`wotm_save.inc` 7, `wotm_snd.inc` 8, `wotm_mods.inc` 8. The new files (`wotm_coop.inc`, `wotm_arcade.inc`, `wotm_lms.inc`,
`wotm_army.inc`, `wotm_army_files.hpp`, `wotm_ai.inc`, `wotm_guestcall.h`, `wotm_arcade.h`, `wotm_lms.h`)
apply without conflict but arrive in Portuguese and need translating in a separate commit.

## Simulation impact, in short

`tools/build_id.py` hashes everything in `native/` except the files in its explicit `PRESENTATION` list. `wotm_live.inc`,
`wotm_overrides.cpp`, `wotm_mainmenu.inc`, `wotm_training.inc` and `wotm_settings.hpp` are not in it, so every port below that touches
them changes the sim id, even an option that only draws (HIDE HUD): a build with it cannot share a lobby with a build without it. That is unavoidable and
only matters at deploy time (the deploy owner ships). The real question is narrower: with the new option left at its default
and the new mode off, a match must be state-identical to before (checked with the browser runs in
`tools/browser_mp_test`; the native `tools/synctest.sh` and `tools/determinism_check.py` open a game window), and anything that is on for a match must be on for every client.

Our online profile is the mechanism for that: `wotm::settings::kNetKeys`/`kNetValues` force fixed values on every PC during
a network match (today `LockToggle` 0, `CloseCam` 1 and `VersusWins` 1; L3 DASH is not a key, `l3Dash()` is gated by `g_netProfile`), and `native/net/wotm_confighash.hpp` puts the match-affecting env
variables (`kVars`) into the hash the server compares. A feature used online needs one of the two (or a lobby field).

## Inventory

Legend for "applies": yes = port; later = port after its dependency; no = not applicable or out of scope.
"Sim" = changes guest state, so determinism work is required.

### A. Recompiled options (no co-op dependency): first PR slices

| Upstream | What | Applies | Sim / online plan |
|---|---|---|---|
| `503e291b`, `868e4805` | LOCK-ON OFF/TAP/HOLD (`WOTM_LOCKTOGGLE` 0/1/2), D-PAD TARGET SWITCH (`WOTM_DPADTARGET`), fix: shot with the d-pad locked became a directional strike | yes. Our `LockToggle` is a 0/1 key already, in `kNetKeys`, with our deterministic `wotm_lockon.hpp` target pick; HOLD extends the toggle in `wotm_overrides.cpp` | Sim (lock state is game state). Online stays on the fixed profile (`LockToggle` 0), so TAP/HOLD and D-PAD are offline-only; `DpadTarget` is not in the profile: it is only read behind the toggled lock-on state, which needs `LockToggle` at TAP or HOLD, so it is inert online. Net test: profile values still win |
| `31c8870a` | L3 + forward runs, per player (`PAD_L3_DASH`, CONTROLS tab), hook on `PadFlags::dashDoubleTap` | yes | Sim (changes what the dash check returns). Per-player and per-PC, so online it must be forced: off in a network match (net profile), or the PCs desync. Offline only |
| `5387945e` (= `eb24bbc9`), `91bb74eb` | HIDE HUD option (`WOTM_HIDEHUD`), not hidden on the end-of-fight REMATCH/QUIT dialog | yes. Edits `wotm_live.inc` (photo mode hide logic) | Presentation in behavior (draws nothing; to be confirmed in the PR that no guest memory is written). Free online |
| `f964b0c8` | WINS COUNTER option (`VersusWins`): hides the "WINS n" text in versus fights, split4 and training | yes | Sim: skipping the print calls changes the font DMA buffer, so it is forced on online (`kNetKeys`) |
| `17e8e5c2` | first-run defaults (monitor resolution, borderless, toggled lock-on, bars, roar announcer) | not checked yet against our own first-run values (launcher, web page); compare before taking any | None |
| `79eaf42b`, `baa32bec`, `23401f4e` | options panel: CHEATS tab, scrolling tabs, values at the right, FEATURES tab row count | later: the panel is also where ARMY/STAGES/ARCADE CPUS rows live, so port the tab mechanics with the first feature that needs a new row. Our panel was rewritten (606+/296- in `wotm_mainmenu.inc`) | None |

### B. Co-op platform (prerequisite for C, D, E)

| Upstream | What | Applies | Sim / online plan |
|---|---|---|---|
| `c4a76318`, `a6ecfbfd` (its message is the one of `c5925ba3`; `a558ee1e` is an empty commit that only carries the right message), `54009394`, `74e6c61f`, `d6b2a011`, `8d5fd326`, `574abc0a`, `327cb137`, `83dc1f26`, `654b9587` | Campaign with up to 4 players (`wotm_coop.inc`), HUD for players 3/4, bots with Square/Circle on the controls screen, saves for 2-4 player campaigns, cinematics skipped by controls 3/4, plant (3-Mile) fixes | later (first of the heavy PRs). It is the platform LMS and Arcade call into | Sim, offline only: the campaign entry is a menu path our online profile never takes. Verify a net match is state-identical with the file compiled in and all of it inactive. Our `wotm_modes4.inc`/`wotm_split4.inc` are already ours (3-4 player versus), so expect the merge there to be manual |
| `c5925ba3` | `WOTM_AIVSAI=<list>`: bots in some player slots only (parsed in `wotm_overrides.cpp`) | later, with the co-op. We already list `WOTM_AIVSAI` in the config hash | Sim; `WOTM_AIVSAI` is in `kVars` of `wotm_confighash.hpp`, so the server compares the raw text and refuses a PC whose value differs (even `2,3` against `3,2`) |

### C. Army in versus fights

| Upstream | What | Applies | Sim / online plan |
|---|---|---|---|
| `c5ec1a96`, `f70a4f07`, `97fedd76`, `f9c028db`, `8c910407`, `d802110e` | Army: tanks, missile trucks and helicopters in waves (`wotm_army.inc`, `wotm_army_files.hpp`, `Army*` settings, ARMY tab) | later, after B | Sim. Offline first. Online needs the 9 `Army*` keys in the net profile or lobby config (a fixed profile of "off" is the safe default) |
| `301c0921`, `31156816` | STAGES picker on the ARMY tab; Metro City in stage select with any CPU count | later: `301c0921` with C; `31156816` also edits `wotm_arcade.inc` (`metroBlocked`) and `wotm_mods.hpp`, so it goes with Arcade | Same as C, plus the picker's `ARMY_OFF=` stage list (`g_armyOff` in `wotm_settings.hpp`) must be identical on every PC; only `31156816` touches `wotm_levelsel.inc`, which we changed (224+/55-) |
| `c5ec1a96` (part) | `WOTM_MUTE` | already present in ours (`wotm_snd.inc`) | none |

### D. Arcade (1P and up to 4P)

`facf8f21`, `9992d649`, `35f620e9` (plans, docs only), then `ffcbcd74`, `8e0217ee`, `c9677e28`, `96be8ac5`, `0fd1197f`,
`21989ef0`, `8c680976`: five fights in a row (four random stages with growing CPU counts, boss fight on its own stage),
CONTINUE/QUIT, tokens, `ARCADE CPUS` option, no friendly fire, victory pose. Files: `wotm_arcade.inc`, `wotm_arcade.h`,
menu rows in `wotm_mainmenu.inc` and `wotm_padsel.inc`. Applies: later, after B (it does not use the army). Sim, **offline only**: the run is
a sequence of fights rolled from a seed with its own session flow, which our lobby cannot express (a lobby starts one match).
It needs a "series" notion in the lobby protocol first; not in this slice.

### E. Last Monster Standing

`2fbf6775`, `3020f808`, `4ce6dbb3`, `d8efa4d5`, `1b671d48`, plus `baa32bec`: free-for-all where each monster has 0 to 9
respawns, end dialog, `WOTM_LMS=<respawns>` test switch. Files: `wotm_lms.inc`, `wotm_lms.h`, menu rows. Applies: later, after
B. Sim. Offline first (1 to 7 CPUs vs 1 player; 2 to 4 players). Going online is possible but not cheap: the
lobby has no respawn field, so it needs one (or `WOTM_LMS` in `kVars` of `wotm_confighash.hpp`), plus the co-op eliminate/revive layer
and the desync matrix, before it ships.

### F. Not taken in this slice

| Upstream | Why |
|---|---|
| level editor (`tools/level_editor`, `lvl*.py`, `wotm_levelpatch.inc`, `wotm_levelprops.inc`, `wotm_levelpeds.inc`, `wotm_levelreload.inc`, the Nov 18 menu bar commits, `14f10637` dbsTraverse in `src/common/dbs.cpp`) | Jake's (#10, B0.3). Tools already landed as B0.1 (#192). The `dbsTraverse` fix needs `tools/wsl/gate.sh`, which does not run on this Mac, and neither the runtime nor the editor compiles that file: the bug was found during the editor's object research |
| custom monsters, skins, `modkit`, `ngp*`, `retarget`, `tools/ste`, the Godzilla and CJ mods, `wotm_custom.inc`, `wotm_elimcostume.inc`, Mecha | Jake's character creator (#42) territory and mods content |
| Linux port, AppImage, release zip, `wotm_standalone.cpp`, `wotm_version.hpp`, `release.ps1` | We ship the browser build, the Mac script and our own Windows package; none of it applies |
| `a3b50080` vblank latch (`WOTM_VSYNC_LATCH`), `157cd8ed` `emitVerts` once per strip entry | Frame pacing and drawing on our side were rewritten (presentation split, present phase). Worth measuring after the features, as its own task; not a port of the diff |
| OGRE and Godzilla STE research notes, UX audit reports | Research, no code |

## Plan and status

1. This inventory.
2. Lock-on OFF/TAP/HOLD, D-PAD TARGET SWITCH, the shot fix: PR 234, merged.
3. HIDE HUD and WINS COUNTER: PR 235, merged. The native WINS text of players 3 and 4 comes with the co-op platform.
4. L3 dash, off online: PR 236, merged.
5. Open, in this order: co-op platform, then LMS, Arcade, army. Each one: translate the Portuguese in a separate
   commit, keep upstream's logic, add the docs to `docs/passos/NATIVO.md` and `docs/FORMATOS.md` where they belong.
6. Before anything is online: a synctest and the desync matrix with the feature off and on, in a quiet window arranged with the
   orchestrator. Both run headless and muted through
   `tools/browser_mp_test/synctest.mjs` and `desync.mjs`; the native `tools/synctest.sh` needs a window, so it is not used.

No deploy from this work: the deploy owner ships it.
