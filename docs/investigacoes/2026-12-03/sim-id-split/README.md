# Limitation 2.4: the simulation id is split by an explicit file classification

## Claim check
No issue, open PR or recent branch touches `tools/build_id.py` or the sim id (checked 2026-12-03 with `gh issue list`, `gh pr list`
and the recent remote branches). Jake's open PRs (#151, #103, #4) are unrelated. Based on `origin/wip/browser` at 99d79dba.

## What was already there
`tools/build_id.py` already left a `PRESENTATION` list out of the simulation id, so the split itself existed. What was missing: every
other file counted as simulation by default, so a new drawing-only file silently forked the id for the next PR that touched it, and
the not-in-the-game files (viewers, tests, art, Windows resources) were mixed into the presentation list, which meant the
"presentation files do not write game state" pattern check had to special-case `native/tests`.

## Change
- `PRESENTATION` keeps only files that draw or present. New `NOT_IN_GAME` holds viewers, players, tests, assets and Windows
  resources. New `SIMULATION` lists every other file in `native/` (`native/net` as one folder).
- `tools/test_build_id.py`: `test_every_native_file_is_classified_exactly_once` fails for a file in none of the three lists or in
  more than one; `test_every_listed_entry_exists` fails for a stale entry. The pattern check no longer skips `native/tests`.
- The simulation id skips `PRESENTATION + NOT_IN_GAME`, the same set as before, so no id changes with this PR (below).

## Evidence (real tree, `evidence.txt`, ids from `tools/build_id.py` logic with a fixed PS2Recomp commit)
| state | simulation id | full id |
| --- | --- | --- |
| base `origin/wip/browser` | wl-aaed3b7afed87efc | wl-8bef6159494d5307 |
| this branch, unchanged tree | wl-aaed3b7afed87efc | wl-8bef6159494d5307 |
| one line added to `native/wotm_fx.hpp` (presentation) | wl-aaed3b7afed87efc (kept) | wl-8df8da054456d668 |
| one line added to `native/runtime/wotm_pad.inc` (simulation) | wl-97e347aa0a67a6f7 (changed) | wl-919b258251d4f27a |
| new unfiled `native/wotm_unfiled.hpp` | test fails: "file it in exactly one of SIMULATION, PRESENTATION, NOT_IN_GAME" | |

Red first: the two new tests failed (no `SIMULATION`/`NOT_IN_GAME` attributes) before the lists existed; `python tools/test_build_id.py`
now runs 16 tests, OK. No game, browser or heavy run was needed: the id is a hash of files, so the evidence is the hash itself.

## Not done: files that could leave the simulation id
These pass the pattern check but are included by simulation files that mix drawing with hooks, so moving them is a judgment call
for the owner, not a hash trick (`wotm_saveicon.hpp` was proven and moved in #260; the other five stay, with the reason per file in
`files-out-of-simulation.md`): `wotm_savepics.hpp` (included by `wotm_scene.inc`, `wotm_save.inc`),
`wotm_hudedge.hpp`, `wotm_netstatus.h`, `wotm_personalpause.hpp`, `wotm_fmv.hpp`. The bigger win is splitting `wotm_scene.inc`
and `wotm_live.inc` (drawing mixed with hooks), a separate refactor.

## PRs
- #258 (merged, 1d1f21f9): the classification lists and the test; its Neon review fixes are in the merge.
- #260: `wotm_saveicon.hpp` leaves the simulation id; the per-file verdicts for the other five are in `files-out-of-simulation.md`.
