# Decisions

Choices made without asking, with the reason. Newest last.

## Loading screen and front page (#226)
- **The tip changes on a button, never by itself.** An auto-rotating tip is moving content that lasts longer than five seconds next to other content (WCAG 2.2.2), and it would need a pause control. A fixed random tip plus "Another tip" needs neither.
- **Time left comes from the last 5 s of network chunks.** Under one second of samples, once the expected size is in, and from the cache it says nothing instead of guessing. The expected size is the measured first-visit download (27 MB title, 57 MB fight), so the number is "about".
- **The tips for controls are built from `web/controls.js`.** A rebound default cannot make a tip lie, and a test fails when a tip names keys the table does not list.
- **One inline SVG sprite, no files.** `tools/build_web.sh` copies only `*.html`, `*.js` and `*.json`, and a drawing in the page keeps rule 1 (no game art) easy to audit.
- **The front card fades in and does not move.** The page checks hold that no control moves after first paint, so a translate on the card failed them.
- **Tab reaches Another tip while the screen is up.** Tab is the game's pause key and the page swallows it, so `web/gameinput.js` moves focus to the screen's button on Tab while `#loading` is visible (nothing can be paused then) and leaves Tab alone inside it.
- **The progress bar's indeterminate sweep slows to 10 s under reduced motion instead of stopping.** A stopped bar reads as a hang and the sweep ends with the first chunk; it is status, not decoration.
- **A short screen gets a tighter card.** On a phone held sideways at 568x320 the full card was 368 px tall; the kicker goes and the type and gaps shrink.
- **No time left once any data came from the cache.** The network rate says nothing about what remains then. The first-visit sentence stays (its #64 wording and tests).
- **The START tip is left out.** Tab is START by default and the loading screen gives Tab to its button.
- **`LoadingProgress.text()` stays.** It is the old one-line form with its tests; the screen uses `view()`.

## Match result card (#229)
- **Only counters the game stores.** Rounds won per fighter, the wins target and rounds played are in the game's state; damage dealt, KOs and a best combo are not (Hud::comboHits is the current combo). Reading them per drawn frame would differ between clients, so the card has none of them.
- **The score is read where presentation already runs.** `Scene::takeSnapshot` is in `PRESENTATION`, and `wotm_matchresult.hpp` joins it there, so no simulation file changes and the simulation id stays. `native/wotm_webfs.cpp` is hashed into it and is left alone.
- **No player names on the card.** The issue forbids a user name, and the monsters' names say who is who. Two fighters of one monster are numbered by slot.
- **The button, not an automatic card.** The page reads the published score (a copy the game refreshes every frame) twice when the button is pressed and polls it twice a second to show or hide the button; it never writes to the game. The button follows the live session (hidden in menus, shown once a round is won) and does nothing to the quit and rematch path (#196), which reloads the page.
- **The final frame is copied in the next animation frame.** A WebGL buffer is only valid until it is presented; a blank copy gives a card without a picture rather than a black one.

## Upstream v0.3.0 port (#31)
- **Port by feature, not by merge.** A trial merge of upstream/master conflicts in 91 files, mostly because we translated and rewrote the same ones. Each feature is its own PR that applies upstream's diff by hand onto our files and keeps its logic; the Portuguese that arrives is translated in the same PR (inline for a hand-applied diff, a separate commit when whole files arrive).
- **Online keeps the fixed profile.** LOCK-ON TAP/HOLD and L3 DASH change what the game reads from the pad, so a network match runs lock-on at 0 and L3 DASH off (D-PAD TARGET SWITCH is inert while lock-on is 0) (the panel row reads OFF ONLINE), whatever each PC stored. A match with the new options at their defaults is state-identical to before.
- **The WINS counter is forced on online.** Skipping the two `Hud::update` print calls advances the font DMA buffer differently, so it is guest state; HIDE HUD only clears what the scene draws and stays per PC.
- **Arcade, Last Monster Standing and the army wait for the co-op platform.** Arcade and LMS call into upstream's `wotm_coop.inc` (the 2 to 4 player campaign, about 2000 lines: its slot table, `revive` and `eliminate`) and the army reuses its helpers, so the campaign layer comes first. They are also game flows (new menu paths, a five-fight series, wave spawns) that need in-game runs to verify, and this work runs headless and muted only. They are listed in `docs/investigacoes/2026-11-30/upstream-v030/README.md` with their order and online plan, and are not started.
- **Arcade stays offline-only even then.** The lobby starts one match; a five-fight series needs a series concept in the lobby protocol first.

## Rollback hybrid (#30)
- **Off by default (`WOTM_ROLLBACK`), and the window sizes itself per PC.** Each PC measures its own played, saved, restored and redone frame and declares the frames it can run ahead; the server cuts the other players' delays by the smallest. A PC without it counts as 0, so mixed lobbies play together and today's lockstep is the fallback. Default-on is a separate change after a live soak.
- **The budget counts how often other players' inputs change.** A prediction (the newest input repeated) is wrong only on a change, so a window of w rolls back on about min(1, w x q) of the frames. Budgeting a rollback on every frame left a fast Chrome at 0 although its scripted players changed input on 2 to 11% of the frames; with q, Chrome affords 2 to 3 and still 1 when a mouse moves every frame. Until q is measured it is 1 (the every-frame rule). Pause and round-end dialog frames don't count toward q.
- **Redone frames are not made cheaper by skipping guest work.** The frame cost audit (`docs/investigacoes/2026-11-18/rollback-synctest/firefox-cost.md`) found only about 10% of a frame proven presentation-only, and only hidden redone frames could skip it, never the corrected present frame; with windows of 1 to 2 that is little. The levers left are a snapshot that copies only what changed (a PS2Recomp seam: Lane's call) and making every frame cheaper.
- **Every host state the game's RAM depends on in a fight rollback runs in is a snapshot piece; the 3 and 4 player game modes turn rollback off.** `wotm_modes4.inc` keeps hits, continues, wins and scores in host globals; no lobby or page starts those modes online, so rollback refuses `WOTM_MODE` instead of a piece nobody would run. The synctest redoes frames with the same inputs, so host state left out is rewritten the same way and goes unseen; `WOTM_ROLLBACK_MISPREDICT` with 3 and 4 players redoes them with other inputs and found the split screen's (`wotm_split4.inc` `rollbackPiece`).
- **Checks require the dialog unwind on at least one PC (`*:` in `net_check.py --expect`).** Which PC finds a wrong prediction at a dialog's first frame depends on timing.

## Strip HUD bar online (#239)
- **The 3-player strip bar is placed as on a 4:3 window, in every match.** Its position is game state every PC must share and the window is each PC's own. A wider window's extra offset is a drawing shift (`Scene::drawHudAtEdges`), so the bar sits where a placement made for that window would put it and the guest state never depends on the aspect (`docs/investigacoes/2026-12-03/hud-camera/`).
