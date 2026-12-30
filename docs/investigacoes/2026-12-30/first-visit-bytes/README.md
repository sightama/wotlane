# What a first visit downloads before the first fight frame

The question: what does a new visitor download before the first frame of an online fight, with the read order of #650 and the helper
worker of #646 in, and which large pieces could come later? The case to shorten is a first visit on a slow line (1.4 Mbit/s).

## Source

The G arm of the E/G/H speed test: three join_probe visits, two first visitors each, Chromium with the GPU (Metal), a fresh profile,
10 Mbit/s with a 50 ms round trip. G is wip/browser with #646 and #650 (what release A ships for this path). The match is the speed
test's: 8 players on stage 9, monsters 1 (costumes 0 and 1), 2, 3, 4, 5, 7 and 8.

Bytes per request come from each visitor's resource timings (`results.json` rows, `transfer` of each request that ended before the
fight frame and did not come from the HTTP cache). What the game read comes from the visitor log's `disc: LSN n, k sectors` lines up to
the frame. The six visitors download the same 28.57 MiB of page requests before the frame; the line counter shows 31.2 to 32.1 MiB at
the frame. The difference is the game workers' own fetches (the two music header chunks below, 1.52 MiB, which page resource timings
do not list) and the WebSocket traffic.

Line time below is the bytes over the line rate: 1 MiB is 0.84 s at 10 Mbit/s and 5.99 s at 1.4 Mbit/s.

## What comes before the frame, in the order it is used

One visitor (G-2, visitor 1, fight frame at 28.2 s); the other five differ by under 2 s in time and not at all in bytes.

| Ends by | Piece | MiB | Share of it the game read by the frame |
|---|---|---|---|
| 0.6 s | page (HTML, scripts, manifests) | 0.36 | all |
| 3.8 s | `wotm.wasm` | 4.05 | all |
| 4.5 s | the ELF (`SCUS_971.97` chunks 0, 1, 6) | 0.73 | all |
| 14.0 s | boot chunks (`boot_chunks.json`: 87 to 90, 778 to 783, plus 0 and 23) | 8.69 | 73% |
| 22.6 s | the stage's own chunks (21, 62, 63, 64) and the eight monsters' chunks (544 to 586) | 9.69 | 63% |
| 15.6 s and 17.2 s | shell PNGs (`mods/recompiled_logo/SHELL/shell_t0140.png`, `shell_t0141.png`) | 1.68 | none |
| 6.0 s | `mods/Goliath Prime/goliathprime.png` | 0.09 | none |
| 25.5 s | the many-player chunk 83 and the banks 85, 86, 84 | 3.29 | 49% |
| 27.1 s | music stream headers (chunks 719, 713, fetched by a game worker) | 1.52 | 2 sectors (4 KiB) |
| 27.2 s | `bootReady` | | |
| 28.2 s | first fight frame | 31.3 on the line | |

The line is busy for 26.3 s of the 28.2 s. At 1.4 Mbit/s the same 31.3 MiB take 187 s (3.1 minutes) of line time.

The 11 minutes reported for a first visit at 1.4 Mbit/s do not follow from these bytes: 11 minutes at 1.4 Mbit/s is about 110 MiB.
These traces cannot say where the rest comes from (a visit to the title first, the whole-game prefetch sharing the line in the lobby,
or round trips that a slow line makes longer). That needs a trace at 1.4 Mbit/s, which needs the Mac.

## The three largest pieces not needed before the frame

### 1. The unread parts of 1 MiB disc chunks: up to 7.6 MiB

Of the 21.67 MiB of disc chunks the page fetches before the frame, the game has read 22 MiB of disc (uncompressed) from 40 chunks.
If each chunk compresses evenly, 7.59 MiB of what came is sectors nobody read by the frame: boot chunks 2.32, monsters 2.38, the
stage 1.21, banks 1.13, chunk 83 0.55. Bank 85 (0.78 MiB) is not read at all before the frame.

Smaller chunks take most of it, counting the parts of each chunk the game touched:

| Chunk size | Disc bytes before the frame | Fewer | At 10 Mbit/s | At 1.4 Mbit/s |
|---|---|---|---|---|
| 1 MiB (today) | 21.67 MiB | | | |
| 512 KiB | 17.98 MiB | 3.69 MiB | 3.1 s | 22 s |
| 256 KiB | 16.35 MiB | 5.32 MiB | 4.5 s | 32 s |
| 128 KiB | 15.49 MiB | 6.18 MiB | 5.2 s | 37 s |

What it takes: the server already writes `chunkBytes` into each file's manifest and `disc_chunks.js` reads it, but `disc_cache.js`
keys and stores its cache by 1 MiB chunks (its `chunkBytes` default, which the page does not pass), and `boot_chunks.json`,
`match_chunks.json` (with its read times) and the prefetches name 1 MiB chunk numbers. All of these change together, and the chunk
files get a new data folder, so every returning visitor downloads its cached disc again once. 256 KiB means four times the files
(about 4800 for `game.iso`) and about four times the requests before the frame, each with its round trip; Brotli also packs a
smaller block a little worse. The saving assumes even compression inside a chunk; the real figure needs the new files built.

### 2. The shell PNGs: 1.77 MiB

`shell_t0140.png` (0.91 MiB) and `shell_t0141.png` (0.77 MiB) from the built-in `recompiled_logo` mod, plus `goliathprime.png`
(0.09 MiB), arrive before the frame and are never drawn before it. 1.5 s at 10 Mbit/s, 10.6 s at 1.4 Mbit/s.

What it takes: a native change. `native/wotm_texmods.hpp` lists the mod files once at the start, so the page has to give it every
texture before the game runs. Loading a mod texture when it is first drawn (or giving the native layer the list and the bytes later)
lets these come after the frame. The open item for release B in `TODO.md` covers it.

### 3. The music stream headers: 1.52 MiB

Right before the frame the game reads one sector each from chunks 719 and 713, the two streams' headers. A game worker fetches both
whole chunks (0.76 MiB each, music hardly compresses), and they are the last slow reads before the frame (0.58 s and 0.69 s at
10 Mbit/s). 1.3 s at 10 Mbit/s, 9.1 s at 1.4 Mbit/s. #651 moved them into the prefetch and showed no gain over #650 at 10 Mbit/s,
because their bytes still cross the line.

What it takes: smaller pieces for these two reads. With 256 KiB chunks (piece 1) they drop to about 0.38 MiB without more work; alone,
it needs a small file with the stream headers that the native sound code reads before the chunk.

## Together

With 256 KiB chunks the three pieces sum to about 8.2 MiB (5.32, 1.77, and 1.14 for the headers, which keep 0.38 MiB), 6.9 s at
10 Mbit/s and 49 s at 1.4 Mbit/s: about a quarter of the 31 MiB before the frame. What is left is the wasm (4.05 MiB) and the disc sectors the game reads before its first frame.
