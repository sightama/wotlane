# Super map Phase 0, stream side: 32-seat mask, area of interest, sound per seat (2026-12-08)

Phase 0 item 3 of `docs/investigacoes/2026-12-07/super-map/README.md` (PR #367, Approach C1) and positioned sound for thin clients.
What exists now is in `docs/ONLINE.md` ("Wire versions", "Thin spectators", "Thin players") and `docs/passos/NATIVO.md`
(`WOTM_THIN_AOI`, `WOTM_THIN_SEATS`); this page is how it was measured.

## Bytes per frame per client

`tools/thin_cut_measure.sh` (default run: 8 and 16 seats, area of interest off and 1500 units, 90 s each): AI-only direct fights on
Central, `WOTM_SEED=7`, 30 Hz, headless and muted, every seat recorded from its own view as the server's copy records the seats thin
clients follow, and packed with zstd against that seat's frame before, as the server sends it. Seat 1 is the copy's own view (the game
view, culled to the camera by the game); the other seats are the game views 2 to 4 and the chase cameras of seats 5 to 16, whose scene
is collected whole. On the M1 Max, after the merge of #407:

| fight | area of interest | seat 1, packed | other seats, packed | other seats, raw |
|---|---|---|---|---|
| 8 seats | off | 17.0 KB (4.18 Mbit/s) | 20.7 KB (5.09 Mbit/s) | 170.3 KB |
| 8 seats | 1500 | 13.5 KB (3.32 Mbit/s) | 11.1 KB (2.73 Mbit/s) | 99.7 KB |
| 16 seats | off | 18.6 KB (4.57 Mbit/s) | 23.5 KB (5.78 Mbit/s) | 205.0 KB |
| 16 seats | 1500 | 15.4 KB (3.78 Mbit/s) | 12.6 KB (3.10 Mbit/s) | 121.4 KB |

Mbit/s at 30 frames a second. No frame of the round trip came back different. The cut is about half for the chase seats (46% at 8
seats, 46% at 16) and a fifth for seat 1, whose frame the game already culls to its view. PR #315's model predicted 3.7 Mbit/s with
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
- Now: volume off by 0.1 to 2.3 of 1024 on average per 300 frames (at most 69), pan by 0.2 to 2.3 degrees (rarely up to 180, a sound
  a few units from the listener as it moves). What remains is the movement within the game's update.

## Browser proofs

`tools/browser_mp_test/server_copy.mjs --thin` (one Chromium member, AI bots, the copy on this Mac, a phone-sized thin page):
- Firefox thin page (`--thin-firefox`), area of interest off and 1500: every check passes, seats 1, 2 and 5 drawn, the copy's sounds
  heard (the audio probe, muted) and placed per seat, the area of interest line present.
- Chrome thin page (`--browser chrome`, headless), area of interest off and 1500: every check passes, the page at 29 to 35 frames a
  second.
- Playwright's bundled headless Chromium as the thin page: it draws the copy's frames, plays its sounds and draws seat 5, but at 3 to
  4 frames a second (software GL in headless Chromium on a loaded Mac, load 8 to 26), so the checks that wait for a rate (seat 2 within
  25 s, kept drawing to the end) fail. The same page in the installed Chrome passes them.
- 16 seats on the server clock (`--clock --server-arg=--players --server-arg=16`): with the bundled Chromium page the copy drew seats
  2 to 4 and the chase seats (263 chase views collected) and the page drew seat 5, but at 3 to 4 frames a second it did not reach seat
  13 within the check's 30 s, and the copy fell behind once (load 20 to 26). With Chrome the copy stopped twice after "fight intro
  skipped", before its hash of frame 31: the server clock started before the members drew frame 0 (a software-GL page blocks seconds
  on its first draw), which #422 fixes; the runs without the stall passed every check, seat 13 included.
- Screenshots: `runtime/proofs2/<run>/thin_seat*.png` (outside the repo).
