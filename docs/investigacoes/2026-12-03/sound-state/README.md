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
| shape | `shared_ptr<Voice>`, polymorphic sounds in a `std::map`, children as `unique_ptr`, grain choices written into the bank | `EngineState`, 128 sounds and 128 voices, 76 KB, free slots all zero |
| snapshot | a hand-written serializer that rebuilt objects | the state's bytes plus the streams' shared samples; equal states are equal bytes |
| a bank loaded or unloaded during a prediction | lockstep point; a wrong prediction from before it stopped the match | not a barrier; the snapshot names the banks it had, the engine keeps the ones the game unloaded for 128 frames |
| the port's own banks (pause panel, narrator cry) | took handles from the game's counter | handles outside the game's counter (`0x40000000` up), left loaded by a restore |

Nothing about the sound changed: `native/sndgolden.cpp` plays a fixed script (every sound of every bank in `disc/SND`, with parameter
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

(filled in when the browser runs finish)

## Not done

- The mixing stays on the game thread (above).
- The online path's ring holds about one frame ahead of the worklet (the fixed step mixes one frame at a time), so a game-thread stall of
  more than about 20 ms is an underrun there, as a late ScriptProcessor callback was. A deeper head start would add latency to online
  sound; not changed.
- `wotlane-drop-in` has unmerged edits to `Engine::loadState` (bounds checks). `readerInRange`, `groupInRange` and `nextGrainInRange` keep
  their names here and `loadState` checks every index the state holds; whichever merges second resolves by taking this file's version.
