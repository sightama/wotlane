# Join breakdown on wip/browser after the early mods and the early wasm compile

Question: where does a first visitor's wait for the world go now, from the click on **Join global world** to the first frame of the
copy's stream and to the promotion, in Chromium and Firefox? Which chunk is the biggest, and what can come off it?

## Method
As in `docs/investigacoes/2026-12-16/instant-join/README.md`: `tools/browser_mp_test/join_probe.mjs`, the local site over HTTP/2
behind one 20 Mbit/s line with a 30 ms round trip, a world of 8 seats with a fight in progress on stage 9, a fresh profile per
visitor (Playwright's bundled Chromium, or Firefox), headless and muted, 2 visitors per arm. Build: wip/browser 9f213fcc (simulation
id wl-c4aa04f7625f6258); both arms of the A/B run that build's wasm and copy, only the page differs. Machine load 7 to 10.

The probe ended every visit 5 s after the visitor's `[net] start: player` line, which it had taken for a cold world's own fight start
(`--cold`). A stream-first joiner's game logs that line too, before the stream's first frame, so every warm join stopped before its
first frame and promotion. Fixed first (`visitEnd` in `lib/joinmarks.mjs`, with a test): only a cold visit ends there.

## The breakdown (seconds after the click; base arm, 4 visitors per browser)

| Step | Chromium | Firefox |
|---|---|---|
| Click to the runtime's start (page, mods, wasm, ELF and boot chunks; the match prefetch already running) | 9.8 to 10.3 | 9.6 to 10.4 |
| Runtime start to the stage on screen (the game's load, reading the stage and the 8 fighters) | 7.8 to 8.3 | 7.4 to 8.2 |
| Stage on screen to the first stream frame | 0.8 to 0.9 | 0.8 to 0.9 |
| **Click to the first stream frame** | **18.6 to 19.0** | **18.1 to 18.7** |
| First stream frame to the promotion | 7.2 to 9.0 | 16.9 to 24.5 |

- **The line is the wait.** By the first frame 38 to 40 MiB came over the line: 16 to 17 s at 20 Mbit/s of the 18 to 19 s measured.
  The wasm compiles while the page downloads. The runtime starts once the boot chunks and the mods are in (Chromium: boot chunks
  6.4 to 7.0 s after the click, mods copied at 8.4 to 8.9 s, runtime at 9.8 to 10.3 s); that gap is not split further here.
- **Bytes by the first frame (MiB):** page 2.1, wasm 4.0, ELF 0.7, boot chunks 8.7, stage 6.5, monsters 7.0 to 7.4, other disc 1.1, and
  the game's own reads of what no list prefetched.
- **The first stream frame waits for the joiner's own load.** The stream is drawn with the joiner's own stage and monsters, so it
  shows 0.4 to 0.9 s after the joiner's first fight frame.
- **Biggest single waste: the monsters' 2-fighter sound banks.** The match prefetch fetched chunks 91 to 94 (3.2 MiB over the line),
  which hold the monsters' `SND/<MONSTER>_S.BNK`. A fight of 3 fighters or more loads the `_LS` banks in their place
  (`native/runtime/wotm_snd.inc`), and the game never read those chunks. They came at 10.4 to 12.4 s, ahead of the costume chunks
  (573 to 586) the load was waiting on, because the prefetch goes in chunk order.
- **Inside the chunks:** of the 37 chunks of 1 MiB the joiner's game read, it used 22.6 MiB; the rest came with the chunks.

## The cut and its A/B
`web/match_chunks.json` lists per monster `few`: the chunks of its `all` list that only its `_S` bank covers, from the same fight
logs (they rebuild the file byte for byte before the change). `matchChunkList` leaves them out for 3 fighters or more, unless
another list of the match has them. The whole-game prefetch and a fight of 2 keep them.

| | Click to first stream frame (s) | Click to promotion (s) | MiB by first frame |
|---|---|---|---|
| Chromium base | 18.8 / 19.0 | 26.5 / 28.0 | 38.1 / 39.0 |
| Chromium change | 16.7 / 16.7 | 23.1 / 23.0 | 34.4 / 34.7 |
| Firefox base | 18.5 / 18.7 | 43.0 / 35.7 | 39.2 / 39.6 |
| Firefox change | 16.8 / 16.9 | 31.1 / 31.2 | 36.3 / 36.8 |

The arms ran one after another under the same load; the earlier base runs of this build (18.6 / 19.0 Chromium, 18.1 / 18.6 Firefox)
agree with these. In the change arm the page did not fetch chunks 92 to 94, and the game did not read them either. Chunk 91 still
came: `many` lists every `_LS` bank, and 91 holds another stage's (`3MILE_LS.BNK`).

## What is left
- **`many` lists every `_LS` bank:** the game's code loads 12 of them (`GenAm_ls` and the 10 monsters'); the disc's `3MILE_LS` and
  `GENMN_LS` are loaded by nothing. In this fight, chunk 91 (0.77 MiB, only `3MILE_LS` put it in `many`) is fetched and never read.
- Not measured: 10 Mbit/s, Chrome and Brave (the probe runs Playwright's Chromium and Firefox).

## Firefox's promotion
From the visitors' `[dropin]` lines: the restored state is 167 to 182 frames (5.6 to 6 s) behind the fight in both browsers, because the
server asks for it when the visitor joins and the load takes about 6 s. The hidden game then runs unpaced: 69 to 71 frames a second in
Chromium, 39 to 44 in Firefox (the page's `gfps` shows 45 then 40 during it, so no warm-up effect), and gains on the fight's 30 frames
a second 40 a second in Chromium and 13 in Firefox: 4.5 s of catch-up against 12.9 to 23 s, then 2 s held.

- **The rate is Firefox's general wasm speed.** While catching up, the frame is the guest game alone: the capture and the sound output
  are skipped already. The drawing-only guest functions that a hidden frame may skip without changing the state (2026-11-18 redo-skip
  study: `psObjectCull`, `pktAddVu1ObjAsm`) are about 3% of a Firefox frame, and skipping `hierShadow` changes the state. What would
  move the rate are the 2026-11-19 audit's game-thread items (Firefox's lazy tiering warmed during the load, VU0 flags only where
  read), each its own project; not taken up here.
- **The gap is the server's timing.** Asking for a stream-first joiner's state once its game reaches the fight (its first sample)
  would take the 4.2 MB state off the line during the load (about 1.7 s at 20 Mbit/s before the first frame) and start the catch-up
  from a fresher state.

## Plan: smaller disc chunks (not built)
The joiner's game read 22.6 MiB of the 37 chunks of 1 MiB its load touched (visitor log, every `disc: LSN` read up to the stage on
screen); the rest came along inside the chunks. The same reads cut into smaller chunks:

| Chunk size | Chunks touched | Touched (MiB, raw) | Never read (MiB, raw) |
|---|---|---|---|
| 1 MiB | 37 | 37.0 | 14.4 |
| 512 KiB | 62 | 31.0 | 8.4 |
| 256 KiB | 108 | 27.0 | 4.4 |
| 128 KiB | 204 | 25.5 | 2.9 |

At the chunks' brotli ratio (about 0.7 over the line), 256 KiB would take about 7 MiB off a world join's line, about 3 s at 20 Mbit/s.
What a size change touches, each keyed on 1 MiB today:
- the server's chunk files (`data/<digest>/<n>.bin`, precompressed) and the chunk manifests (one SHA-256 per chunk: 4 times the entries);
- the browser's disc cache (`web/disc_cache.js`, `web/disc_chunks.js`: one Cache API entry per chunk, checked by its hash) and the game's
  range reads (`native/wotm_webdisc.cpp`, `kChunkBytes`);
- the prefetch lists (`web/boot_chunks.json`, `web/match_chunks.json`, `web/game_prefetch.js`) and the tools that write them;
- the deploy (a second chunk set beside the first while pages of both sizes are live) and a returning visitor's cache (one more
  download of what it kept).
Before building: the cost of 4 times the requests on HTTP/2 through the edge, and of 4 times the cache entries, measured with
`join_probe` against a 256 KiB copy of the site.
