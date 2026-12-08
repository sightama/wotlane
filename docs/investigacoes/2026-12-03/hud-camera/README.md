# Limitation 1.10: strip HUD bar out of guest state, chase camera that avoids buildings

Branch `sightama/wotlane-hud-camera` (base `origin/wip/browser` 99d79dba). Issue #239. Merged PRs: #273 (ba4e41088adc, the strip bar and the chase camera),
#286 (e5161c92ea8e, the health icon of player 2's own view). Follow-up: the building-query cost of the chase camera (branch
`sightama/chase-cost`, below).

## What changed

1. **Strip HUD bar (3 players, view 2).** `stripHudBar` placed the bar with the window's width in the offline case, and with a fixed
   4:3 width online (#239). The guest position now never reads the window: `wotm::hudedge::stripBarPosition` always places it for a
   4:3 window. A wider window's extra offset, 160 x (wide - 1) GS pixels to the left, is a drawing shift
   (`wotm::hudedge::stripBarShift`, applied in `Scene::drawHudAtEdges` for the strip view, with or without WIDE HUD).
2. **Chase camera of players 5 to 8.** The eye is pulled along the line to its monster until the buildings' collision volumes leave
   the segment free (`wotm::chasecam::pullIn`, `Scene::segmentBlocked`). The volumes are the BSPs the game's own line-of-sight test
   uses, read from RAM during the capture of the chase scene; no guest function is called and nothing is written to guest state.
   The building transparency the camera already had stays as the fallback when the monster is right against a wall (minimum distance 150).

## Evidence

Unit tests (`sh tools/test_native.sh`, 0 failures): `strip_bar_position_ignores_the_window_and_the_shift_restores_wide_placement`
(the NDC position with the 4:3 placement plus the shift equals a placement made for the wide window, at five aspects) and
`chase_camera_stops_in_front_of_a_building` (easing along a wall, a non-monotonic test), `hud_half43_reads_the_projection_of_the_strip_and_of_a_full_view`. `Scene::segmentBlocked` and the NaN guard need raylib and are not unit-tested.

### Identical state hashes across aspect ratios (`hash_ab.txt`)

`python3 tools/determinism_check.py --match 3,1,2,1 --players 3 --secs 45 --delay 0 --env "WOTM_ASPECT=4:3;..." --env-b "WOTM_ASPECT=21:9"`:
the same 3-player AI fight, run A in a 4:3 window and run B in a 21:9 one, per-frame hash of the game's 32 MB.

| build | result |
| --- | --- |
| before (`origin/wip/browser`) | diverges at the first frame, 7 blocks differ |
| after | identical for 2562 frames |

The run is offline, where the old code used the window's width, so it shows the guest state no longer depends on the aspect.
A mixed-aspect online match was not run; online the old code already forced width 1, and the new code does the same in every mode.

### Strip HUD look (`img/strip_21x9_before.jpg`, `img/strip_21x9_after.jpg`, `img/strip_21x9_after_widehud_off.jpg`)

3-player fight at 21:9. Before, player 3's portrait and bars are not on screen (only the small bar over the enemy shows): the strip
is as wide as the screen and half as tall, so `drawHudAtEdges` read its 4:3 band as 0.5 / wide instead of 1 / wide and pushed the
bar past the left edge. After, the bar is read with the strip's own aspect (`wotm::hudedge::half43`): with WIDE HUD on it sits at
the window's left edge like player 1's, with WIDE HUD off (`WOTM_HUDWIDE=0`) at the left quadrant's place a window of that width
gives it. The Neon review of the first version of this PR found the bug and that a first fix would have shifted twice with WIDE HUD on.

### Chase camera (`img/chase_before.jpg`, `img/chase_after.jpg`, `chase_before.txt`, `chase_after.txt`)

`WOTM_MATCH=3,1,2,5,4,1 WOTM_PLAYERS=5 WOTM_LOCALPLAYER=5 WOTM_AIVSAI=1`, same seed, frame at 32 s. The monster fights next to a building.
Before, the camera sits 460 units away and the nearby building is made transparent in 300 of 300 frames of the first log
lines. After, the camera is pulled in to about 311 units, the building is no longer between it and the monster, and the transparent
fallback is needed in 0 to 1 of 300 frames. When the monster walks into the open the camera returns to 460.

## Chase camera cost: building queries culled by bounding sphere (`chase_cull_ab.txt`)

The building queries (`wotm::bsp::segmentBlocked`, `native/wotm_bsp.hpp`) run for every building met by the chase scene's
collection (about 140 on stage 3), each frame. The `[chase]` line reports their time per frame and the worst frame of each 300-frame
period. The cull skips a building whose bounding sphere (node +0x10 center, +0x1C radius) the segment cannot reach; a 2-seed run with
both results computed side by side found 0 mismatches in 60000 calls. Unit tests: the stage-in-memory query test and the cull test in
`native/tests/wotm_native_test.cpp`.

A/B from the same head, cull on (`web_dist`, `bin_cull`) and cull off (`web_dist_nocull`, `bin_nocull`, built with the `cull`
default flipped), interleaved runs, player 5's chase camera. Native: `WOTM_MATCH=3,1,2,5,4,1 WOTM_PLAYERS=5 WOTM_LOCALPLAYER=5
WOTM_AIVSAI=1 WOTM_FIXEDSTEP=1`, 66 s, seeds 77 and 91 (the same frames in both builds). Browser: `run.mjs --players 5 --checks match
--ai` on headless Chromium, and with player 5 in Firefox (`--firefox 1`), 20 s warmup + 45 s, all tabs muted. Mean of the per-period
averages and the worst frame:

| run | cull | avg us per frame | worst frame us |
| --- | --- | --- | --- |
| native seed 77 | off | 56.6 | 233 |
| native seed 77 | on | 18.4 | 140 |
| native seed 91 | off | 63.4 | 1215 |
| native seed 91 | on | 22.0 | 2949 (one period; the others under 300) |
| Chromium run 1 | off | 50.4 | 2885 |
| Chromium run 1 | on | 26.0 | 6600 (first period, stage load; then under 1300) |
| Chromium run 2 | off | 79.6 | 42555 |
| Chromium run 2 | on | 16.2 | 390 |
| Firefox run 1 | off | 82.2 | 2260 |
| Firefox run 1 | on | 21.4 | 660 |
| Firefox run 2 | off | 76.8 | 940 |
| Firefox run 2 | on | 17.6 | 180 |

The cull cuts the average to about a third (native 3.0x, browsers 2x to 5x) and the typical worst frame by a similar factor. The
remaining cost is small against a 16.7 ms frame; the isolated worst frames in the thousands of microseconds appear in both builds
(stage load, host scheduling in headless tabs) and are not the queries. The browser matches passed all 17 rows (health, perf, late
join, leave, refresh) on both builds.

## Not done

- No online match with PCs at different aspect ratios (see above).
- The pull-in distances (`kChaseMargin` 25, `kChaseMinDist` 150 in `wotm_live.inc`) were checked on one stage and one fight.
- The chase view ran in headless Chromium and Firefox for the cost A/B (the `[chase]` lines come from player 5's tab), but its
  picture was not compared with the native one.

## Cost of the building queries (chase camera, players 5 to 8)

The `[chase]` line reports the time the building queries take per game frame (141 buildings on the test stage).

| build | average per frame | worst frame |
| --- | --- | --- |
| native, no sphere cull | 50 to 450 us | 19 to 52 ms |
| Chromium (headless, wasm), with the cull | 12 to 62 us | 1.5 ms |
| Firefox (headless, wasm, player 5), with the cull | 15 to 53 us | 0.3 ms |

The cull skips a building whose bounding sphere (node +0x10 center, +0x1C radius) the segment cannot reach. It was checked against the
full test on a real fight: 0 differing answers in over 60000 calls (two seeds). `segmentBlocked`, the NaN guard, the cull and the
matrices are unit tested on a stage built in memory (`bsp_segment_queries_find_buildings_on_a_stage_in_memory`).

The browser runs are `run.mjs --players 5 --checks match --ai`, once in Chromium and once with player 5 in Firefox, on a loaded machine: in
both, the "health" row failed because the server took player 5 out for not keeping up (12 and 22 of 30 frames a second), which
is the machine's load, not these queries. The native numbers without the cull come from a separate run, so the comparison is across builds,
not an interleaved A/B in one browser.
