# Sound engine state as plain data, and the browser's sound on an AudioWorklet (2026-12-03)

Limitations 2.5 (host state outside guest RAM: the native sound engine) and 4.4 (audio on the deprecated ScriptProcessorNode, mixed on
the game thread). Branch `sightama/sound-flat-state`.

## What was asked and what was done

| ask | result |
|---|---|
| (a) engine state flat plain data that snapshots and restores exactly, including a bank change during a prediction | `EngineState` in `native/wotm_snd.hpp`: fixed tables, no pointers, no padding (a `static_assert` checks it). A restore brings back banks the game unloaded since the snapshot (kept 128 frames). The "sound bank changed" lockstep point is gone. |
| (b) mixing in an AudioWorklet fed by the game thread, `isPlaying` and `getTick` from the deterministic state | The game thread still mixes (it must: the game polls the engine, and the engine's answers are the deterministic state). It writes into a ring in the wasm memory and `web/snd_worklet.js` plays it on the audio thread. The mixing itself did not move, see "Why the mixing stays". |

## Before and after

### The state

| | before | after |
|---|---|---|
| shape | `shared_ptr<Voice>`, polymorphic sounds in a `std::map`, children as `unique_ptr`, grain choices written into the bank | `EngineState`, 128 sounds and 128 voices (8 sounds and 24 voices of them are the port's own and never saved), 74 KB, free slots all zero |
| snapshot | a hand-written serializer that rebuilt objects | the state's bytes plus the streams' shared samples; equal states are equal bytes |
| a bank loaded or unloaded during a prediction | lockstep point; a wrong prediction from before it stopped the match | not a barrier; the snapshot names the banks it had, the engine keeps the ones the game unloaded for 128 frames |
| the port's own banks (pause panel, narrator cry) | took handles from the game's counter | handles outside the game's counter (`0x40000000` up), left loaded by a restore |

Nothing about the sound changed (the script, `native/sndgolden.cpp`, is the one at this commit run against the engine of `origin/wip/browser`): `native/sndgolden.cpp` plays a fixed script (every sound of every bank in `disc/SND`, with parameter
changes, a pause and a stop, and three streams) frame by frame and hashes every mixed sample. With tables large enough that nothing is
refused, the hashes of the new engine are identical to the old engine's on all 47 banks and 3 streams (`golden.txt` is the old
engine's output). With the shipped tables, the two 96-sound ambient banks (`GENAMB_S`, `GENAM_LS`) differ because that script starts all
96 of their looping sounds, more than the table holds; a real fight never does.

The whole snapshot of a 1 vs 1 fight went from 39.7 to 39.8 MB; save and restore of the engine stay inside the 0.3 ms the synctest measures for the whole state.

How full the tables get: a 1 vs 1 fight (`tools/synctest.sh`) peaked at 36 sounds and 55 voices, none refused (the engine logs
`[snd] tables:` every 1800 frames). The tables are 128 and 128.

### The browser's sound

(browser numbers: see "Browser" below)

## Why the mixing stays on the game thread

The game asks whether a sound is still playing and for the tick count, and each answer must be the same on every PC. A sound ends when
its voice reaches the end of its samples or its envelope reaches zero, which takes the voice's whole per-sample state (ADPCM position,
history, envelope). Moving the mixing to the audio thread means either an audio thread that must agree sample for sample with the game
thread (it cannot: it runs at the device's pace), or the game thread keeping every voice's timing and the worklet repeating the decode
on its own copy, with a resync after every rollback. The mixing's cost is about 0.1 ms per game frame (the golden script's 11,000
frames of up to 50 voices take 1.4 s). Duplicating the decode saves at most half of that, so it is not worth the second copy of the
state. What the worklet does remove is the audio callback on the browser's main thread (the page's `au_gaps` counter counted its late
callbacks) and the deprecated API.

## Tests and checks

- Unit tests (`native/tests/wotm_native_test.cpp`): 3001 checks, 0 failures. New: a snapshot comes back across a bank change (the engine
  unloads a bank and loads another, then the snapshot is restored and the same calls give the same handles, ticks and samples), a
  snapshot of a forgotten bank is refused and changes nothing, the port's own banks stay loaded, full tables refuse the same way every
  time, a bank that stays loaded does not block loads after the handle counter wraps.
- `web/snd_worklet.test.mjs` (7 tests: head start, order, underrun, lapped ring, counter wrap, gain, reports) and a `diag.test.mjs` test
  for the worklet's counters.
- Native synctest across a bank change: `sh tools/synctest.sh --back 3 --seconds 90 WOTM_SND_BANKCHURN=400`. At frame 400 the engine
  loads one more copy of the bank the game loaded last and unloads it 3 frames later; every frame goes 3 back and is redone. 5100 checks,
  0 mismatches. (A first run showed 150 mismatches per 300 checks: the test hook forgot its bank after the first unload, so a redone
  frame did not unload it. The engine was right; the hook was fixed.)
- Network rollback across a bank change: `python3 tools/net_checks.py --only rollback_bank_change` (two native PCs behind a 60 ms round
  trip, every prediction wrong, window 3, the same bank churn at frame 300): identical state for 2103 frames, 140 to 190 rollbacks per
  300 frames, the bank loaded again in each redo.

## Browser

All runs headless Chrome (software GL), muted, one game per browser, other workers' jobs sharing the Mac, so the counts are rough.
`tools/browser_mp_test/audio_glitches.mjs` runs the before build (`runtime/web_dist_before`: the build deployed on 2026-12-02, raylib's
ScriptProcessorNode) and the after build interleaved (A B A B A B), 30 s of an AI vs AI 1 vs 1 fight per run after 40 s of warmup.

| case (3 runs of 30 s each) | before: late callbacks (ScriptProcessor) | after: underruns counted on the audio thread (worklet) |
|---|---|---|
| main thread blocked 30 ms every 250 ms (a loaded device) | 38, 28, 25 = 91 | 0, 0, 0 = 0 |
| nothing blocked | 0, 0, 0 = 0 | 0, 0, 0 = 0 |
| fixed step 60 Hz (an online match's path), after only, 1 run | | 2 (one game frame over 100 ms in it) |

The two columns count different things: the before column counts callbacks later than 1.5 buffers (the page's `au_gaps`), the after
column every time the worklet ran out of frames, which is stricter. The worklet build is on its final form here (the engine's own output
thread offline, 50 ms before it plays, 100 ms queued). In these runs the game waited more than 100 ms for a frame 27 times in one idle
run and 36 times in one stalled run, and the offline worklet did not run dry once: the sound no longer depends on the game's frames,
which is what the previous version's idle dropouts did (section below). Online the sound is mixed by the game thread, so a game frame
over 100 ms still costs a dropout there (the fixed-step run). These numbers do not show an audible difference (muted, nobody listened).
The offline sound plays about 100 ms behind the game, as it did through raylib's buffers.

The game thread's own cost of the mixing was not measured in the browser: it is the same code, 0.1 ms per frame in the offline bench.

Browser synctest across a bank change (`node tools/browser_mp_test/synctest.mjs --browser chrome --back 3 --minutes 2 --env
WOTM_SND_BANKCHURN=400`, fixed step, 3 frames back at every frame): 3300 checks, 0 mismatches. Native: 4500 checks, 0 mismatches.
`net_checks.py --only rollback_bank_change`: identical for 2031 frames. Unit tests 3031 checks, 0 failures; `node --test web/` all pass.

### Why the idle case ran dry more often than the ScriptProcessor (root cause)

In the first worklet version the offline sound was produced by the game thread, once per presented frame. The game runs on a worker
thread, and a frame that takes longer than the ring holds (100 ms queued) leaves the worklet with nothing to play. raylib's
ScriptProcessorNode was filled by the page's main thread, which does not wait for the game's frames, so a slow game frame never starved it.
Measured on that build (`web_dist_prethread`, nothing blocked, 4 runs of 30 s, `audio_glitches.mjs` now also times the game's frames):

| run | worklet underruns | longest wait for a game frame | game frames later than 100 ms |
|---|---|---|---|
| 1 | 0 | 57 ms | 0 |
| 2 | 4 | 229 ms | 4 |
| 3 | 7 | 196 ms | 8 |
| 4 | 54 | 651 ms | 58 |

The underruns follow the game's slow frames one for one (the headless runs share the Mac with other builds and draw in software, so
frames over 100 ms happen). The fix is not a larger cushion: offline there is nothing deterministic to protect, so the engine now mixes
for the worklet on a thread of its own (`Engine::startOutputThread`, unit test
`sound_engine_output_thread_keeps_the_sink_fed_while_the_game_thread_is_idle`), as the page's main thread did for raylib. In an online
match the sound is mixed one frame at a time by the game thread, as it must be (the engine's state is the game's), so a game frame
that runs long still runs the sound dry there; the ScriptProcessor build had the same dependency on that path.

## Review of #271 (Neon high) and what changed

| finding | change |
|---|---|
| duplicate bank handles in a snapshot erase the wrong retired bank; an envelope shift past 31 is undefined; no version header | the state starts with a tag and its size; duplicate or out-of-range bank handles, an envelope shift over 31 and steps out of range are refused (`sound_engine_refuses_snapshots_it_cannot_run`) |
| skipping `InitAudioDevice` silences the narrator and leaves no fallback when the worklet fails | `InitAudioDevice` always runs (the seam patch is back to the base); the page sets a status word in the ring and the engine falls back to raylib's stream when the worklet fails or the context is not 48 kHz; the AudioContext is made on the main thread (the game runs on a worker, which has no AudioContext: that was the first browser run's silence) |
| `Lfo` random draws in one expression | two statements, left first (the order the golden hashes were made with) |
| local volume and mono baked into the shared state | mono is part of the state; the saved state records this PC's volume, and a restore sets the voices to the volume now when it differs |
| the port's own sounds change the game's handles, random draws and free SRAM | their own handle count and random generator (both in the saved state); `sramFree` counts the game's banks only |
| the ring writer never checks the reader; torn reads; sample rate; a suspended context stalls the offline pump; state reported `running` while suspended | the worklet drops a quantum when the writer lapped the ring during its read; a context that is not 48 kHz uses raylib; the offline pump generates the time that passed (a suspended context no longer freezes the sounds) plus enough to stay ahead; the state follows `ctx.state`; the unlock resumes any state but running |
| `frames_` counts redone frames | only frames the game plays count |
| allocation per restore and per frame | the frame buffer and the restore buffer are kept |
| tests | hostile snapshots, the port's own sounds, volume restore, mono output, a torn read; the golden script rolls back streams; the dead gain message is gone |

### Second round (fix check)

| finding | change |
|---|---|
| the port's own sounds occupy the saved tables, so a peer without that bank rejects a drop-in snapshot | the last 8 sounds and 24 voices are the port's own, their list is outside the state, and a snapshot is saved without them and restored around them (they keep playing); a snapshot that names a port bank or holds a port sound is refused (`sound_engine_snapshot_leaves_out_the_ports_own_sounds`) |
| voices' volumes and the saved volume percents in the snapshot differ between players | the voices' left and right volumes are not in the state (they are made from the state and this PC's volume, and again after a restore); a voice the game killed carries a flag instead of a zero volume (`sound_engine_snapshot_is_the_same_bytes_at_any_volume`) |
| the ring writer never checks the reader; the torn-read check races | the writer never writes over frames the worklet has not read (the new frames are dropped when the ring is full) and the worklet skips stale sound when it comes back, so it never reads a frame while it is written (`web_ring_never_writes_over_frames_that_were_not_read`, the stale-ring worklet test) |
| a 50 ms head start adds latency online | the head start is 1024 frames (21 ms) online and 2400 (50 ms) offline; the first online run with 1024 had 2 underruns in 30 s and with 2400 one, no difference to tell apart from the machine's noise, so the smaller delay wins |
| allocation per restore | the visit of the state and the stream blobs allocate nothing |

Not changed: raylib's ScriptProcessorNode still exists, idle, because raylib's audio device is opened for the narrator; a lazy
`InitAudioDevice` would remove it. Not changed: the per-restore `std::vector` of stream blobs (a few entries).

### Final check (LGTM with minors)

| finding | change |
|---|---|
| `startSoundSystem` read `WOTM_FIXEDSTEP` with `!getenv` while `wotmSndInstall` used `e && *e`: `WOTM_FIXEDSTEP=''` locked nothing and started no thread, silence | `startSoundSystem` asks the engine (`frameLocked()`), the one place that reads the variable |
| `useFallback` can run on the output thread, which then spins idle | the thread's loop ends when the sink is gone (`sound_engine_output_thread_ends_when_the_sink_fails`) |
| `tickCount()` and `masterVolume()` read the state without the lock | both take it (`m_` is `mutable`) |
| the output-thread test's `CHECK(seconds > 0)` was a no-op | it bounds how far the thread runs ahead: the time that went by plus a head start per fill |
| CI's web job aborted in the first test that starts `std::thread` (`Aborted()` under node) | the wasm test build has `-pthread` and a thread pool, as the game build does |

After these: unit tests 3033 checks (3031 under wasm), 0 failures; synctest across the bank change 4500 checks native and 3300 in headless Chrome, 0 mismatches.

## Not done

- The mixing stays on the game thread (above).
- The online path's ring holds about one frame ahead of the worklet (the fixed step mixes one frame at a time), so a game-thread stall of
  more than about 20 ms is an underrun there, as a late ScriptProcessor callback was. A deeper head start would add latency to online
  sound; not changed.
- `wotlane-drop-in` has unmerged edits to `Engine::loadState` (bounds checks). `readerInRange`, `groupInRange` and `nextGrainInRange` keep
  their names here and `loadState` checks every index the state holds; whichever merges second resolves by taking this file's version.
