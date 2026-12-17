# How a page joins a big-map world, and slow devices on the 128 MB page (2026-12-16)

Two of the prod-trial blockers in `docs/investigacoes/2026-12-16/supermap-phase2-arena/README.md` ("What blocks a prod trial", items 4
and 5): which way a 128 MB page should join a big-map world, and what slow devices and phones do on it.

## Setup

`node tools/browser_mp_test/bigmap_join.mjs --mods <folder> --join thin|stream [--browser chrome|chromium|firefox]` runs, on this Mac
(M1 Max, other agents' jobs running, so absolute CPU figures are high):
- `wotm_server --world` on cities 1 and 4 with `--bigmap-stages 1`, bots, the server clock and the thin stream, its copy the 128 MB
  native build with the mods;
- N1, a native 128 MB thin player, which starts the big-map fight;
- P1, one headless muted page of the `--big` site, measured for 90 s once it draws: seconds from the join click to its first frame,
  its seat rate, the browser's CPU (% of one core, its process tree) and resident memory, the Mbit/s into its processes (`nettop`),
  and promotion, demotion, desync, repair and take-out events.

The patch is upstream's Maua (`upstream/mod-mauaclaude`, `mods/MauaClaude/levels/MAUAC.json` and its props) put on CENTRAL with
`"bigMap": true`, built locally and never committed. `--server` runs another build of the server: the joins with the old rule ran
the server of the commit before this change.

## Joins: thin against stream-first

`--join thin` opens the page with `?thin=1`. `--join stream` is the page's default join: stream-first, which draws the copy's frames
while its own game catches up hidden, then switches to the game. "Old" is the server before this change, "new" is with it.

| Browser | Join | First frame | Seat fps, median (min) | CPU %, median (max) | Memory MB, median | Mbit/s in | What happened |
|---|---|---|---|---|---|---|---|
| Chrome (GPU) | thin | 6.0 s | 30 (9.9) | 84 (251) | 1956 | 6.73 | drew the stream |
| Chrome (GPU) | stream-first, old | 5.8 s | 30 (26.2) | 74 (386) | 2546 | 7.66 | caught up hidden for 15 s, then "this device can't catch up with the fight (it falls further behind); staying on the stream" |
| Chrome (GPU) | stream-first, new | 5.1 s | 30 (29.2) | 71 (156) | 3184 | 7.00 | seated thin, drew the stream |
| Firefox | thin | 4.6 s | 30 (28.1) | 116 (173) | 2289 | 7.14 | drew the stream |
| Firefox | stream-first, old | 5.5 s | 30 (17.3) | 109 (251) | 2550 | 8.14 | as Chrome: gave up catching up at 21 s, stayed on the stream |
| Firefox | stream-first, new | 4.8 s | 30 (24.9) | 117 (131) | 2368 | 7.48 | seated thin, drew the stream |
| Chromium (software GL) | thin | 4.9 s | none | 506 | 3426 | 2.95 | taken out: could not keep up |
| Chromium (software GL) | stream-first, old | 5.0 s | none | 359 | 4634 | 0.09 | taken out: could not keep up |

What it shows:
- **Stream-first never promoted on Maua.** Chrome and Firefox both spent their first 15 s running the patched fight hidden, at peaks of
  2.5 to 3.9 cores and a few hundred MB more, then gave up and stayed on the stream. The result is the thin join, reached later and at
  a higher cost.
- **The thin join costs the same as the stream the stream-first page ends on.** It draws at the fight's 30 fps for 7 Mbit/s, the
  figure #517 measured per thin client.
- **No desync exposure either way.** No run promoted, so none ran lockstep. Had a faster device caught up, it would run Maua's whole
  fight on the device (headless Chromium drew it at 4.4 fps in #512's lockstep check) and could desync or need the copy's repair.
- **A slow drawing device is taken out whichever way it joins.** The software-GL Chromium costs more with stream-first (4.6 GB against
  3.4).
- Memory varies between runs by several hundred MB (Chrome's GPU process is in the tree); compare joins within one browser only.

## The change

On a big-map stage (`--bigmap-stages`) the server seats a client that asked to join on the stream first (HELLO `promote=1`, the
page's default) as a thin player and never promotes it: MATCH `thin=1`, no `promote=1`. This holds mid-fight (`Server::reserveSeat`)
and at the fight's start (`Server::startMatch`), where a stream-first member used to start as a full member.
- **Server:** `Server::thinPlayerFor` takes `bigMap` (`Server::bigMapFight`); a joiner's `s.promote` stays false on one. At the start
  the rule holds only when a copy can start (`Server::copyCanStart`: `--sim-exe` or a connected copy host). With none (the copy VM
  asleep or booting) a thin page would be taken out at frame 0 by the copy's failure, so the member keeps its game as before. A copy
  that leaves mid-fight takes the thin pages out with it, where before they had been promoted.
- **Clients:** a client that did not ask for the stream keeps its game: a native member without `--stream-first`, or a page opened
  with `?WOTM_STREAMFIRST=0`. The page needs no change, since a MATCH `thin=1` without `promote=1` already runs it as a thin player
  with no catch-up and no repair (`web/lobby.js` `matchEnv`).
- **Tests:** `stream_first_joiner_stays_thin_on_a_big_map`, `stream_first_member_starts_thin_on_a_big_map` and
  `stream_first_member_keeps_its_game_on_a_big_map_with_no_copy_to_start` (`native/net`), and the
  big-map case in `web/lobby.test.mjs`.

## Slow devices and phones on the 128 MB page

The same tool, Chrome, the page's default join (now thin on a big map), with:
- `--phone`: a 412x915 screen at 2.6x, touch and an Android user agent, which is what `phoneDevice` in `web/lobby.js` reads;
- `--device-memory GB`: what `navigator.deviceMemory` says;
- `--cpu-throttle N`: CDP's `Emulation.setCPUThrottlingRate` on the page;
- `--phone-size`: the phone's screen alone, with no phone signals.

| Device | Gate (`helloRam`, #509) | First frame | Seat fps, median (min) | CPU %, median | Memory MB | Mbit/s in |
|---|---|---|---|---|---|---|
| Phone (`--phone`) | refused: "The world is on a big map that this game can't load yet (it needs the 128 MB version)..." | | | | | |
| Computer saying 2 GB (`--device-memory 2`) | refused, the same sentence | | | | | |
| 8 GB, main thread 4x slower | let in | 10.2 s | 26.2 (7.6) | 146 | 2781 | 2.67 |
| 8 GB, main thread 8x slower | let in | 15.1 s | 26.6 (24.1) | 134 | 3079 | 7.72 |
| Phone screen, no phone signals, main thread 6x slower | let in | 12.2 s | 29.2 (26.6) | 134 | 2657 | 5.36 |
| Chromium with software GL (above) | let in | 4.9 s | none: taken out | 506 | 3426 | 2.95 |

What it shows:
- **The gate refuses the devices it names.** A phone and a computer that says it has under 4 GB keep to the 64 MB build, and the big
  map refuses them with the page's sentence.
- **A thin page barely uses the main thread.** Slowing it 4 to 8 times costs a later first frame (10 to 15 s instead of 5) and some
  dips, but the seat stays near the fight's pace. The page's game runs in a worker, and CDP's throttle does not slow workers
  (sent to the worker targets it has no effect either), so these runs do not reproduce a phone's slower CPU. No real phone was measured.
- **What the gate lets through and the fight takes out is drawing.** The only device here that could not keep up was a computer with a
  software GL renderer. It passes the RAM gate (it says 8 GB, and Firefox and Safari say nothing). It was taken out by the server's
  "could not keep up" rule, as #517 saw.

## Recommendation

- **Done in this PR:** big-map worlds keep pages thin by default (above).
- **Not done (Lane's call):** also keep a page with a software GL renderer (SwiftShader, llvmpipe: the page already notes it as
  `gl_sw=1` in its join diagnostics) off big maps in `helloRam`. It is the one device class measured that passes the gate and then
  fails.
- **Still to do:** measure real phones and tablets on a deployed `--big` site before deciding whether `phoneDevice` should keep
  refusing all of them. A phone that loads the 128 MB build needs that memory free, which no emulation here tests.
