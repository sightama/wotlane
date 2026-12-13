# The headless copy's frame at 8 and 16 monsters: profile and the first win (2026-12-06)

The plan runs the game on the server (the headless copy, #310/#311) and aims at 16 monsters. This profiles the headless game at 8
and 16 monsters and takes the biggest bit-exact win the profile shows.

## Method

- Build: `wip/browser` at 8035e568 with `docs/investigacoes/2026-12-05/scale-measurements/measure.patch` applied for the run only (its
  scene-bytes hunks no longer apply after the drawing split of #320 and are left out; profiling does not need them). Never committed.
- `tools/sample_game.sh` (macOS `sample`, 25 s after the fight is under way) on the headless game (`WOTM_HEADLESS=1`), unpaced, AI on
  every seat, 30 Hz step, Central:
  - 8 monsters: `--match 3,1,2,4,5,7,8,9,1`;
  - 16 monsters: `--match 3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7,1 WOTM_SCALE16=1 WOTM_PLAYERS=4`.
- Shares are of the game thread's busy samples (`tools/sample_top.py`).
- Both configurations walk 4 views a frame (`WOTM_FIELDLOG`'s `views=4`), and so does an 8-player world fight's copy
  (`tools/headless_cost.sh`, `WOTM_PLAYERS=8`).

## Where the headless frame goes (before)

| inclusive, % of the game thread | 8 monsters | 16 monsters |
|---|---|---|
| `hier` (the hierarchy walk, 4 views) | 22 | 43 |
| the sound engine (`wotmSoundFrame`) | 21 | 12 |
| `executeVU0Microprogram` (inside the walk mostly) | 11 | 19 |
| `TheGame::Update` and `Update2` (game logic, collision) | about 40 | about 26 |
| dispatch overhead (`dispatchGuestBranch` self, `checkpointDue`, `lookupFunction`) | about 6 | about 6 |

Top self times at 8 monsters: `snd::Engine::render` 12.2%, `hierTraverseAsm` 5.5%, `snd::Adsr::run` 4.3%, `snd::VoiceState::refill`
3.6%, VU0 program `0x1a8` 3.2%, `dispatchGuestBranch` 3.2%, `hdSphereVsPolyCollis` 2.7%. At 16: `hierTraverseAsm` 10.9%, `render`
6.2%, VU0 `0x1a8` 6.1%, `dispatchGuestBranch` 2.8%, `checkpointDue` 2.4%.

## The win: a frame no one hears is not mixed

The sound engine is game state in a fixed-step match (the game polls whether a sound still plays), so it advances on the game thread
every frame (`wotmSoundFrame`). A frame no one hears (every frame of the headless copy, a rollback's redone frame, a drop-in
catch-up) mixed its samples all the same and threw them away. Now such a frame advances each voice exactly as mixing does (the
samples taken in, the pitch counter, the envelope, the end) without the interpolation and the volume, and runs each voice through
the whole stretch between two engine ticks in turn instead of all of them sample by sample (voices only start, stop or change at a
tick). The engine state is the same bytes (unit test `sound_engine_unheard_frames_reach_the_same_state`).

Timed with `WOTM_SIMAB=snd` (old arm: the unheard frames mixed anyway), interleaved every frame in one run, game-thread CPU:

| | old -> new, ms per frame | saved |
|---|---|---|
| headless, 8 monsters, 30 Hz | 5.824 -> 5.088 | 0.74 ms (se 0.014), 12.7% |
| headless, 16 monsters, 30 Hz | 13.861 -> 12.945 | 0.92 ms (se 0.036), 6.6% |
| windowed 1 vs 1, synctest 2 back, redone frames | 2.609 -> 2.513 | 0.10 ms, 3.7% |

The interpolation alone (without the voice-by-voice loop) saved 0.33 and 0.40 ms. SIMAB's window had to move before
`wotm_sync::frame` to see this at all: it used to start after the frame boundary's sound and hash.

Browsers (redone frames of a synctest, 2 back, 4 minutes, wall clock, the same `WOTM_SIMAB=snd`):

| redone frame, old -> new | 1 vs 1 | 8 monsters, 30 Hz |
|---|---|---|
| Chrome | 3.609 -> 3.455 ms (-4.3%) | 8.438 -> 7.946 ms (-5.8%) |
| Chromium (bundled) | 3.651 -> 3.510 ms (-3.9%) | 8.579 -> 8.014 ms (-6.6%) |
| Firefox (bundled) | 7.389 -> 7.213 ms (-2.4%) | 14.312 -> 13.677 ms (-4.4%) |

Bit-exactness: native and wasm unit tests; native synctest 1 vs 1 11,400 checks and 8 monsters 5,100, 0 mismatches;
`tools/headless_check.sh` (headless against windowed, 8 monsters): identical on all 2,611 compared frames; browser synctests 0 mismatches
(Chrome 12,600 and 4,500 checks, Chromium 12,900 and 4,500, Firefox 6,600 and 3,300); desync matrix (`desync.mjs --cases 3,4,8
--scenarios baseline,pause --firefox 1`): 4 PASS, 2 OVERLOAD (the 8-player lobby on a loaded host, inconclusive), no state difference.

## What is left, by the profile

- **The walk (43% at 16 monsters).** It runs once per view and pass, 4 views even in an 8-player world fight's copy. Skipping the
  views the copy does not need would change RAM the state hash covers (the members walk 4 views too), so it is not bit-exact as the
  state is defined today. Making the walk itself faster was tried before (`docs/investigacoes/2026-12-01/sim-speed/README.md`,
  section 1: guest registers in host registers, no gain). Inside it: `hierTraverseAsm` 23.5%, VU0 programs about 25%,
  `pktAddVu1ObjAsm` 4.3% (the VU1 packets nobody draws natively; risky, item G3 of `723b110:docs/investigacoes/2026-10-23/performance_vistas.md`).
- **The rest of the sound (about 7% at 8 monsters after the change):** the envelope (`Adsr::run`) and the ADPCM decode per sample.
- **Dispatch overhead, about 6%:** `dispatchGuestBranch` looks a function up twice (`hasFunction`, then `lookupFunction`), writes a
  `thread_local` debug ring on every call (`pushDispatchPc`: `_tlv_get_addr` 0.7 to 0.9% on macOS, cheap on Linux), and every
  checkpoint does a map lookup for `GIF_STAT` in `advanceEeTimers`. Each piece is 0.4 to 2%; together perhaps 1.5% on macOS, under
  1% on Linux. All in the PS2Recomp seam. Tried and left out:
  - One table lookup instead of two in `dispatchGuestBranch` (exact by construction: the same table, and the same history entry
    recorded). State identical to the old build on all 4,679 compared frames. Timed against it in 3 interleaved rounds of
    `tools/headless_cost.sh` (8 monsters, ms of process CPU per frame): 8.27 vs 8.23, 7.72 vs 7.34, 7.59 vs 7.52. Pairs swing by up
    to 0.4 ms with the machine's load, and the profile predicts about 0.03 ms, so no gain can be shown.
  - A cached pointer to `GIF_STAT`'s map entry, reset when the map is cleared. It saves about 0.1 ms, but a missed reset would leave
    a dangling pointer that a unit test cannot catch (the new entry usually reuses the old address: a test of it passes with the
    reset removed). Not worth that risk.
  - The `thread_local` ring costs only on macOS; the server runs Linux, where it is a plain offset from the thread pointer.
- **The VU0 wrapper's copies (about 3.5% at 16):** they go only if the generated programs read and write the EE context directly
  (`docs/investigacoes/2026-12-01/sim-speed/README.md`, "Next").

## The second win: an unheard frame's voices advance in stretches

Profile after the first win (`wip/browser` at 87e84321, the same method): the unheard sound is still 7.4% of the headless game thread
at 8 monsters and 6.1% at 16. Of that, decoding ADPCM blocks is only 16%; the rest is the per-sample loop (`renderFrames<false>` self
51%, `refill`'s check per sample 31%), which moves the FIFO, the pitch counter and the envelope one sample at a time.

Now each voice runs a stretch at once (`wotm::snd::advanceUnheard`): while the FIFO holds 8 or more samples (a sample takes at most 4),
the FIFO position and the pitch counter move in one step; the envelope jumps over the samples where only its counter moves
(`Adsr::runMany`), stopping at the sample where its level, phase or the voice's end changes. Decoding, level and phase changes and
the end still go sample by sample. The engine state is the same bytes: unit tests `sound_engine_unheard_frames_reach_the_same_state`
(the per-sample path added as a fifth run) and `sound_envelope_many_samples_at_once_match_one_at_a_time` (20,000 random envelopes
against `run()`), and `sound_voice_unheard_stretches_match_one_sample_at_a_time` (30,000 random voices, voice and history ring
byte for byte against per-sample `run<false>`). An envelope jump one sample too far fails the first two; the FIFO and pitch-counter
stretch one sample too long when the room divides by the step (`(room + step) / step`) fails only the third.

Timed with `WOTM_SIMAB=sndstep` (old arm: one sample at a time), interleaved every frame in one run, game-thread CPU:

| | old -> new, ms per frame | saved |
|---|---|---|
| headless, 8 monsters, 30 Hz | 4.472 -> 3.905 | 0.57 ms (se 0.012), 12.7% |
| headless, 16 monsters, 30 Hz | 14.481 -> 13.787 | 0.69 ms (se 0.048), 4.8% |
| windowed 1 vs 1, synctest 2 back, redone frames | 2.648 -> 2.565 | 0.08 ms, 3.1% |

A heard frame (the windowed played frames) is unchanged, as expected: 3.064 vs 3.075 ms, difference 0.011 ms (se 0.047).

Browsers (redone frames of a synctest, 2 back, 4 minutes, wall clock, the same `WOTM_SIMAB=sndstep`):

| redone frame, old -> new | 1 vs 1 | 8 monsters, 30 Hz |
|---|---|---|
| Chrome | 3.076 -> 2.974 ms (-3.3%) | 7.154 -> 6.721 ms (-6.1%) |
| Firefox | 5.352 -> 5.274 ms (-1.5%) | 11.167 -> 10.782 ms (-3.4%) |

Bit-exactness: native unit tests; `tools/determinism_check.py` (headless 8 monsters, run B alternating old and new every frame):
identical on all 2,779 compared frames; native synctest 1 vs 1 8,400 checks and 8 monsters 3,900, 0 mismatches;
`tools/headless_check.sh` (headless against windowed, 8 monsters): identical on all 1,741 compared frames; browser synctests 0
mismatches (Chrome 13,800 and 4,500 checks, Firefox 7,800 and 4,200). Still owed: the 8-player desync matrix, skipped while this Mac
is overloaded (it was inconclusive from overload last time).

## Tried and left out: VU0 programs on the context's registers

Profile after the second win (`wip/browser` at 87e84321, the same method): the VU0 wrapper (`copyVu0RegistersToState`, the copy back
in `executeVU0Microprogram`, the lookup) was 2.2% of the headless game thread at 8 monsters and 4.3% at 16. The walk itself showed no
bit-exact candidate: its own recompiled code gained nothing with host registers (`docs/investigacoes/2026-12-01/sim-speed/`), and the
VU1 packets and shadows it writes are game state. A timing-only bound for skipping the VU0 flag work was invalid: wrong flags change
what the culling program decides, so the arm with no flags did different (more) work and came out 0.4 to 0.5 ms slower.

What was built (branch `sightama/vu0-direct-ctx`, not merged): `tools/vu0native.py` emits each program as a template over its state,
and `executeVU0Microprogram` runs it on the EE context's own VU0 registers (`WotmVu0Regs`: vf, acc, i and the 16-bit vi in place,
mac, status and pc in and out, r normalized and broadcast, clip2, tpc and the VPU stop bits written back as the copy back does) instead
of copying them into a `VU1State` and back. `WOTM_SIMAB=regs` alternates the two every frame.

Same bits: `tools/vu0bench.sh --samples` (840 recorded calls on context-style registers against the `VU1State` run, native and wasm),
0 differ; `tools/determinism_check.py` (headless 8 monsters, run B alternating), identical on all 2,761 frames; native synctests with
`WOTM_SIMAB=regs` 3,300 and 3,300 checks, browser synctests (Chrome 12,600 and 4,500, Firefox 7,200 and 3,600), 0 mismatches;
`WOTM_VU0AB` (which runs the `VU1State` copy path) 11 million calls, 0 mismatches: the templated programs still match
`vu0exact`.

Speed, interleaved every frame (old: the copy; new: the context's registers):

| | old -> new, ms per frame | change |
|---|---|---|
| native headless, 8 monsters, 30 Hz | 5.319 -> 5.265 | -1.0% (se 0.021 ms) |
| native headless, 16 monsters, 30 Hz | 13.134 -> 13.002 | -1.0% (se 0.040 ms) |
| native windowed 1 vs 1, redone frames | 2.626 -> 2.598 | -1.1% |
| Chrome 1 vs 1, redone frames | 3.514 -> 3.549 | +1.0% |
| Chrome 8 monsters, redone frames | 7.477 -> 7.558 | +1.1% |
| Firefox 1 vs 1, redone frames | 6.048 -> 6.099 | +0.8% |
| Firefox 8 monsters, redone frames | 12.569 -> 12.770 | +1.6% |

About 1% faster natively (the server copy) and about 1% slower in both browsers (why wasm is slower was not measured), for a seam
in `executeVU0Microprogram` and a second instantiation of every program.
Left out: no gain that pays for it on the devices the slow frames come from.

## Parked: walking fewer views as a fight-wide setting

The idea: the number of views the game walks becomes a setting every peer and the server copy apply the same way (in the config
hash, set by the world for world fights), so it only has to be the same on every peer, not the same as today. World fights would
walk 1 view and show players 2 to N through the native chase camera. Parked by the coordinator on 2026-12-06: it changes gameplay,
which needs Lane and play testing, and the server copy already fits one C4D core at 8 monsters and at the 16-monster estimate.

What was measured (headless, Central, AI on every seat, 30 Hz step, this Mac):

1. **The walks of views 2 to 4 are game state, not only drawing.** An experiment build returned from `hier(v, ...)` at once for
   v >= 1 (`WOTM_WALKVIEWS=1`, never committed). Against a normal run with the same seed (`tools/determinism_check.py`,
   `tools/statediff.py --dumps`), the state differs from frame 1. The differing symbols include the game's random numbers
   (`gRand`, `seed`: the walk draws from them), `fx`, `Debris::m_debrisPool`, `AnimBlendPool::s_pool` and `g_cameraLosPoints`.
   Monster positions and health differ from frame 200 (monster 3 first), and all 8 differ by frame 1500.
2. **Game logic reads the views directly** (callers of `viewInFOV` and `viewGetNumViews` in the translated game):
   - `EnemyInfo::update` stores, for human players only (`m_playerNum == 1`), whether each enemy is inside that player's camera view
     (`Info + 0x24`, `viewInFOV(m_cameraView, ...)`). That flag feeds lock-on and target choice.
   - `PedGroup::update` returns early for a pedestrian group no view sees (`PedGroup::isVisible`), so pedestrians only move where a
     view looks.
   - `Debris::CullView` only sets `drawMe` (drawing), and the HUD's uses are presentation. `PadFlags::updateViewChanges` reads the
     view count.
3. **16 monsters need 4 players.** The game's slots are 4 players and 12 AIs (`WOTM_MATCH` refuses 16 monsters with 1 player: "at
   most 13 (16 needs 4 players)"). So players 2 to 4 cannot move onto the pad-driven AI path that seats 5 to 8 use. Walking 1 view
   at 16 would take their own walk away from players 2 to 4.
4. **A possible correctness problem, not proven.** In the 1-view run, monster 7 stayed at its spawn point on a roof
   (1216.6, -52.4, 576.1) from frame 200 to 3500 while its health dropped from 168 to 152, as if a monster no walked view sees stops
   updating. In the normal run it had moved off that spot by frame 600. But in the normal run seat 5 never moved either (most likely a
   pad-driven seat with no input), so this needs a dedicated check: does an off-view monster's animation, collision and AI keep
   updating with 1 view.

**What it would save:** at 8 monsters, a fight with 1 player and 7 AIs (1 view) costs 5.60 and 5.84 ms of headless process CPU per
frame against 8.40 and 8.37 ms with 8 players (4 views): about 2.7 ms, 32% (`tools/headless_cost.sh`, two interleaved rounds). At 16
monsters the walk is 43% of about 14.5 ms (4 views; 1 view cannot be measured there without changing the engine's slots).

Before building it: the validation spike in point 4, then a play test with Lane (lock-on for players 2 to N, pedestrians near them).
