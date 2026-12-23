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
Those runs also packed every other seat part by part (only the byte log does now), which costs the round trip time, not bytes:
the bytes a frame are the same.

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

**The particle part by range kind** (`WOTM_THIN_FXPARTS`, commit `c315a2f5` on the local branch `sightama/thin-wire-breakdown`, not
merged; chase seats 5 to 30, 26676 frames; each kind packed alone against its own the frame before; "unchanged": raw bytes equal to that
seat's frame before; "same as seat 1": equal to seat 1's frame of that instant):

| kind | Mbit/s (mean) | share | raw median KB | unchanged | same as seat 1 |
|---|---|---|---|---|---|
| positions | 2.64 | 54% | 26.1 | 23% | 34% |
| velocities | 1.04 | 21% | 15.8 | 54% | 34% |
| system fields (from uvI on, 928 bytes a system) | 0.42 | 8% | 40.3 | 9% | 37% |
| packets (0x400 bytes before pos) | 0.41 | 8% | 44.4 | 4% | 37% |
| shared tables (textures, matrices, dust inputs) | 0.26 | 5% | 6.1 | 47% | 99% |
| ages, color tables, previous view matrices, the systems' list and camera | 0.16 | 3% | 9.0 | | |

What is the same for every seat saves nothing per seat (each seat's stream is packed on its own); it only says the server could share
work.

**Particles as motion, measured and dropped.** A prototype sent each range's positions as the residual from the particle's last two
positions and its velocities from the last one, planar, packed the same way (`WOTM_THIN_MOTIONPROTO`, `native/wotm_fxmotion.hpp`,
commits `96e42b21` and `9488ce82` on the same local branch). Predicting only ranges whose particle count matched the frame before
gave 12% less (4.87 to 4.27 Mbit/s): emitting systems change their count every frame. Predicting each particle the frame before had
gave 20% less (4.70 to 3.77 Mbit/s, 0.93 Mbit/s a seat); encode 0.05 to 0.12 ms median a frame, decode 0.05 to 0.11; every frame
decoded back the same. A wire change must save 40% of the particle bytes or about 1.5 Mbit/s a seat, so it was not built.

**Particles the page could work out itself: no.** The only combination that reached the bar on paper was positions as motion, with the
velocities derived from the positions and the packets rebuilt by the page (about 2.0 Mbit/s, 43%). Read in the code, both fail:

- The drawing uses the game's velocities: a line's tail is the position less its velocity and the wind, through the previous view
  matrix (`wotm_fx.hpp` `lineVu`, checked against VU1 within 0.05 px); a stretched quad is oriented by its velocity (`forEachQuad`);
  and `vel.w` is not a velocity at all but the particle's place in its color table (`quadColor`, `lineVu`), which the positions do not
  hold. A velocity derived from two positions also misses the gravity the game adds after the move.
- The packet before pos is what each type's `*PacketBuild` writes in the game's `particlePrepDraw` on the copy: per-type headers
  (wake, arc, sprine), the sprite tables, the wind a line's tail uses. A thin page's game is stopped at the fight, so it has none of it.

So the particle part stays as it is.

**Palettes as change, measured and dropped.** With quantized palettes on (what a big-map world sends since coord #46), a chase seat
is 8.22 Mbit/s mean (8.17 median, 13.4 p95; 34710 frames), palettes 1.67 of it. A prototype sent each palette (keyed by the node of
its first item, which a reader finds again in the frame) as change from that seat's frames before: each bone's turn and scale against
the last frame, its translation against the last two, planar (`WOTM_THIN_PALPROTO`, `native/wotm_palmotion.hpp`, commit `668f84ca` on
the local branch `sightama/thin-wire-breakdown`). Palettes went from 1.67 to 1.33 Mbit/s, 0.34 less (seat 1 and seats 2 to 4: 0.35 and
0.39); planar alone, with no history, is 1.61. Encode 0.06 ms median a frame (0.10 p95), decode 0.04; every frame decoded back the
same. The bar was 0.75 Mbit/s less a seat on top of quantized palettes, so no wire level was designed: how a page would get back in
step after a skipped frame, a promotion or a rejoin, and what the extra whole frames would cost, stay unwritten.

## Open

- A particles-only radius of 800 (monsters and buildings kept to 1500): a screenshot pair on a phone viewport for Lane to judge.
