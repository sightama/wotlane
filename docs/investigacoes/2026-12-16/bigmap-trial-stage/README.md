# A big-map city for the prod trial, from the disc's own assets (2026-12-16)

The big-map trial (`docs/investigacoes/2026-12-16/supermap-phase2-arena/README.md`, "The prod trial: runbook") needs a city whose level
patch says `"bigMap": true`. The full Maua patch is upstream's work and stays a local stress corpus; asking Yan to use it is
`maua-permission-draft.md` (Lane sends it, if he wants to). This note covers what can ship using the disc's own assets.

## Options

A level patch ships handles and coordinates (`mods/<mod>/levels/<STAGE>.json`), no game data, so every option below is legal to commit.

| Option | What it is | Our lines | What it proves |
|---|---|---|---|
| 0. Stock CENTRAL as a big map | `"bigMap": true` and no edits | about 30 (the patch, a tool fix, tests) | the whole 128 MB path: the moved tables, the 128 MB copy and pages, the thin clients' level check, admission, the move off the big map |
| 1. A dense CENTRAL | copies of the stage's own breakable buildings on free ground, past 1024 Interactives or the 4 MB arena | about 300 (a generator using `tools/lvl.py`'s collision and path cuts, tests) | the same, plus a city that really needs 128 MB |
| 2. A bigger CENTRAL | more ground and streets past the stock area | 800 to 1500 | a bigger playable map |
| 3. The full Maua patch | upstream's stage, as is | none | everything, on the stage that found the shadow packet bug (#512) |

- Option 2 is large because the ground, the streets and the scenery blocks have no handle, so `copies` cannot extend them. It would
  need props built from stock meshes (`tools/lvlorig.py` builds the stage's buildings as props, not its ground), next to the level
  editor. Jake stepped back from the in-game editors on #10 (2026-12-07); the level patch loader is this line of work.
- Option 3 waits for Yan.

## Built: option 0

- `mods/_bigmap_trial/levels/CENTRAL.json`: `"bigMap": true` with no edits. The folder starts with `_`, so the game, the pages and
  `tools/bigmap_stages.py` all treat it as disabled. A 64 MB game refuses a match on a big-map stage, so enabling it by default would
  shut 64 MB players out of CENTRAL. A trial build enables it by renaming the folder to `bigmap_trial` in commit C.
- `tools/bigmap_stages.py` skipped no folder. It now skips disabled mods (`_`, `.`) as the game does. Before, it would have listed a
  disabled big-map patch for the server's `--bigmap-stages`, which then refuses 64 MB players for a stage nobody plays as a big map.
- `tools/bigmap_thin_check.sh` asked for the patch's Interactives line, which a patch with no entries does not print. It now takes the
  gate's own line (`[bigmap] on: 2048 Interactives`).

Checked with the folder enabled (copied as `bigmap_trial`), on this Mac:
- `sh tools/bigmap_thin_check.sh` (the 128 MB copy and a native 128 MB thin player): 0 failed. The 64 MB client was refused with the
  big-map reason, both games logged `[bigmap] on: 2048 Interactives` and `[levels] CENTRAL <- bigmap_trial ...: nothing changed`, and
  the thin player drew at 30.0 fps.
- `node tools/browser_mp_test/bigmap_thin_page.mjs --browser chromium`: 0 failed. The page loaded `big/wotm.js`, armed the gate,
  matched the copy's level and drew 29.5 to 30 fps.

Next, if the trial should also stress capacity: option 1.
