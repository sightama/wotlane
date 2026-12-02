# Simulation speed spike (single game thread)

Status: in progress (paused 2026-12-02). Branch `sightama/wotlane-sim-speed`, from `wip/browser` at c54a5f7d.

## Where the time goes (native arm64, 1 vs 1 AI fight, macOS `sample`, `tools/sample_top.py`)

- The hierarchy walk (`hier`) is 31% of the game thread.
- Inside it: VU0 microprograms about 44%, the recompiled `hierTraverseAsm` itself 15%, `pktAddVu1ObjAsm` 4.5%, the VU0 wrapper,
  IO register writes and call dispatch about 12% together.

## 1. The walk with guest registers in host registers (`WOTM_HIERFAST`)

`tools/hiernative.py` re-emits PS2Recomp's translation of `hierTraverseAsm`, `hierCsUpdateAsm`, `pktAddVu1ObjAsm` and
`hierTraceCsList` with the CPU/FPU registers in a local struct, stored back to the context at every call, checkpoint, exception
and return (`native/runtime/wotm_hierfast.inc`).

- Speed: none natively. Paired thread CPU per `hier()` call, 1 vs 1: original 0.355 ms, host registers 0.363 ms.
- `WOTM_HIERAB` (every `hier()` run twice from the same state, RAM, scratchpad, VU0 data and context compared): 1 vs 1, 17,100
  calls, 0 mismatches. 8 monsters: 882 mismatches in about 8,000 compared calls; every logged one had the original walk first,
  which points at host state the first run leaves (the second run is the one that differs), not at the native walk. The counter by
  order (`with the native walk first`) is in the build but that run was cut by the pause.
- Not measured in wasm yet (`WOTM_SIMAB=walk` in the browser runs below).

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

## Next

1. Native `WOTM_SIMAB=vu0` with 8 monsters (`sh tools/simspeed.sh --part vu0 --match 3,1,2,4,5,7,8,9,1 --step 2 --back 2`).
2. `sh tools/hierab.sh --match 3,1,2,4,5,7,8,9,1`: confirm the walk mismatches only come with the original first.
3. Web build, then `node tools/browser_mp_test/synctest.mjs --browser firefox|chrome --env WOTM_SIMAB=vu0|walk` for 1 vs 1 and
   8 monsters (the `[simab]` lines are in the game log under `--out`). Firefox is the target.
4. Desync matrix with the fast VU0 path (cross-engine Chrome vs Firefox).
5. Report the numbers to the coordinator before productionizing; drop or keep the walk change by its wasm result.

All heavy runs go through `heavy-run`; timings are interleaved A/B inside one run, never exclusive.
