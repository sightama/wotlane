# TODO

What is left to do, and only that. Bug reports go first. A finished item leaves this file: the story goes into the commit message and what now exists goes into the reference doc (in the present tense). Doc rules: `CLAUDE.md`, "Documentation".

**Direction: browser first.** The browser version is the release. Mac-native features, Mac friends zips and browser-versus-Mac cross-play runs are not release gates; the native build and its tests stay in CI because the browser game is built from the same code (`docs/passos/WEB.md`).

## Order
| # | Item | Depends on | Cost |
|---|---|---|---|
| 8 | Mods that add monsters (skins already exist) | — | medium/high |
| 10 | Playable bosses | 8 | high |
| 13 | Campaign (adventure) with up to 4 players | — | the highest |

10 is a special case of "add a monster" (8). The 4-player campaign comes last: cinematics, bosses and rules were made for 1 player.

### 8. Mods that add monsters
How it works today: `docs/passos/MODS.md` ("Skins", "Custom monsters").
- **Monsters with their own files:** a `files` field in `monster.json`, with a free type (6, 12 or 16) or remapping a type. Today a custom monster uses the type of one of the game's monsters. A new model depends on the `.NGP` coming back in through the kit (today it only goes out).
- **Skins in elimination (mode 6):** `Shell::LoadMonstersDB` loads costume 0 of the 10 monsters once, and the players switch monsters between rounds without reloading. Choosing a costume there requires changing the load (one file per chosen monster), not just the screen.
- **Mod file larger than the disc's** outside `MON/*`: the game loads into fixed-size regions and can overwrite what comes after (the log warns). Make room per file type.
- **Ceiling warning for a skin with its own `.TEX`/`.RTX`/`.PTR`:** a skin has no original to compare against, so today nothing warns. The load log should compare against the real ceilings: `texInfo[1000]` (final `maxTexId`), the `.RTX`'s resident VRAM and the `.PTR`'s 0x30D40 buffer (`0f091a4:docs/investigacoes/2026-10-23/skins_mod_carga.md`, item 8).


### 10. Playable bosses
- Where they stand: `MODS.md`, "Custom monsters" (Goliath, Jelly, Cerebulon and the Mecha; mod `mods/Cerebulon/`, `tools/mechamon.py`). The Plantboss is not viable.
- Native selection: check the framing of the Jelly and the Cerebulon in the CUSTOM slot (`wotm_savepics.hpp`, `kFraming`).

### 13. Campaign with up to 4 players
- The campaign is for 1 player: the game mode (`m_gameMode`), the cinematics and the stages with bosses (extra slots 0x1C0/0x1E0 in the Capitol, 0x1A0) need to be revisited.

## Gaps (cheap, at any time)
- **VU0 on Windows x86 against the other builds (parked: Windows is out of scope for now):** CI runs the VU0 unit test there, but no recorded calls. Run `powershell -File tools\vu0bench_windows.ps1 -Kept <dir>` on a Windows machine with the calls `sh tools/vu0bench.sh --keep <dir>` saved on the Mac (never run there yet). Context: `docs/passos/NATIVO.md`, "Native VU0".
- **Windows with strict float rules, unmeasured (#480):** the runtime and native layer build with `/fp:precise` instead of `/fp:fast` on Windows; the Mac showed no state change and no cost, but no Windows runtime build has run it (CI builds no runtime: it needs game files). Plan on a Windows machine with the disc: build the same commit (`build_runtime.bat`); record `tools/fight_ab.sh --build build_dev --out <dir>` there and on the Mac and compare the per-frame state hashes (`--compare`, 8 and 16 monsters); run a Windows x Mac network match with `tools/synctest.sh` on each side first; time `tools/headless_cost.sh` interleaved against the previous commit's build (3 rounds, 8 and 16 monsters). Context: `docs/ONLINE.md` ("What makes the PCs agree").
- **Browser build without the VU0 microcode:** `tools/build_web.sh` with no `disc/SCUS_971.97` builds without `wotm_vu0_native.gen.inc`, and the browser has no VU0 interpreter, so the game runs but draws black (only a `[vu0]` log line says why). The build should fail instead; adding the `.inc` later also needs `wotm_vu0_native.cpp` rebuilt (ninja does not track it).
- **Map editor:** the session's lock is held during a save and during the per-frame `toMap` (`wotm_mapedit.inc`, `tick`), so the window can stall for a moment; the "SAVED" message stays after later unsaved edits; map ids such as `con` or `nul` pass the id check but are reserved device names on Windows; F5 does nothing while the editor is open (it keeps the free camera on); `parseScript`, `reset` on a copy and the id check have no tests.
- **Touch controls and pads on hardware:** only emulated (`tools/browser_touch_test`). Try a real Android phone (frame rate, vibration, fullscreen and the landscape lock, whether the shoulder buttons cover the top-left HUD) and real non-standard USB pads (`fallbackLayout` in `web/pads.js` is a guess). A tap on the right half of the screen is also a click in a fight (a light attack): check it does not fire by accident.
- **Character creator (#42):** the next steps are parked, not dropped. Step 2 (custom monster: HUD name, announcer line, camera, `ai`) adds little over created skins, which already travel online (lobby protocol 5); step 3 (parts and shapes) needs the `.NGP`/`.PTR` writer that map creator step 3 (#10) would build first.
- **Shell mod PNGs before the first fight frame (release B):** a first visitor downloads the two shell PNG mods (1.7 MiB) before its first fight frame, though a fight never draws them; `native/wotm_texmods.hpp` (`buildLocked`) lists the mod files once at start from the registry, so the page cannot fetch them after the frame until the native side can take a mod file that arrives later. Context: `docs/passos/WEB.md` ("Startup time"), `docs/passos/MODS.md`.
- **Online holdback, short freezes that keep coming:** a member whose game freezes about 2 s every 6 s (a tab throttled or collecting garbage) slows a match to about 20 of 30 frames a second without being alone at the back in 60% of the samples, so `wotm_net_holdback.hpp` never names it. Judge by the share of the window lost to that member's freezes, with a test next to `holdback_names_freezes_that_keep_coming_and_long_ones`.

## Ongoing
- **Rollback hybrid (#30):** a delay floor plus a rollback window each device sizes from its own redo cost, behind `WOTM_ROLLBACK` (off by default). Next: default-on after a live soak (headless muted smokes, the server's diagnostics with no desync for a day). Spec: `docs/superpowers/specs/2026-11-25-rollback-hybrid-design.md`; results: `docs/investigacoes/2026-11-30/rollback-window/`, `docs/investigacoes/2026-12-02/rollback-paged/`.
- **Server rate limit on client messages:** no match message is rate-limited; a client sending `Window` changes every frame (or any message in a loop) fills the server log and the diagnostics file. Drop or coalesce a member's messages past a rate.
- **128 MB thin-client build:** the player game built with `WOTM_GUEST_RAM_MB=128`, arming the gate for the stages that ask, used only as a thin client of a big-map world (native first, then a second wasm the page picks for big-map worlds; phones are the open question). It says `ram=128` in its lobby HELLO (the server refuses big-map stages to the 64 MB games, `docs/ONLINE.md`, "Big maps"), and its load check must also cover the level patch's arena, not only the file table. Design: `docs/investigacoes/2026-12-16/supermap-phase2-arena/README.md`.
- **Big maps: a larger scene object pool.** The game has 1024 scene objects (`CsPool::m_csPool`, 0x7D4E90, 0xB0 each) for the stage's pickups (one each at load), the monsters (7.6 each), the HUD and what a fight makes (debris, thrown cars, weapons). A normal 16-monster fight already takes up to 700 after its first frame (SANFRAN; `native/wotm_scene_objects.hpp` has each stage), with as few as 60 left at its low point. `mods/_bigmap_dense` (682 pickups added) leaves 0 free at frame 300: with 30 monsters slots 28 and 29 get no `_cs` (not drawn, never hit, no chase camera, so the area of interest never cuts their seats), and with 16 nothing is left for debris. The level patch warns (`wotm::levelpatch::csRoomWarning`, `lvl.py patch`); the fix is more nodes on `CsPool::m_inactiveList` pointing at `_cs` in the 128 MB copy's RAM in big-map fights, and with them the collision grid's node pool (`InitColGridCsListArray`, 1024 nodes at 0x7B3050, "Too many CS's in CS lists"). Note that `dbGetCSForModel` writes through the `_cs` it gets without checking for 0. A sim change.
- **Off the critical path:** an oracle for functions with calls; coverage with gameplay to feed back into `boot_coverage_asm.csv` (`57d4afd:docs/investigacoes/2026-10-19/pendencias_oracle_cobertura.md`, sections 2 and 3).

## Out of order (until the owner chooses)
- **The server clock in private lobbies on in prod (Lane decides, #525):** `wotm_server --private-clock` (off by default) runs a private match on the clock; turning it on needs a coord switch (`WOTLANE_PRIVATE_CLOCK` through `world_flag.sh`) and a check of the shared pause, the result screen and the rematch on the clock. Context: `docs/ONLINE.md`, "The server clock".
- **Custom monsters in the world (Lane decides):** the world server takes only stock monsters (`Server::monsterFits`, `native/net/wotm_net_server.cpp`) and a lobby pick is a number or `<monster>:<skin id>`. A custom needs a pick with its id, the mods handed out to every member and the server's copy, and a check that all of them hold the same files (mods digest). Then `tools/copy_selftest.sh` can take a custom (a member's monster and a mods folder). The Mecha's turret camera on a thin player (a stream-first join or a demotion) needs the reticle in the stream and no `orbitahead` turn while the Mecha aims (the copy's orbit takes neither the stick nor the mouse then).
- **120 Hz interpolation in Chrome:** on an M1 Max at load ~20, Chrome cannot redraw the scene on every 120 Hz frame: frames stall 100 to 300 ms although a redraw is 1.1 ms of GPU time, 3 ms of main-thread work and 380 draws, and it stalls the same without blending (`WOTM_INTERP=redraw`) and at 448 lines. `interp::PaceGuard` falls back to one redraw per game frame. Find what the browser waits on (a Chrome trace of the GPU process) and measure on a quiet machine (`node tools/web_fps.mjs`); Firefox holds ~100 fps with fewer late frames than before.
- **Display rate read once:** the page measures it at load; a covered window (Chrome gives it 30) or one moved to another screen keeps that rate until the next Play. Re-measure on `visibilitychange` or from the presents themselves.
- **Firefox online on two computers:** on one Mac Firefox x Firefox and Firefox x Chrome stay in sync but run at 50 to 56 fps against 59.7 for Chrome x Chrome (machine load and a covered window confound it; issue #91); check pace with each browser on its own computer (`docs/passos/WEB.md`).
- **More movies in the browser:** only the two boot movies play (`tools/web_movies.py`); the endings, act intros, credits and the menu's big-screen loop are still skipped.
- **Optional sign-in, go live:** the accounts service and the page's Account section are built and dark until `/api` answers. Lane creates the Google OAuth client (steps in `docs/investigacoes/2026-12-06/login-save/README.md`, "What Lane does"); the deploy owner runs `accounts/deploy/install_vm.sh <client id>`, applies `accounts/deploy/accounts.caddy` (`sh accounts/deploy/test_caddy.sh` first), sets the disk snapshot schedule to 14 days and purges `/api/config` at the edge. Then a sign-in with a real Google account in Chrome, Firefox and Safari.
- **Saves tab, one adventure slot:** deleting or exporting a single slot needs the card binaries and `save.json` kept consistent (`wotm_save.inc` imports a card's slots when the JSON lacks them); the page only replaces or deletes all saves.
- **4 players always at 60:** with 4 views, ~80% of frames come out at 60 and the rest at 30; what holds it back is the EE (median ~14 ms, p90 ~17.5 ms). Candidates, from the profile of the EE samples (`PS2X_HOSTPROF=2` + `_RAW=1`, resolved with the `wotm.map` of the same build): the translated VU0 wrapper (`executeVU0Microprogram` copies ~1 KB of state each way, ~3%) and the out-of-line `checkpointDue` (~3%), both PS2Recomp seams; the VU1 packet assembly that `wotm.exe` discards (`pktAddVu1ObjAsm`, ~4%, risky: item G3 of `723b110:docs/investigacoes/2026-10-23/performance_vistas.md`). In the window, the particles still in rlgl's immediate mode (~0.6 ms per view). Compare by alternating within the same run (an AI vs AI fight does not repeat).



## Discarded by the owner (do not propose again)
- An unlock screen for mod skins (a mod skin is always unlocked) and a sound of its own per skin.
- 5 to 8 players (shared camera).
- A panel option to pin the LOD.
- Player frames of the native selection in 2D outside the big screen (they look better on the big screen).
- Entering training mode from the launcher (the menu's TRAINING line and `WOTM_TRAINING=1` are enough).
- Making Goliath Prime or other bosses work in full (CPU, collision, animations that ASSBOSS does not have): custom monsters are mods/experimental.
- Online time sync (a leading player stretches its frames instead of waiting): it can't remove the lockstep waits (`docs/investigacoes/2026-11-24/time-sync/README.md`).
