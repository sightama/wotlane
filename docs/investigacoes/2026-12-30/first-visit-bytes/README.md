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

## On a slow line: 1.4 Mbit/s

Five join_probe first visits at 1.4 Mbit/s with a 244 ms round trip on all traffic: an empty profile, a cold world, release A's
server (a800bc9f), the 8-player fight on stage 9 (monsters 1 to 9 without 6). Release A's page (a800bc9f) and the live page
(bd4f588f) on Chromium with the GPU, and both pages again on software GL with `WOTM_FRAMESPIN=60` as a slow device.

| Visit | Page | First fight frame | MiB on the line by then | Ran under macOS Game Mode |
|---|---|---|---|---|
| relA-1 | release A, GPU | 187.6 s (3.1 min) | 29.0 | no |
| live-1 | live, GPU | 193.9 s (3.2 min) | 29.0 | partly |
| relA-2 | release A, GPU | 204.9 s (3.4 min) | 30.5 | yes |
| relA-sw1 | release A, software, spin 60 | 212.4 s (3.5 min) | 29.3 | yes |
| live-sw2 | live, software, spin 60 | 224.3 s (3.7 min) | 29.2 | yes |

Every visit downloads 29.0 to 30.5 MiB before its first fight frame, nothing twice, and no prefetch before the frame; the time is what
those bytes take at 1.4 Mbit/s (29 MiB is 174 s of line time). None comes near 11 minutes, so the report's extra time comes from
something these visits do not do (a visit to the title first, the whole-game prefetch sharing the line in the lobby, another match).

macOS Game Mode was on from 13:15 that day (a game was open on the Mac): it lowers other programs' priority and stretches their
timers (a 33 ms sleep takes about 41 ms). relA-1 (13:08 to 13:11) ran before it, live-1 (13:13 to 13:16) partly under it, and the
other three fully under it. For those, only the byte counts and the request lists hold, not the times.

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

On the slow line (the visits above, a different match from G's) the page fetches 35 disc chunks, 20.37 MiB, before the frame, and a
game worker one more, music header chunk 713 (0.76 MiB, of which the game reads one sector). The same count, with that chunk in:

| Chunk size | Fewer MiB before the frame | By part | Requests before the frame | At 1.4 Mbit/s |
|---|---|---|---|---|
| 1 MiB (today) | | | 36 | |
| 512 KiB | 3.25 | boot 1.18, stage 0.78, monsters 0.52, banks 0.39, music header 0.38 | 61 | 19 s |
| 256 KiB | 4.76 | boot 1.40, stage 0.92, monsters 0.90, banks 0.77, music header 0.57, other 0.19 | 107 | 29 s |
| 128 KiB | 5.42 | boot 1.60, stage 0.99, banks 0.96, monsters 0.90, music header 0.67, other 0.29 | 203 | 32 s |

At 256 KiB the 71 more requests cost up to 17 s at a 244 ms round trip if they ran one after another (the prefetches run several at
once on a full line and hide most of it), so the gain is 11 to 28 s on a first fight frame at about 190 s.

Decision: the chunks stay at 1 MiB, with no prototype. A gain of 11 to 28 s of about 190 does not pay for every returning visitor
downloading the disc again once and three times the requests.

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

Holding these reads until the first frame, as the joiner's music hold (#658) holds the samples, does not work. `Engine::playStream`
reads the header synchronously on the game's thread inside `snd_PlayVAGStreamByLoc`, and only that header says whether the stream is
music (`perCh * nch >= kMusicBytes`), so the hold cannot apply before it. The header also reaches the game: the handle returned (0 when
the read fails) and the stream's length, which `snd_SoundIsStillPlaying` answers from. Deferring it would put a guess into the
simulation's inputs, and a short stream (an announcer line) started in the same window would answer differently on each machine.
The owner closed this piece: the headers stay as they are.

## Together

With 256 KiB chunks the three pieces sum to about 8.2 MiB (5.32, 1.77, and 1.14 for the headers, which keep 0.38 MiB), 6.9 s at
10 Mbit/s and 49 s at 1.4 Mbit/s: about a quarter of the 31 MiB before the frame. What is left is the wasm (4.05 MiB) and the disc sectors the game reads before its first frame.
