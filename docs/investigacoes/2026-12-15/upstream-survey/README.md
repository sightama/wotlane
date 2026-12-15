# Upstream survey, 2026-12-15: what Yan's repo added since v0.3.0 and what fits wotlane

Lane asked for this on 2026-12-15. Research only: no code, no merge. Upstream is `yanm1103/War_of_the_Monsters_recomp`
(remote `upstream`); our trunk is `wip/browser`. Upstream text is Portuguese; everything below is translated meaning.

This survey continues `docs/investigacoes/2026-11-30/upstream-v030/README.md` (the v0.3.0 inventory, issue #31). That
inventory still holds for `upstream/master`; this one adds what happened after it, which is almost all on upstream branches.

## Where upstream is

- `upstream/master` tip is `64ddee6e` (2026-11-18): 342 non-merge commits past our merge base `b2fb7771` (2026-10-27). Nothing
  new on master since the v0.3.0 inventory except the seven level editor commits of 2026-11-17/18, and the only native one
  (`64ddee6e`, deleting an object with no handle of its own) is already in our level patch port (`native/wotm_levelpatch.cpp`, "it goes with it").
- Releases: `v0.3.0` (2026-11-17) is still the latest. No new release.
- Upstream PRs: only #65 is open (external contributor `williamsindy-rgb`, "eat civilians" mod, phase 0: logs `PedGroup`
  calls behind `WOTM_EATLOG`; untouched since 2026-11-08). Issues: #68 "New Map Ideas" (open, 2026-12-06), #67 DS4 controllers
  not connecting (open), #66 Vegon's last head missing a hitbox (closed).
- The active work is on branches. With commits past `upstream/master`:

| Branch | Last commit | What | Size vs master |
|---|---|---|---|
| `ste-bat` (contains `ste-monstros`, `kit-moves`, `kit-splash`) | 2026-12-13 | Five monsters from Godzilla: Save the Earth (STE) as custom-monster mods, the custom monster engine extensions they need, the browser mod kit, move and animation checkers, dev check tools | 477 files, +25330/-59673 (most of it mods content, screenshots and the removal of `mods/_*_src`); `native/` +1778/-55 in 22 files |
| `mod-mauaclaude` | 2026-11-18 | A custom city stage (`MAUAC`, the center of Mauá, Brazil) built with the level editor from OpenStreetMap streets: ~520 buildings, terrain, buses, traffic and pedestrian nets, plus the level patch fixes it needed | 205 files, +20971; `native/` +24/-9 in 3 files |
| `editor-maua` | 2026-11-21 | The same level patch and editor fixes without the mod, plus an untested editor tab change (Pickups becomes Throwables) | 56 files, +834/-140 |
| `lms`, `arcade` | 2026-11-13/14 | Already in master and already ported by us (#245) | none new |

Everything else on `upstream` is older than 2026-11-05 and was covered by the v0.3.0 inventory.

## Status of the v0.3.0 inventory items in our tree

Ported and merged: lock-on OFF/TAP/HOLD and D-PAD target (#234), HIDE HUD and WINS COUNTER (#235), L3 DASH (#236), co-op
platform, Last Monster Standing and Arcade (#245, including Metro City with any CPU count), the level patch loader, props, peds,
custom stage registry and F10 reload (#447 #454 #460 #469 #470 #472). Still not ported: the army (`wotm_army.inc`), the options
panel's CHEATS tab, first-run defaults, the vblank latch and `emitVerts` drawing changes (measure-only items), and the whole
custom monster engine growth below.

## Features, one by one

"Sim" means it changes guest state: it moves the sim id (`tools/build_id.py` hashes `native/` except its `PRESENTATION` list),
and anything used online must be identical on every client (net profile `kNetKeys`, config hash `kVars`, or the mods digest).

### 1. Level patch fixes from the Mauá city work (`mod-mauaclaude` / `editor-maua`)

| Upstream | What | Files | Sim | In ours? |
|---|---|---|---|---|
| `17306d2b` | `"clear": "scenery"` removed id-less OBJECTs under GROUPs that the game finds by id. GROUPs `0x1B58..0x1C1F` are the particle textures: `particleParseTexture` reads child OBJECT 0, so the table filled with garbage and pedestrians drew as white streaks. The fix keeps the tree under any node the game looks up by id (CENTRAL: 336 cleared slots become 228) | `wotm_levelpatch.inc` +19/-6, `wotm_fx.hpp` +3 | Yes (stage tree) | No. Our `clear` has the bug |
| `7f51fdf6` | `cutNets` treated a terrain collision mesh (`coll_`) as a solid box and cut every car link and sidewalk crossing it. Ported `lvl.py`'s `Surface` (POLY_COLL triangles in XY buckets): a mesh only cuts where it passes 40 to 100 units above the lane | `wotm_levelpatch.inc` +108, `wotm_levelpeds.inc`, `wotm_levelprops.inc` | Yes (nets drive peds and cars) | No. Our `cutNets` (`wotm_levelpatch.cpp:1994`) is the box version |
| `0873aab4` | A breakable building of the open stage placed as a cheap prop with the stage's own textures: 1 Interactives slot instead of 3 to 5, a few tens of KB of arena. Deleting an object returns its slots to the count. This is what fit ~460 extra buildings under the 1024 cap | `wotm_levelpatch.inc` +4, `tools/lvl*.py`, editor | Yes | No |
| `f7a4caba` | An Empty named `nocoll` in the `.glb` gives a prop no collision (148 trees in one prop had become one map-sized box) | `tools/lvlprop.py` | Content only | No |
| `207471aa`, `3d8e6452` | Props keep each OBJECT's own `zBufferFudge` (z-fighting on windows and signs) and the source stage's ABE and vertex alpha (hangar showing its inside, black road) | `tools/lvlprop.py`, `lvlorig.py` | Content only | No |
| `458bfdf9`, `a5244147`, `5a6389a3` | Editor: texture on New terrain, Check flags a covered start point, Drop lands on the collision floor, prop scale 6 units per meter | tools | None | No (editor is not our product) |

Fit: high. These are bug fixes in the exact code the super map runs on, and the Interactives trick goes straight at the super
map's budget (`kInteractives`, see `TODO.md` "Level patch port"). Cost: ~150 lines of native C++ into our `wotm_levelpatch.cpp`
(our port is restructured as a pure library with unit tests, so this is a port by hand, not a cherry-pick), plus the tools
side. Risk: low to medium; stage-tree and net changes move the sim id and must be state-identical with no level patch loaded.
The Mauá stage itself (`mods/MauaClaude/`, ~20k lines of content) is a good stress corpus for a big dense city (props, copies,
traffic, peds), not something to ship: it is built from disc assets plus OSM data (ODbL attribution) and it is Yan's content.
Claim: these commits are on unmerged upstream branches, untouched since 2026-11-21; tell Lane before starting (Yan may still
rework them on the way to master).

### 2. Dev check tools (`ste-bat`, `a4977903`, `9c6a9016`)

- `tools/fplint.py` (72 lines, pre-commit): refuses `x == x` / `x != x` in `native/`. Our runtime compiles native code with
  `/fp:fast` on Windows (`tools/runtime_patch/wotm-runtime.patch`), where the compiler folds a self-comparison to a constant, so a
  NaN test silently does nothing on Windows and works on Mac clang and wasm. That is a cross-platform divergence source.
  Upstream found the real bug in a custom breath ("pitch" NaN axis, only the ball at the mouth drew) and one `e == e` in
  `wotm_native.hpp` (`WOTM_SKINBOX`).
- `native/wotm_check.h` (48 lines): `[check]` invariant log lines (NaN emitter, monster position, breath axis), read by a
  smoke run per mod monster (`tools/smoke.ps1`, Windows only).
- `tools/check.py` (285 lines): one command running doclint, `wotm_env`, fplint, `monster.json` keys, modkit check, move check,
  animation check, against a baseline file of accepted findings.

Fit: high for fplint (cheap, protects cross-platform determinism), medium for the rest. Sim: none (tools; `wotm_check.h`
only logs). Cost: small. Risk: low. Run fplint over our `native/` once before adopting it; expect a few findings.

### 3. Custom monster engine catch-up (`upstream/master`, 2026-10-27 to 2026-11-16)

Upstream's `native/runtime/wotm_custom.inc` grew from 584 to 1918 lines on master (2269 on `ste-bat`); ours is 587.
`native/wotm_mods.hpp` diverged both ways (ours 1005 lines, master 982; diff +649/-626). What master has and we do not:

- custom monsters with their own `.CHR`, `.AIC` and `.BNK` in the monster's `files` folder (`9d019807`, `19a55879`, `3b0522e3`), own common sound bank (`4755e993`);
- `"special"`: another type's special move (`c3be295b`), the Robo-47 homing missile on a custom skeleton (`5dc40e60`, `dc5d7a04`);
- `"rootTurn"` per animation (`78acc166`), `"fallBlend"`/`"landOnTouch"` for the jump (`3755e6d4`);
- `"fireColor"`/`"shotColor"` per skin or custom (`9a3d9baa`, `f7dcf609`), own costume name, narrator and logo (`977708b8`);
- playable final bosses Jelly and Cerebulon (upstream PR #62), the Mecha as a custom with a tower laser (`d4a95d2e` and after);
- elimination mode with skins, customs and repeated monsters (`010a67ab`, `wotm_elimcostume.inc`).

Fit: medium to high for "more monsters" in a big world; it is the prerequisite for every new monster upstream makes. Sim: yes,
deeply (moves, AI, sounds, projectiles, rotation). Online works only with identical mods on every client, which our mods digest
in the config hash already enforces. Conflicts:
- upstream hardcodes 16 slots (`TheGame::m_slots[16]`, `std::min(16u, ...)` at three sites in `wotm_custom.inc`); our D8 past-16
  flag allows up to 24. Every one of those sites must use our slot count, or monsters 17 to 24 get no custom behavior.
- per-instance sound banks and own `.CHR`/`.AIC` add memory per monster; at 16 to 24 monsters check the arena budget.
- the character creator (#42) is Jake's area; Jake said on 2026-12-07 to keep our in-game recolor as is and that he is stepping
  back (happy to review). Tell him before touching skin or creator flows.
Cost: high (~1300 lines to port by hand into a file we rewrote, plus `wotm_mods.hpp` merge, translation, determinism runs).
Risk: medium to high. Do it as several PRs (own files, then special/rootTurn/jump, then colors and narrator, then bosses).

### 4. The five STE monsters and their engine extensions (`ste-monstros`, `ste-bat`)

Godzilla 2000, Godzilla 90s, Mechagodzilla 3, King Ghidorah and Mecha King Ghidorah, each a custom monster over a WotM body
(Raptros for the Ghidorahs), with moves timed from STE, sounds read from STE's `.uber`/`.samp` banks, STE announcer lines,
HUD portraits rendered from the model. Engine pieces added for them:

| Piece | What | Files | Sim |
|---|---|---|---|
| `breathFx` / `shotFx` | the port draws a custom breath and a custom projectile (layers in flight, on impact, at the mouth); `"aim"` aims the breath at the target's chest; `"ribbon"` draws a beam as one strip | `wotm_breathfx.inc` 533, `wotm_breathfx.hpp` 125, `wotm_fx.hpp` +91 | Drawing is presentation, but the aim fix (`131656e3`, breath aim with no distance limit) and anything that moves the projectile must be checked; assume Sim until proven |
| `"crowd"` | borrow another type's crowd control particle, recolored | `wotm_custom.inc` | Sim |
| camera `fly`/`flyHeight`, orbit smoothing | camera while flying; POV distance eases to the game's value in ~0.3 s | `wotm_custom.inc`, `wotm_orbit.inc` | Local camera; our online camera rules apply |
| game cursor | `cursor.png` in place of the system cursor, half size | `wotm_cursor.inc` 64 | Presentation; the browser has its own cursor |
| narrator `.wav` fallback | plays `<name>.wav` when there is no `.mp3` | `wotm_narrator.inc` | Presentation |

How upstream ships them: the release zip carries recipes (`tools/ste/recipes/`) and `WotM_SteMods.exe`; `godzilla_ste.bat` asks
for the player's own STE ISO and builds the mods into `mods/`. The built mods are still committed on `ste-monstros`; upstream's
TODO plans to squash them out before master.

Fit: low for us now. It depends on item 3. The browser build has no "bring your own second ISO" step, and hosting built STE
assets on our public site would be redistributing another publisher's game (and Toho's characters), which the recipe approach
exists to avoid. Native-only, opt-in, after item 3, at most. Claim: in progress upstream (last commit 2026-12-13); tell Lane and
wait for it to reach `upstream/master`.

### 5. Browser mod kit and move/animation checkers (`ste-bat`, `kit-moves`, `kit-splash`)

The Tk mod kit is replaced by a page served locally (`tools/modkit_web*.py`, `tools/modkit_web/*.js`): mods list, New mod,
skins and custom monsters with 3D preview, "Import rigged model" with automatic bone mapping (`tools/automap.py`), a Moves tab
that edits a custom's `.CHR` (hit windows, chains, delays), HUD portrait from the 3D model, PLAY button. `tools/move_check.py`
(783 lines) analyzes moves without playing; `tools/anim_check.py` (556 lines) compares a mod's clips with the disc's.

Fit: low to medium. No sim. It serves modders on Windows; our players create in the game and in the browser (#42 recolor, the
map creator #10). The checkers are useful if we take item 3. Cost: large to port, small to just reuse as tools. Jake's area for
the creator side.

### 6. Smaller items

| Upstream | What | Fit |
|---|---|---|
| `ac568e13` | Arcade: a loading screen of the next fight (`loadScreenHook` in `wotm_arcade.inc`, +24) | Low; offline arcade only. Easy when someone next touches Arcade |
| `1e09c5a7` | DAMAGE NUMBERS option also in training | Low; trivial |
| `f0c889f7`, `9a9c0f2b` | game mouse cursor | Low; native only |
| army (`wotm_army.inc`, still master) | tanks, missile trucks and helicopters in waves | Low now: offline, extra AI load per match; possibly world "events" later. Needs `wotm_stages.h` and the custom stage registry, which we now have, so it is no longer blocked |
| vblank latch (`a3b50080`), `emitVerts` once per strip (`157cd8ed`), cheaper split screen (PR #61) | frame pacing and drawing | Measure on our presentation split before porting; our drawing was rewritten |
| Linux native and AppImage (PR #64) | native Linux | Low: the browser covers Linux; revisit if a native Linux build is wanted |
| Discord Rich Presence | upstream TODO only, not built | Low; nothing to port |
| PR #65 "eat civilians" | open, phase 0 logging only | Watch; nothing to port |

## Ranking for Lane's goals (big seamless world, 10 to 30+ players, no lag, cross platform, super map)

1. **Level patch fixes from the Mauá work** (item 1: `17306d2b` clear, `7f51fdf6` cutNets by `coll_` surface, `0873aab4` cheap own-stage props and slots returned on delete, then the prop content fixes). Highest value per line for the super map. Small, Sim, low to medium risk. Upstream branch, not master: claim check with Lane first.
2. **fplint** (item 2), then `wotm_check.h` invariants. Tiny, no sim, guards cross-platform determinism.
3. **Mauá as a test corpus** for the super map and the copies budget: load `mods/MauaClaude` locally, measure Interactives, arena, frame time and net load with many players. Not shipped.
4. **Custom monster engine catch-up** (item 3), in slices, every 16-slot site moved to our D8 slot count. The road to more monsters. High cost, Sim.
5. **Arcade loading screen and DAMAGE NUMBERS in training** (item 6): trivial, offline, whenever Arcade is next touched.

Later or not at all: the STE monsters (item 4; legal and browser blockers, depends on 4 above), the browser mod kit (item 5),
army, Linux AppImage. Perf items: measure, do not port.

Recommended order: 2 (fplint, a day's worth of lines) in parallel with 1; then 3 to size the super map against a real dense
city; then 4 when "more monsters" becomes the priority.

## Conflicts with our changes

- `wotm_levelpatch`: ours is `native/wotm_levelpatch.cpp`/`.hpp`, a pure translated library with unit tests; upstream edits
  `native/runtime/wotm_levelpatch.inc`. Every upstream fix is a manual port; keep upstream's logic and our English.
- `wotm_custom.inc`, `wotm_mods.hpp`, `wotm_padsel.inc` (ours +671/-930 vs master), `wotm_fx.hpp` (+1218/-655),
  `wotm_training.inc`: large two-way divergence. A whole-branch merge stays the wrong tool (91 conflicting files at v0.3.0).
- 16-slot assumptions in upstream's custom monster code against our 24-slot D8 flag.
- Upstream's online story does not exist; anything Sim we take must enter the net profile, `kVars` or the mods digest.

## Claim check

`CLAUDE.md` asks to check upstream before starting work it may already do (the rule's text is in PR #151, still open). Applied here:
- done upstream and not in ours: the item 1 fixes (branch only), item 2 tools (branch only), item 3 (master);
- in progress upstream: the STE monsters and the mod kit (`ste-bat`, 2026-12-13), the level editor tab change (`editor-maua`, marked untested);
- nobody on our side holds items 1 to 4: issue #31 (upstream merge) was last claimed by Lane for the co-op slice, now merged;
  #10 (map creator) is Lane's level patch port; #42 is Jake's, who stepped back on 2026-12-07.
Before starting item 1 or 4, tell Lane that it is upstream branch work by Yan, still moving.

## How this was gathered

`git fetch upstream`; `git log --no-merges origin/wip/browser..upstream/master`; `git for-each-ref refs/remotes/upstream`
sorted by date and `git log upstream/master..upstream/<branch>` for each branch with new commits; `git diff --stat` per branch
restricted to `native/` and `tools/`; commit messages of the native commits; `gh release list`, `gh pr list` and `gh issue list`
on `yanm1103/War_of_the_Monsters_recomp`; `git grep` on our tree for each fix. No upstream code was run.
