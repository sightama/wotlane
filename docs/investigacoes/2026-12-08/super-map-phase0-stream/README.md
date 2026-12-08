# Super map Phase 0, stream side: 32-seat mask, area of interest, sound per seat (2026-12-08)

Phase 0 item 3 of `docs/investigacoes/2026-12-07/super-map/README.md` (PR #367, Approach C1) and positioned sound for thin clients.
What exists now is in `docs/ONLINE.md` ("Wire versions", "Thin spectators", "Thin players") and `docs/passos/NATIVO.md`
(`WOTM_THIN_AOI`, `WOTM_THIN_SEATS`); this page is how it was measured.

## Bytes per frame per client

`tools/thin_cut_measure.sh` (default run: 8 and 16 seats, area of interest off and 1500 units, 90 s each): AI-only direct fights on
Central, `WOTM_SEED=7`, 30 Hz, headless and muted, every seat recorded from its own view as the server's copy records the seats thin
clients follow, and packed with zstd against that seat's frame before, as the server sends it. Seat 1 is the copy's own view (the game
view, culled to the camera by the game); the other seats are the game views 2 to 4 and the chase cameras of seats 5 to 16, whose scene
is culled by the chase camera's own view (Phase 0 render). On the M1 Max, after the review fixes and the merge of #422:

| fight | area of interest | seat 1, packed | other seats, packed | other seats, raw |
|---|---|---|---|---|
| 8 seats | off | 16.7 KB (4.10 Mbit/s) | 19.3 KB (4.74 Mbit/s) | 155.6 KB |
| 8 seats | 1500 | 13.8 KB (3.39 Mbit/s) | 10.9 KB (2.68 Mbit/s) | 91.3 KB |
| 16 seats | off | 18.9 KB (4.64 Mbit/s) | 22.6 KB (5.55 Mbit/s) | 188.9 KB |
| 16 seats | 1500 | 16.3 KB (4.01 Mbit/s) | 12.2 KB (3.00 Mbit/s) | 107.0 KB |

Mbit/s at 30 frames a second. No frame of the round trip came back different. The cut is about 45% for the chase seats (44% at 8
seats, 46% at 16) and a sixth for seat 1, whose frame the game already culls to its view. Before Phase 0 render's chase culling the
chase seats were 20.7 and 23.5 KB without the area of interest and 11.1 and 12.6 KB with it. PR #315's model predicted 3.7 Mbit/s with
area of interest at 8 monsters (600 / 1500 units, from the monster, with a far band every 4th frame); here it is 2.7 to 3.3 with one
radius of 1500 from the camera and no far band (a thin client draws only what a frame carries, so a far band every 4th frame would
blink). A first run before the merge gave the same within 0.5 KB.

The area of interest leaves the stage's own items in (items of no `_cs`): a terrain piece's matrix need not sit near the ground it
covers, so a cut by translation could drop the ground under the camera. Approach C1 has clients hold the static map once anyway.

## Sound for each seat

The game mixes every sound for all the cameras in the game's player slots at once (`calcDualMonoMixVolPan`): with one player it is
that player's listener, with several the loudest per ear, so in a world fight every PC (and the copy) plays the same mix. In the 8
and 16-seat runs `TheGame::m_numMonsters` is 4, and no sound is a single listener's ("0 set by the game with one player"). A thin
client now hears each placed sound mixed for its own seat with the game's single-listener formula (`wotm_soundstream.hpp`).

Checked against the game with one player (`--players 1`, 8 monsters, 90 s): seat 1's placement against the game's own mix, in the
frame the game set each sound.
- Comparing every frame at first counted a sound's later frames, while the game keeps the mix it started with: 20 to 30% the same.
- Compared in the frame it is set: 84% exact. The misses were fading sounds (the game sets a scaled volume each frame after placing a
  sound: 702, 664, 626...; the sound stayed placed and played at full volume) and a monster's own sounds (placed exactly at the
  monster, pan 0, then the frame moves the monster a few units and the pan came out anywhere). Fixed: a call that sets a volume or pan
  without passing on a placement unplaces the sound, and a sound within 32 units of the listener's monster is in the middle.
- A listener from the frame before was tried as well (the game mixes during its update): worse, 41% exact. The listener at the
  frame's capture matches the game for sounds set late in the update, which is most of them.
- Then: volume off by 0.1 to 2.3 of 1024 on average per 300 frames (at most 69), pan by 0.2 to 2.3 degrees (rarely up to 180, a sound
  a few units from the listener as it moves). What remains is the movement within the game's update.
- After the review fixes (a placement ends at the first call off it), on a 90 s run: 1306 of 1918 exact, volume off by 1.0 of 1024 on
  average (at most 16), pan by 1.9 degrees (at most 18).

## Browser proofs

`tools/browser_mp_test/server_copy.mjs --thin` (one Chromium member, AI bots, the copy on this Mac, a phone-sized thin page):
- Firefox thin page (`--thin-firefox`), area of interest off and 1500: every check passes, seats 1, 2 and 5 drawn, the copy's sounds
  heard (the audio probe, muted) and placed per seat, the area of interest line present.
- Chrome thin page (`--browser chrome`, headless), area of interest off and 1500: every check passes, the page at 29 to 35 frames a
  second.
- Playwright's bundled headless Chromium as the thin page: it draws the copy's frames, plays its sounds and draws seat 5, but at 3 to
  4 frames a second (software GL in headless Chromium on a loaded Mac, load 8 to 26), so the checks that wait for a rate (seat 2 within
  25 s, kept drawing to the end) fail. The same page in the installed Chrome passes them.
- 16 seats on the server clock (`--clock --server-arg=--players --server-arg=16`), before the review fixes and #422: with the bundled
  Chromium page the copy drew seats 2 to 4 and the chase seats and the page drew seat 5, but at 3 to 4 frames a second it did not reach
  seat 13 within the check's 30 s. With Chrome the copy twice stopped after "fight intro skipped", before its hash of frame 31: the
  server clock started before the members drew frame 0 (a software-GL page blocks seconds on its first draw), which #422 fixes; the
  Chrome run without the stall passed every check, seat 13 included.
- After the review fixes and #422 (Chrome thin page):
  - Firefox and Chrome, 8 seats, area of interest 1500: every check passes.
  - 16 seats in lockstep (load 42): every check passes, seat 13 included.
  - On the server clock no run stalled at frame 31 any more, but the copy fell behind the members and the server took it out: 16
    seats at frames 927 (load 22, at a round's end) and 127 (load 29), 8 seats at frame 159 (load 25 to 36). Its hash wait grew from
    0.4 s to 3 to 4.5 s before the 5 s limit. Nothing in this PR is on the server clock's path, and the same runs in lockstep pass;
    not yet run on wip/browser alone at the same load.
- Screenshots: `runtime/proofs2/<run>/thin_seat*.png` (outside the repo).
