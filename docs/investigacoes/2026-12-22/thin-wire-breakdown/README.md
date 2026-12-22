# Where a thin player's bytes go on a big map (2026-12-22)

Question: the big-map thin stream measured 5.6 to 8.5 Mbit/s a phone view in the release check (`bigmap_phones.mjs`, 2026-12-19). What
is in it, section by section, and which cuts get a phone on mobile data under 3 Mbit/s without a visible change?

## How it was measured

`WOTM_THIN_BYTESLOG=<file>` (with the round trip, `WOTM_THIN_SELFTEST=1`) writes one CSV row per seat's frame: its bytes raw and packed
as `Server::sendScenes` packs them for a client following that seat (zstd against that seat's frame before, one frame alone every 300),
whole and part by part (each part packed alone against its own the frame before), and each part's count of things.
`tools/thin_bytes.py` gives each part's median and 95th percentile per seat group, and the wire with each 32 KB part's ScenePart and
WebSocket headers. `tools/thin_cut_measure.sh --bytes-log` sets the log; `--match` gives it a fight past 16 monsters.

```sh
sh tools/thin_cut_measure.sh --build build_server --seats 30 --players 4 --aoi 1500 --seconds 150 --bytes-log \
  --match 3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7,8,9,10,11 \
  --env WOTM_PAST16=1 --env WOTM_MODS=<a mods folder with mods/_bigmap_dense as bigmap_dense>
```

The fight: 30 monsters (4 players, 26 AIs), the dense big CENTRAL (40 driving cars), 30 Hz, headless, the 128 MB `build_server`, every
other seat followed (`WOTM_THIN_SEATS`). A phone's view is any seat's frame: the copy draws the same frame whatever the screen, so the
chase seats stand for most phones. The first runs were before #587, with chase seats 5 to 16; the last one has seats 5 to 30.

## Results

Chase seats, area of interest 1500 (what production sets for big-map fights, `WOTM_THIN_AOI_BIGMAP=1500`), 29268 frames:

| part | packed median KB | packed p95 KB | Mbit/s (mean) | share |
|---|---|---|---|---|
| particles (systems and their RAM) | 20.0 | 33.1 | 4.87 | 53% |
| palettes (bones) | 13.2 | 16.1 | 2.98 | 32% |
| draw items | 3.0 | 4.1 | 0.72 | 8% |
| sprites (debris) | 0.3 | 8.4 | 0.45 | 5% |
| shadows, sounds, the rest | 0.8 | 1.1 | 0.19 | 2% |

The whole frame is 39.1 KB median and 55.8 KB p95: 9.35 Mbit/s mean, 9.63 median, 13.8 p95. Seat 1 and seats 2 to 4 (the copy's game
views) add bars and fades, about 1 Mbit/s, and have fewer particles. Frames sent alone (one every 300) are 68 KB median and add about
0.1 Mbit/s. The message framing is under 0.01 Mbit/s. The server never resends (TCP does); TCP, IP and TLS add about 4% on top.

| copy's switches | chase seats, Mbit/s mean / median / p95 |
|---|---|
| no area of interest | 12.19 / 12.12 / 15.94 |
| area of interest 1500 | 9.35 / 9.63 / 13.78 |
| 1500, quantized palettes (`WOTM_THIN_QPALETTE=1`) | 8.56 / 8.85 / 12.61 (palettes 2.98 to 1.86) |
| 800, quantized palettes | 4.86 / 4.57 / 9.53 (particles 2.88, palettes 1.16) |

The release check's 5.6 to 8.5 Mbit/s ran without an area of interest and with fewer monsters.

Quantized palettes need no wire level (every thin client reads both layouts); coord PR #46 turns them on with the big-map list. A
smaller area of interest is visible: objects past 800 units vanish.

**Particles as motion, measured and dropped.** A prototype sent each particle RAM range's positions as the residual from the particle's
last two positions and its velocities from the last one, planar, packed the same way (commit `96e42b21`, `WOTM_THIN_MOTIONPROTO`, kept
on the local branch `sightama/thin-wire-breakdown`, not merged). Chase seats (5 to 30, 37024 frames): particles 4.87 to 4.27 Mbit/s,
12% less; encode and decode 0.05 to 0.10 ms median a frame, 0.16 p95; every frame decoded back the same. It is under the 40% a wire
change must save, so it was not built. The particle part is mostly not positions and velocities: raw it is 147 KB median a frame, of
which positions and velocities are about 26 KB at 1600 particles (16 and 10 bytes each). The rest is the systems and the other RAM
ranges their drawing reads, sent as they are.

## Open

- The particle part by range kind (systems, positions, velocities, ages, packets, shared tables), how much of each is unchanged since
  the frame before and how much is the same for every seat: that names the next cut.
- Palettes as change from the frame before, measured on its own.
- A particles-only radius of 800 (monsters and buildings kept to 1500): a screenshot pair on a phone viewport for Lane to judge.
