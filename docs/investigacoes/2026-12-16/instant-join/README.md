# Instant join: where a first visitor's wait for the world goes

Question (Lane's goal: joining is instant): on the live site a first visitor's first frame of the copy's stream came 31.7 s after
opening playwotm.com, and its own game took over at 53 s. Where do those seconds go for a fresh profile (page, wasm, disc, compile,
boot, lobby, stream), and what can come off first without a new simulation id?

## Method
`tools/browser_mp_test/join_probe.mjs`: a local copy of the public site behind one throttled line, and a local world with a fight in
progress that the visitor joins on the stream first (the page's default).

- The site: Caddy with the deploy owner's Caddyfile over HTTPS with Caddy's own certificate, so the browser speaks HTTP/2 as it does
  to the edge (plain HTTP/1.1 would hold the page behind the disc downloads on 6 connections); `/lobby` and `/match` go to the local
  `wotm_server`, as on the site, so the WebSockets share the visitor's line. Chromium trusts the certificate's key
  (`--ignore-certificate-errors-spki-list`): an ignored certificate error turns Chromium's HTTP cache off, and the wasm then came down
  twice (8.4 MiB) in a first try. Firefox ignores the error.
- The line: `lib/throttle_proxy.mjs`, 20 Mbit/s and a 30 ms round trip (a desktop on home broadband), and 10 Mbit/s with 80 ms (a
  phone on a good mobile network), shared by everything the visitor fetches.
- The world: `wotm_server --world --world-bots --server-clock --thin-stream` with the runtime's game as its copy, 8 seats, one bundled
  Chromium thin player keeping the fight going on its own unthrottled path, 20 s of fight before the visitor comes.
- The visitor: a fresh profile (Playwright's bundled Chromium, or Firefox), headless and muted, opens the entry page, types a name
  and presses **Join global world** the moment it shows. Marks: the page usable, the click, `MATCH` (the game's start was asked),
  the wasm and the boot chunks downloaded (resource timing), the runtime's start, the game's `ready: stage on screen`, the first stream
  frame (`[thin] stream-first: first frame`) and the promotion (`[dropin] stream-first: promoted`), each with the bytes over the
  line by then. The `[boot]` lines reach the page log up to 0.7 s late (they come through stderr from a worker), so the first stream
  frame is the mark to read.
- Build: wip/browser d074b59b (simulation id wl-d8351009e25cd9b7). Machine load 9 to 14 from other workers.

## Baseline (seconds since the navigation; MiB over the line by then)

| | page usable | click | runtime start | first stream frame | promoted | MiB by first frame |
|---|---|---|---|---|---|---|
| Chromium, 20 Mbit/s | 3.8 / 4.1 | 4.1 / 4.4 | 15.5 / 15.7 | 24.7 / 25.6 | 34.7 / 35.2 | 47.0 / 46.9 |
| Firefox, 20 Mbit/s | 0.6 / 0.5 | 0.9 / 0.9 | 12.3 / 12.1 | 23.8 / 21.8 | 56.7 / 64.2 | 52.2 / 48.6 |
| Chromium, 10 Mbit/s, 80 ms | | 4.5 / 5.9 | 26.1 / 28.3 | 51.8 / 44.8 | 75.2 / 69.3 | 53.3 / 44.3 |

The live site's 31.7 s sits between the two lines: the wait is the line's, not the device's.

## The breakdown (Chromium, 20 Mbit/s, second visitor)
1. **0 to 4.1 s, the page.** The page's scripts are in by 0.1 s (0.2 MiB). Headless Chromium then stalls 4.2 s in the front panel's
   WebGL check (`readSoftwareGl`: a context on SwiftShader); nothing moves. Firefox shows the panel at 0.5 s, so this is the headless
   harness, not the site. The click lands at once after.
2. **4.4 to 15.7 s, downloads before the game can start.** `MATCH` comes 1.3 s after the click; the page starts the game, which waits
   for the wasm (4.2 MiB, in at 6.1 s), the ELF and the boot's chunks (9.4 MiB, in at 11.1 s) and the built-in mods (1.8 MiB). Meanwhile
   the match prefetch has started on the stage and the 8 fighters. The runtime starts at 15.7 s with 26.4 MiB over the line.
3. **15.7 to 25.6 s, the stage load.** The game's own work is short (boot to the match in 0.5 s, the rest is reading); of its 9.6 to 11.3 s from its
   start to the stage on screen, 7.3 to 9.5 s are disc reads waiting on the line. Two of them wait 2.7 to 3.5 s each: chunks 83 and 84, the low resolution sound banks
   (`SND/*_LS.BNK`) that a fight of 3 fighters or more loads, which no prefetch list holds (the lists come from 2-fighter runs), so the
   game asks for them itself behind 4 prefetch downloads. On the slow line those two waits are 5.9 and 8.6 s.
4. **25.6 s, the first stream frame**, 6 ms after the game's first fight frame.
5. **25.6 to 35.2 s, the promotion** (state, restore, catch-up hidden, 2 s held). Firefox takes 33 to 42 s here: its hidden game caught
   up at 39.6 frames a second against the fight's 30 (1485 frames in 37.5 s), on a busy machine.

## Where the bytes go before the first frame (20 Mbit/s: 2.4 MiB a second)

| What | MiB | Needed for the first frame? |
|---|---|---|
| Page scripts | 0.3 | yes |
| Built-in mods | 1.8 | yes (the game reads them at its start; the mods' hash is in the match's config) |
| wasm (brotli) | 4.2 | yes |
| ELF and boot chunks | 9.4 | yes: the joiner's game read all 13 boot chunks before the stage |
| The stage's music (`VAG/*.VPK`: 8 to 13 of stage 9's 13 music chunks were in) | 6 to 10 | **no**: music is read once the stage is on screen (`native/wotm_snd.hpp` `kMusicBytes`); it was there only because the match prefetch fetched the whole stage list, and a stream whose header comes from the cache is read at once |
| The rest of the stage and 8 fighters' first costumes | 10 to 14 | yes |
| Everything else: the WebSockets, the game's own reads (the two `_LS` bank chunks, about 2 MiB, yes and late) | 9 to 15 | **mostly no**: the joiner is seated as a thin player when its game starts, so the copy's frames (4 to 10 Mbit/s: 10.2 Mbit/s for Firefox's first 300 frames) flow through the whole stage load, though nothing can draw them yet; the state (4.2 to 5.6 MB raw) is needed only for the promotion |

About 44 to 53 MiB, of which 13 to 22 MiB (30 to 45%) do nothing for the first frame. At 20 Mbit/s that is 5 to 9 s of the 22 to 26.

## What cuts first, and what it costs
1. **The music out of the game's boot prefetch, the `_LS` banks into it** (page only, no simulation id): `match_chunks.json` gains
   `music` (per stage, the chunks only big `VAG/*.VPK` streams cover) and `many` (every `SND/*_LS.BNK`); the boot's match prefetch
   leaves out the music and adds the banks for 3 fighters or more. Expected: 6 to 10 MiB fewer before the first frame and no 3 s waits on
   chunks 83 and 84.
2. **No stream before the joiner can draw** (server only, no wire level, no simulation id): a seat taken mid-fight gets the copy's frames
   from its first sample, which its game sends once it is at the fight. Expected: most of the other 7 to 13 MiB gone from the load; the first frame
   waits one round trip and one frame's transfer more.
3. **Not done here:** the state's transfer, which also shares the load's line, is asked for at the game's start and is what the promotion
   waits for: moving it later would make the promotion later. A first frame that does not need the stage loaded at all (the stream drawn
   before the game's own download) needs a drawing path that does not use the game's loaded level, which the thin client does today
   (`7754ae5e`: it draws only against the copy's level); that is a project, not a cut. The boot chunks (9.4 MiB) and the fighters
   (7.4 MiB) are read by the joiner's game before its first fight frame. Prefetching the world's stage while the visitor is still on the
   front panel helps a visitor who takes a few seconds there; the probe clicks at once, so it would not show here.

## Results
(A/B to come.)
