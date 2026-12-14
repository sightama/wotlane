# First-visit load (limitation 4.5)

Question: a first visit is said to take 17 to 30+ s on a 20 Mbit/s line and the wasm to download again after every deploy. What does it
cost now, and what can come off without touching the simulation?

## Method
`tools/browser_mp_test/load_probe.mjs`: a local copy of the public site (Caddy with the deploy owner's own Caddyfile, the versioned
`/b/<page id>/` layout, brotli copies of the wasm and of every disc chunk at -q 11 as the deploy makes them) behind
`lib/throttle_proxy.mjs` (20 Mbit/s shared by all connections, 15 ms each way), so Chrome and Firefox see the same line. Each browser
profile does three visits in a row: cold (empty profile), warm (same build again), deploy (a later build with the same wasm: only the
page id differs). A visit runs from the navigation to the game's `[boot] ready:` (title; Single player pressed as soon as it can be)
or to the first fight frame (`WOTM_MATCH=3,1,1`, AI in both seats). Headless, muted, load average 20 to 30 on the Mac (other workers),
two interleaved rounds of base against new. Base is the page of origin/wip/browser 0bb77c7f, new is this branch's page, on the same
wasm (`WOTM_ASSEMBLE_ONLY`, `WOTM_WEB_SRC` in `tools/build_web.sh`).

## Results (seconds to ready, MiB over the line; round 1 / round 2)
| case | cold | warm | deploy, base | deploy, new |
|---|---|---|---|---|
| Chrome title | 7.9-8.0 / 9.9-10.0 s, 15.2 MiB | 2.2-3.0 / 3.8-3.9 s, 0.7 MiB | 3.1 / 4.8 s, 3.9 MiB | 3.4 / 4.4 s, 0.2 MiB |
| Firefox title | 11.3-11.5 / 8.4-9.1 s, 15.2 MiB | 5.0-5.4 / 2.4-2.7 s | 6.3 / 3.7 s, 3.9 MiB | 6.9 / 2.1 s, 0.2 MiB |
| Chrome fight | 27-34 s, 46-52 MiB (includes background prefetch after the fight starts) | 15-17 s, 12-14 MiB | 18-24 s, 19-29 MiB | 11-24 s, 6-27 MiB |
| Firefox fight | 21-54 s, 35-46 MiB | 6-14 s | 7-12 s | 7-19 s |

Round to round the machine load moves times by 30% or more; bytes are exact. What the numbers say:
- **Cold to the title is about 8 to 10 s at 20 Mbit/s**, bandwidth bound: 15.2 MiB over the line (wasm 3.7 MiB, boot chunks about 11 MiB
  after brotli), 6 s of pure transfer; runtime start to ready is under a second. The 17 to 30 s of the limitation text does not hold with
  brotli served (as the deploy does). Overlapping wasm compile with the chunk download could save under a second and needs in-flight
  sharing in the disc cache (not possible across Firefox's helper worker), so it is not done.
- **Cold to a fight is 21 to 34 s**: 33 MiB over the line, 2.1 MB/s of a 2.5 MB/s line; only fewer bytes help. The disc data is already
  compressed (chunks 780 to 782 do not shrink under brotli; the rest shrinks to 60 to 80%). A repack of the assets would change what the game
  reads and is not attempted.
- **After a deploy that leaves the wasm alone, the new page downloads 0.2 MiB instead of 3.9 MiB** (the wasm's brotli copy, 3.7 MiB, and
  its compile are what base pays again). Time gain here is inside the noise (about 0.4 s expected at this line's rate; 1.5 s at the
  transfer rate alone) and grows on slower lines. A warm visit on the new page is no slower than on base (Chrome 3.0/3.9 against 2.2/3.8 s,
  Firefox 5.0/2.4 against 5.4/2.7 s).
- A cold fight in Chrome moved 37 to 52 MiB over the line in different runs: the whole-game prefetch runs once the fight has started, after the
  ready mark; one run measured 1.0 MiB of it before ready.

## Changes
- `web/wasm_cache.js` (+ tests), `web/boot.js`, `web/index.html`: the wasm kept under its content hash.
- Tooling: `lib/throttle_proxy.mjs`, `lib/prod_site.mjs`, `load_probe.mjs`, `tools/build_web.sh` overrides.
- Not changed: the simulation, the Caddyfile, the deploy scripts. A server-side alternative (a content-addressed wasm address shared by
  builds) needs a deploy-owner change and gives the same saving.

## Not done
Compressed textures or repacked assets (the game reads the original disc layout), ordering the whole-game prefetch by the remembered
monster and stage (an unknown choice before the game's own menus), a preload of the wasm in the page head (a cached wasm would be fetched
for nothing).

## Review fixes (PR #270)
The cached wasm is verified by SHA-256 on every read and dropped on a mismatch; a copy the browser will not compile is evicted and the build's own wasm
is fetched once (streamed, else compiled from its clone); the page logs the real source ("wasm compiled from the cache | network") and aborts on any failure.
`load_probe --expect-wasm-cache` fails unless a warm and a deploy visit logged the cache as the source (and, in Chromium, no wasm bytes crossed the line).
Proof, Chrome, no cap, direct fight, deploy visit: the page before the fix downloaded the wasm again (3.7 MiB, flagged FAILED, because a direct link starts the
game before the cache lookup settles); the fixed page moved 0.0 MiB and compiled from the cache. Title: same. Firefox with the fixed page: warm and deploy
visits 0.0 and 0.2 MiB over the line, from the cache, in both the fight and the title.

## Part 2 (in progress, paused)
- Correction: the fight rows above ended at the 300th frame line, about 6 s after the stage was on screen. `load_probe` now ends a fight at
  `ready: stage on screen`. Chrome, 20 Mbit/s, load around 90: cold 17.7 s (34.6 MiB), cached 5.4 s; after the title and 30 s idle (prefetch running) a
  first fight takes 9.7 to 10.6 s with 11 MiB still to download.
- Bytes of a stage 1 first fight (`tools/web_chunk_report.py`): boot 8.7 MiB brotli, stage 16.2 (GEN1AMB.VPK and GEN1BAT.VPK, two whole music streams read
  by the host sound engine at stage load, are 11.5 MiB raw of it), monsters 3.2, ELF 0.7, wasm 3.7. Deferring the music needs a change in
  `native/wotm_snd.hpp` `playStream`, which open PR #271 rewrites: proposed, not built.
- Whole-game prefetch does not slow a fight load (Chrome A/B, no cap: 10.6/10.0 s with it, 11.3/9.8 s without).
- `gameChunkGroups` in `web/game_prefetch.js` (remembered or first stage, every monster's first costume, then the other stages). A/B with
  `--fights 3,1,1;5,7,2;9,2,8` (title, 30 s on it with the prefetch running, then each fight from a copy of that profile), Chrome, 20 Mbit/s,
  two interleaved rounds: the fights on stages 1 and 2 went from 8.3 to 8.9 s with 11 to 12 MiB still to download to 3.7 to 4.2 s with
  nothing left to download; the fight on stage 8 stayed at 8.4 to 9.0 s (12.5 MiB). The title visit itself did not change (8.0 to 8.5 s).
  Kept. The run used the installed Chrome; the probe now defaults to Playwright's bundled Chromium (the installed Chrome takes the focus
  on a Mac someone is using).
- Upper bound of deferring the two stage music streams (a scratch build whose `playStream` allocates the stream from the header sector but
  reads no data, toggled by a WOTM_SND_NOSTREAM address switch; bundled Chromium, 20 Mbit/s, two interleaved rounds, machine load 17):
  cold direct fight 3,1,1 17.8/17.8 s (34.7 MiB) -> 14.4/14.3 s (26.9 MiB); the stage 8 fight after the title and 30 s of prefetch
  10.8/10.8 s (12.5 MiB left) -> 7.2/7.2 s (4.6 MiB). The title visit is unchanged (10.7 to 11.0 s).
- Why the real change can't just read later: in the frame-locked engine the game thread decodes the stream on `advanceFrame`, so the ADPCM
  history (`h1`, `h2`) and the sample fifo of a stream voice are in `EngineState`, which the synctest compares byte for byte between a frame
  and its replay and a drop-in sends to the joiner. Data that arrives between the frame and the replay would change them. Design on the
  table: `playStream` allocates from the header sector (same handles, same `pos`/`size`, so `playing()` is unchanged), a loader thread fills
  the channel blobs behind an atomic watermark, a block past the watermark decodes as zeros (what a zero block decodes to: silence, history 0),
  `saveState` zeroes the stream voices' `h1`/`h2`/fifo and `loadState` rebuilds them from a host-side ring of per-block histories (a few blocks
  re-decoded; a miss, as in a drop-in, re-decodes from the stream's start once).

## Deferred stage music: already in wip/browser (0bd82c53), measured
A stream now starts from its header sector and a loader thread fills it (`playStream`, `fillStream` in `native/wotm_snd.hpp`), so a stage no longer
waits for its two music streams. Chrome, 20 Mbit/s, load 20 to 100, old wasm (before 0bd82c53) against current `wip/browser`, cold direct fight 3,1,1,
time from the runtime's start to `ready: stage on screen`: old 10.3 / 10.3 s, current 9.5 / 9.5 / 9.1 s. Bytes over the line by that mark: 34.6 MiB
old, 34.9 MiB current (not fewer). The page log of a current cold fight shows why: `ready` (8.0 s after the game's start) comes while the loader is
3 MiB into GEN1AMB.VPK, 1.4 s after the loader's first read, and the loader pulls the music at the full line rate from then on, so the music bytes
still share the line with the last loads and are in flight when the mark is reached. The stage after a 30 s menu dwell (stage 8): 10.3 / 12.6 s old,
11.2 / 11.7 s current, 12 MiB to download in both.
So the engine change removes the dependency but not the cost at this line speed: a start that does not wait for the music needs the loader to
wait until the stage is on screen (or to read at a lower priority), which is a change in when `fillStream` starts, not in `playStream`.

## Music after the stage is on screen (native/wotm_snd.hpp)
The loader of 0bd82c53 started reading a stage's two music streams the moment the stream started, so their downloads shared the line with the stage's last loads
(the game's start-to-ready measured 1 s better and the bytes before ready did not move). Now a stream of 2 MB or more (music; voices stay immediate)
is read 30 game frames after it starts when the sound is frame locked (online), and 2.5 s after it starts when it is not (single player counts no frames);
`waitStreams` (tools and tests) does not wait. Native tests `sound_engine_big_stream_loads_after_the_stage_is_on_screen` and
`..._loads_music_after_a_delay` (red on the loader that started at once, green now; 44867 checks, 0 failures).
Chrome (bundled Chromium), 20 Mbit/s, 30 ms round trip, two interleaved rounds, machine load 20 to 40, wip/browser before against after:

| | before | after |
|---|---|---|
| cold direct fight 3,1,1: ready | 20.2 / 21.8 s | 17.6 / 18.9 s |
| bytes over the line by ready | 34.9 / 34.1 MiB | 27.1 / 27.1 MiB |
| stage 8 after title and 30 s idle: ready | 11.6 / 13.3 s | 8.7 / 9.5 s |
| bytes still to download by ready | 12.5 MiB | 4.6 MiB |

The music (11.5 MiB raw) arrives after the stage is on screen. Its position runs from the start as before, so the first seconds of a track are silent when the data comes late;
the ADPCM decode of a late block starts from a silent history, as it did in 0bd82c53. No fade-in is added. Synctest (Chromium, 4 frames back, 1 minute): 1500 checks, 0 mismatches.
`native/wotm_snd.hpp` is in the simulation id, so this change gives a new one (every lobby member needs this build); the engine state's layout and what is hashed are unchanged.

### Music: cached and late cases (PR #419, second round)
- A stream whose first (header) read comes back in under 100 ms (the page's cache has it, or a disk does) is read at once, with no delay: a returning
  player's single-player track no longer loses its first seconds. The decision is the load's timing only (nothing in the sound state or its hash).
- A download-backed stream waits for the native layer's "stage on screen" (`Engine::stageOnScreen`, called where `ready: stage on screen` is logged),
  with the old frame count (online) and a 20 s cap as fallbacks. Single player used a 2.5 s timer before: on a slow stage it opened before the stage was up.
- Music whose samples come late fades in over 50 ms: output gain per voice in the mixer, outside the sound state (`fadeLeft_`, `noSamples_`).
- Native tests: music that reads at once is not held back, the late-music fade-in (first 48 samples under a quarter of the peak 3000 samples on), the
  stage-on-screen gate (red on the old header: no `stageOnScreen`, no `setMusicLoadDelay`), 44887 checks, 0 failures.
- Browser (bundled Chromium, 20 Mbit/s, two interleaved rounds, machine load 20 to 60 so wall times are noisy; the game's own `[boot] ... ready` time is steadier):
  cold fight 3,1,1, start of the game to stage on screen 8.36 / 8.30 s before, 7.06 / 7.02 s after; the music's samples are in 2 and 3.4 s after the stage is
  on screen. Stage 1 cached (after the title and 30 s idle): both tracks loaded within 50 ms, before the ready mark, no delay. Stage 8 not cached: 5.7 / 5.9 s
  before, 6.3 / 6.5 s after, inside the noise of the run (the bytes over the line are the same, 23.8 and 23.9 MiB, the music comes after the mark).
  Synctest: 1200 checks, 0 mismatches. The simulation id changes (`native/wotm_snd.hpp` is in it).
