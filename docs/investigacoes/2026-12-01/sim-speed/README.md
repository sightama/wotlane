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

## Next

1. The PR (`sightama/vu0-float-flags`, #262): same bits as the old arithmetic, so no desync risk between the two; the simulation
   id changes anyway (it hashes the native files), so every client updates together. The 8-player browser matrix is still to run
   on a quiet machine.
2. Further VU0 savings the same way (timed by `WOTM_SIMAB`, checked by `WOTM_VU0AB`): operand normalization, then the wrapper's
   state copies per call (`executeVU0Microprogram`, a PS2Recomp seam).

All heavy runs go through `heavy-run`; timings are interleaved A/B inside one run, never exclusive.
