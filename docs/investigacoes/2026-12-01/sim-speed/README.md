# Simulation speed spike (single game thread)

The VU0 change is on `sightama/vu0-float-flags` (the PR); the walk rewrite is kept unmerged on `sightama/sim-speed-walk`. Both start
from `wip/browser` at c54a5f7d.

Result: the VU0 microprograms' flags from the float result take 5 to 7% off a simulated frame in Chrome and Firefox and 7 to 10%
natively, with the same bits. Rewriting the hierarchy walk's own code (registers in host registers) gains nothing on any engine:
its recompiled assembly is only about 15% of the walk, about 5% of the frame.

## Where the time goes (native arm64, 1 vs 1 AI fight, macOS `sample`, `tools/sample_top.py`)

- The hierarchy walk (`hier`) is 31% of the game thread.
- Inside it: VU0 microprograms about 44%, the recompiled `hierTraverseAsm` itself 15%, `pktAddVu1ObjAsm` 4.5%, the VU0 wrapper,
  IO register writes and call dispatch about 12% together.

## 1. The walk with guest registers in host registers (`WOTM_HIERFAST`, branch `sightama/sim-speed-walk`, not merged)

`tools/hiernative.py` re-emits PS2Recomp's translation of `hierTraverseAsm`, `hierCsUpdateAsm`, `pktAddVu1ObjAsm` and
`hierTraceCsList` with the CPU/FPU registers in a local struct, stored back to the context at every call, checkpoint, exception
and return (`native/runtime/wotm_hierfast.inc`).

- Speed: none natively. Paired thread CPU per `hier()` call, 1 vs 1: original 0.355 ms, host registers 0.363 ms.
- `WOTM_HIERAB` (every `hier()` run twice from the same state, RAM, scratchpad, VU0 data and context compared): 1 vs 1, 17,100
  calls, 0 mismatches. 8 monsters: 1,124 mismatches in about 10,000 compared calls, all with the original walk first and none with
  the native walk first: the original's run leaves host state behind (outside what the check restores) that changes the second
  run; a wrong native walk would differ when it runs first too.
- Per frame (`WOTM_SIMAB=walk`, old and new alternating every frame): native 1 vs 1 played 2.50 -> 2.55 ms; redone frames in the
  browsers +1 to +2% (table below). No gain.

## 2. VU0 flags from the float result (`native/runtime/wotm_vu0_native.cpp`, `vu0fast`)

Each add, sub, mul and madd/msub takes its flags from the float result when every lane is provably in range or an exact zero,
and falls back to the exact path in double otherwise. Same bits by construction; the old arithmetic is kept as `vu0exact`.

- Bit-exactness:
  - `tools/vu0bench.sh --samples ~/wotm_private/vu0rec_base`: 840 recorded calls, 0 differ from the kept results, native and
    wasm.
  - `WOTM_VU0AB` (every call of a game also runs the exact copy and compares): 24 million calls 1 vs 1 and 33 million with
    8 monsters, 0 mismatches.
  - `tools/synctest.sh`: 1 vs 1, 6,600 checks; 8 monsters at 30 Hz, 2,100 checks; 0 mismatches.
- Per VU0 call (vu0bench, best of 6 alternating rounds, heavy machine load): native 163 -> 47 ns, wasm under node 353 -> 190 ns.
- Per frame, native, 1 vs 1, `WOTM_SIMAB=vu0` (old and new alternate every frame in one run, synctest back 2), 9,000 played
  frames: played 3.33 -> 3.14 ms (paired difference -0.19 ms, se 0.06), redone 3.04 -> 2.82 ms (-7%).

- Per frame, native, 8 monsters at 30 Hz: played 5.78 -> 5.19 ms (-0.59 ms, se 0.12, -10%), redone 5.48 -> 5.01 ms (-8.5%).

## Browsers (headless, `synctest.mjs --env WOTM_SIMAB=vu0|walk`, back 2, 5 minutes each)

The page has no per-thread clock, so frames are timed by wall clock; the played frames' pairs are too noisy to use (sd 27 to 77 ms,
and the walk runs show the same played-frame drop as the VU0 ones, a bias of the frame parity). The redone frames (pure
simulation, thousands per arm) are the figure:

| redone frame, ms | VU0 old -> new | walk old -> new |
|---|---|---|
| Firefox 1 vs 1 | 6.12 -> 5.81 (-5%) | 5.65 -> 5.74 (+2%) |
| Firefox 8 monsters, 30 Hz | 10.82 -> 10.14 (-6%) | 10.31 -> 10.44 (+1%) |
| Chrome 1 vs 1 | 3.45 -> 3.28 (-5%) | 3.38 -> 3.44 (+2%) |
| Chrome 8 monsters, 30 Hz | 7.68 -> 7.15 (-7%) | 7.36 -> 7.46 (+1%) |

Measured again after the review of #262, whose first finding was that the old arm looked up its exact program with a scan of the
program table on every call, which made it slower than the code it stands for. With the lookup returning the exact program
directly (the old arm now runs exactly the old code path), the gain stays (redone frame, old -> new; native by thread CPU):

| redone frame, ms | 1 vs 1 | 8 monsters, 30 Hz |
|---|---|---|
| Firefox | 5.85 -> 5.54 (-5.2%) | 11.72 -> 11.05 (-5.7%) |
| Chrome | 3.58 -> 3.40 (-4.9%) | 7.99 -> 7.45 (-6.8%) |
| native | 2.49 -> 2.30 (-7.7%) | 5.13 -> 4.71 (-8.2%) |

The same runs: `vu0bench --samples` 0 differ, `WOTM_VU0AB` 17 million calls 0 mismatches, every synctest 0 mismatches.

All eight runs: 0 synctest mismatches. A redone frame can run the other variant from the frame it redoes, so this also shows old
and new giving the same bits in both wasm engines.

## Simulated frame cost now, and 16 monsters

The redone frame (simulation only, no drawing) with the float-path flags, on this Mac (Apple silicon), stage 1. 16 monsters is a
straight-line estimate from the cost per extra monster between 1 vs 1 and 8 monsters, not a measurement (the game has 8 monster
slots; 16 needs engine work first, `docs/investigacoes/2026-10-18/16_monstros.md`).

| ms per simulated frame | 1 vs 1 | 8 monsters | per extra monster | 16 monsters (estimate) |
|---|---|---|---|---|
| native | 2.30 | 4.71 | 0.40 | 7.9 |
| Chrome | 3.40 | 7.45 | 0.68 | 12.9 |
| Firefox | 5.54 | 11.05 | 0.92 | 18.4 |

A frame at 30 Hz (3 or more players) has 33.3 ms. Players' Windows PCs measured live are much slower than this Mac: Firefox 19 to
25 ms per 1 vs 1 frame against 5.5 here (3 to 4.5 times), which would put 16 monsters near 55 to 80 ms in Firefox there, past the
30 Hz budget before any rollback redo.

#262 merged (ca4e660b): same bits as the old arithmetic, so no desync risk between the two; the simulation id changes anyway (it
hashes the native files), so every client updates together.

All heavy runs go through `heavy-run`; timings are interleaved A/B inside one run, never exclusive.

## 3. Operand normalization only where the generator can't prove it (`sightama/vu0-savings-2`, from `wip/browser` at 5eb0e5a0)

Profile first (`tools/sample_game.sh`, native arm64, 1 vs 1, after #262): the VU0 call is 12.3% of the game thread; the programs
themselves about 8%, the wrapper (`executeVU0Microprogram`'s state copies and memset, the lookup) about 4%.

Every operand used to go through `N`/`NV` (subnormal to signed zero, infinity and NaN to the largest float). `tools/vu0native.py` now
tracks, in the pipeline state it already specializes blocks by, which lanes hold a result the program computed (FMAC, max/mini,
itof0, a copy of one by move/mr32, vf0, a loi) and emits those operands as `KN`, the identity in `vu0fast`. A load, an ftoi0 result
and the call's entry values stay normalized. 922 of the 1450 normalizations in the 14 programs go away; node count unchanged except
one program (10 to 12 blocks). `vu0exact` keeps normalizing everything, so `WOTM_VU0AB` also checks the elision; a third copy,
`vu0base` (everything normalized, float-path flags) is `WOTM_SIMAB`'s old arm, so the saving is timed interleaved frame by frame.
Cost: the VU0 object grows from 0.71 to 1.14 MB native and to 1.20 MB in wasm (the third copy).

- Bit-exactness: `tools/vu0bench.sh --samples ~/wotm_private/vu0rec_base`: 840 kept calls, 0 differ, native and wasm.
  `WOTM_VU0AB`: 21 million calls 1 vs 1, 18 million with 8 monsters at 30 Hz, 0 mismatches. Every synctest below: 0 mismatches
  (native 1 vs 1 17,700 checks, 8 monsters 6,900; Firefox 8,700 and 3,900; Chrome 13,800 and 2,100). Desync matrix (`desync.mjs
  --cases 3,4,8 --scenarios baseline,pause --firefox 1`, headless Chromium plus one Firefox tab per lobby, host load 26 to 40): 3 PASS
  (3 baseline, 3 pause, 8 pause), 3 OVERLOAD (inconclusive: the server took a tab out for not keeping up), no state difference in any
  trial. The 4 and 8 baseline trials are owed on a quiet machine.
- Per call (`vu0bench --time 50 --ref HEAD`, 3 interleaved rounds, load average 10): native 29.6 / 41.1 / 50.3 ns against
  69.5 / 60.8 / 60.2 ns before; the wasm rounds under node were too noisy to read (159 to 442 ns, both arms).
- Per frame (`WOTM_SIMAB=vu0`, old = `vu0base`, new = `vu0fast`, synctest back 2, 5 minutes each; native by thread CPU, browsers by
  wall clock, redone frames):

| redone frame, ms | 1 vs 1 | 8 monsters, 30 Hz |
|---|---|---|
| native | 2.461 -> 2.419 (-1.7%) | 5.276 -> 5.194 (-1.6%) |
| Firefox | 6.029 -> 5.907 (-2.0%) | 11.495 -> 11.172 (-2.8%) |
| Chrome | 3.523 -> 3.515 (-0.2%) | 7.063 -> 6.973 (-1.3%) |

Native played-frame pairs: 1 vs 1 -0.005 ms (se 0.031), 8 monsters -0.167 ms (se 0.084). The browsers' played pairs are unusable as
before (sd 25 to 87 ms). A small gain: the normalizations were a smaller share of the programs in a real frame than the per-call
bench under load suggested.

## 4. The wrapper without the memset (`sightama/vu0-wrapper`, from `wip/browser`)

`executeVU0Microprogram` memsets the 600-byte `VU1State` and copies 32 vf registers, 16 vi and the rest each way on every call
(`copyVu0ContextToState`, `copyVu0StateToContext`, a PS2Recomp seam). Profile (`tools/sample_game.sh`, native arm64, 1 vs 1), samples
below `executeVU0Microprogram` (11% of the game thread): the wrapper's own code 16.1%, `_platform_memset` 8.3%, the lookup 1.4%, the
programs the rest.

Two versions, each timed with `WOTM_SIMAB=wrap` (the old wrapper and the new one alternate every frame; synctest back 2, 5 minutes;
native by thread CPU, browsers by wall clock, redone frames):

- A, masked copies: the generator recorded, per program, the vf registers it reads or writes (copied in) and writes (copied back),
  from its pipeline model's register usage, checked against the registers the emitted code names; the wrapper copied only those, with no
  memset. `WOTM_VU0AB` checked the masks on every call (the registers outside the in-mask filled with garbage): a mask with one register
  removed by hand gave 2 million mismatches in 7 million calls, the real masks none. The programs touch 6 to 31 of the 32 registers.
- B, the full copy without the memset: the seam splits `copyVu0RegistersToState` out of `copyVu0ContextToState` and the native path
  calls it alone. A program reads only the registers and flags, sets the pc and cycles it ends with, and never sets the stop causes the
  copy back reads, so the clearing changes nothing it sees.

| redone frame, old -> new | A, masked copies | B, no memset |
|---|---|---|
| native 1 vs 1 | 3.045 -> 3.016 ms (-1.0%) | 4.125 -> 4.097 ms (-0.7%) |
| native 8 monsters, 30 Hz | 5.832 -> 5.768 ms (-1.1%) | 7.673 -> 7.603 ms (-0.9%) |
| Chromium 1 vs 1 | 3.737 -> 3.838 ms (+2.7%) | 4.023 -> 4.005 ms (-0.4%) |
| Chromium 8 monsters | 7.527 -> 7.727 ms (+2.7%) | 8.100 -> 8.039 ms (-0.8%) |
| Chrome 1 vs 1 | 4.008 -> 4.122 ms (+2.8%) | |
| Chrome 8 monsters | 8.218 -> 8.397 ms (+2.2%) | |
| Firefox 1 vs 1 | 6.725 -> 6.598 ms (-1.9%) | 8.837 -> 8.715 ms (-1.4%) |
| Firefox 8 monsters | 12.207 -> 11.996 ms (-1.7%) | 16.105 -> 15.848 ms (-1.6%) |

The machine's load differed between the runs (other workers), so compare within a column. An A/A run in Chromium (`WOTM_SIMAB=vu0`
with `WOTM_VU0_EXACT=1`: both arms the same code) gave +0.2% (1 vs 1) and +0.1% (8 monsters) on the redone frames, so A's +2.7% in V8
is real: the masked loop (a count-trailing-zeros loop per register) costs more there than the straight 32-register copy. Natively A
and B save about the same; the profile after A shows the memset gone and the wrapper's own code no cheaper. B is the change: same
gain or better on every engine, a few lines in the seam and nothing in the generator.

B again, rebased on `wip/browser` at 668c000e (the commit in the PR), the same runs:

| redone frame, old -> new | 1 vs 1 | 8 monsters, 30 Hz |
|---|---|---|
| native (thread CPU) | 2.707 -> 2.684 ms (-0.8%) | 5.477 -> 5.429 ms (-0.9%) |
| Chromium | 3.465 -> 3.460 ms (-0.1%) | 7.203 -> 7.177 ms (-0.4%) |
| Firefox | 6.052 -> 5.948 ms (-1.7%) | 11.433 -> 11.250 ms (-1.6%) |
| Chrome | 3.324 -> 3.316 ms (-0.2%) | 7.295 -> 7.267 ms (-0.4%) |

Native played-frame pairs: 1 vs 1 +0.004 ms (se 0.040), 8 monsters -0.166 ms (se 0.100). A small gain: about 1% natively, 1.6% in Firefox, under half a percent in Chrome and Chromium.

Bit-exactness on that build: every synctest 0 mismatches (native 1 vs 1 17,100 checks, 8 monsters 7,200; Chromium 14,400 and 5,700;
Firefox 8,700 and 4,500; Chrome 14,700 and 5,700); `WOTM_VU0AB` 21 million calls 1 vs 1 and 18 million with 8 monsters, 0 mismatches;
`vu0bench --samples` 840 calls, 0 differ; the native and wasm unit tests pass.

## Next

The wrapper's copies themselves stay (16% of the VU0 call natively). Removing them needs the generated programs to read and write the
EE context's `vu0_vf`, `vi` and flags directly instead of a `VU1State` (a generator change plus a seam that hands the program the
context), with the lookup's per-call work (`readModes`, counters) hoisted to the code generation change. Masks alone don't pay (A
above).
