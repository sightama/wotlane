# Rollback snapshots that copy only the pages written (2026-12-02, #30)

Every rollback save and restore copied the ~40 MB of guest RAM in use (1.2 ms each in Chrome, 2 ms in Firefox at 60 Hz with 2 players,
`2026-11-30/rollback-window/`). Lane approved a PS2Recomp seam for copying only the 4 KB pages written since a state was kept. This
note has the design, how it was checked and what it bought. The reference is `docs/ONLINE.md` ("Pages written") and
`tools/runtime_patch/README.md` ("Written-page flags").

## Design

- **Seam (PS2Recomp, in `wotm-runtime.patch`):** `g_ps2WrittenPages`, one byte per 4 KB page of RDRAM, set by every write into RDRAM
  and read by nothing in the runtime. 75 lines added and 13 removed in 15 files. Set by the recompiled code's stores (one byte store on
  the fast path), `PS2Memory::write*`, every pointer `getMemPtr` hands out (its first 4 KB), upstream's no-op `ps2TraceGuestRangeWrite`
  (which the host range writers already call) and the host writers that go around those.
- **Native hooks:** they write guest RAM only through `wotm::guestmem` (`native/wotm_guestmem.hpp`), which writes and marks;
  `tools/guest_write_lint.py` (in the pre-commit hook) rejects a raw write in `native/`. 90 call sites converted.
- **Snapshot:** `rb::State::addPaged` turns the flags into per-page epochs (64-bit); a save copies the pages with an epoch at or after
  that slot's last save, a load copies back the pages written since that slot was saved and counts them as written for every other
  slot. A new State, other ranges or `forgetPaged` (the synctest's barriers) copy everything. `WOTM_ROLLBACK_PAGED=0` keeps the full
  copy; `WOTM_ROLLBACK_VERIFY=1` compares every save with the RAM and names a write that set no flag.
- **Calibration:** with fewer than 3 real restores in a measuring window, the hybrid times a save and a load of the state of now. The
  timing state is brought up to date as many frames before the window ends as the slots hold, and the load copies back the pages that
  save copied, so both cost about what a slot's save and restore do.

Two cross-model reviews (Neon xhigh) found missed writers (the stage map's views, a mod file's disc read, four EE syscalls through
`getEeGuestStruct`, `sceMcGetDir`, the scratchpad-to-RDRAM chunk of memcpy, short reads), a calibration that timed a restore of no pages,
a second flag store per write and the 32-bit epoch's wrap; all fixed. Left unmarked on purpose: the desktop debug panel (not built for
the game) and the Font stubs (not bound by this game).

## Correctness

- Native synctest (2 frames back, `WOTM_ROLLBACK_VERIFY=1`, hidden window, muted), on the first build and again after review round 1:
  1 vs 1 (6000 checks each), 8 monsters at 30 Hz (3600, 3000), Last Monster Standing with respawns (6600, 6300; 3 CPU respawns, 3 player
  revives), 2 players and 3 CPUs (3900): no mismatch, no VERIFY line.
- Two mismatch sources exist with the full copy too, at the same frame, address and bytes, so they are not the paging: `WOTM_COOPKILL`
  (the F1 menu's kill at a wall-clock second, which a redone frame doesn't repeat; frame 1500) and Arcade at the end of a lost fight
  (frame 7511, 0x2b3124: Arcade's state is not in the snapshot, `NATIVO.md` "Arcade").
- Browser synctest with VERIFY: Chrome 5100 checks, Firefox 3600, no mismatch, no VERIFY line.
- State hashes (`WOTM_STATEHASH`, seed 7) identical across synctest paged, synctest copying everything and no synctest: 1 vs 1 for all
  8757 frames the paged and plain runs share (6039 with the full copy), 8 monsters for 2983 (2957).
- Desync matrix (`tools/rollback_ab.sh --only matrix`, window fixed at 2, 60 ms round trip, 10 ms jitter, last tab of each lobby in
  Firefox, the round-2 build): 2, 3 and 4 players x baseline, pause, stall all PASS (9 trials, 1169 rollbacks in the measuring windows);
  2 players with every prediction wrong, baseline and pause, PASS (12826 rollbacks). Load 5 at the start, 22 at the end.

## What it costs and buys

All timing runs under `/tmp/wotlane-heavy.lock`, headless, muted, M1 Max; the load average at each run's start and end is in the run
logs (4 to 17 for the numbers below; earlier runs at load 25 to 95 were thrown away).

Save and restore (browser synctest, 1 vs 1 at 60 Hz, 2 frames back, two interleaved rounds, ms):

| browser | full copy save / restore | paged save / restore |
|---|---|---|
| Chrome | 1.08 / 1.08 | 0.35 / 0.28 |
| Firefox | 1.68 / 1.72 | 0.49 / 0.32 |

The flags' cost with rollback off (the same build with and without the flag stores, both copying everything; a redone frame's time, the
game thread's work; three interleaved rounds): Chrome 3.26 vs 3.23 ms (+0.03, about 1%), Firefox 5.89 vs 5.80 ms (+0.09, about 1.5%,
the same sign in all three rounds). The wasm grows by 650 KB (1.6%).

The window (2-tab latency runs, 60 ms round trip, 10 ms jitter, 90 s, `WOTM_ROLLBACK=3`, two runs each; medians of the measuring windows
after the first two; the press-to-screen total is the harness's median per tab, ms):

| run | played | save / restore | window the PCs ran (measuring windows) | rollbacks | press to screen |
|---|---|---|---|---|---|
| Chrome, full copy | 5.6 | 1.1 / 1.0 | 3 (64 of 68), 2 (4) | 822 | 90 to 129 |
| Chrome, paged | 5.7 | 0.22 / 0.20 | 3 (67), 1 (1) | 779 | 71 to 81 |
| Firefox, full copy | 9.0 | 1.9 / 1.8 | 1 (58), 2 (8), 0 (2) | 315 | 96 to 101 |
| Firefox, paged | 9.2 | 0.33 / 0.24 | 2 (55), 1 (12), 3 (1) | 756 | 83 to 87 |
| slow thread (`WOTM_FRAMESPIN=9`), full copy | 14.7 | 1.2 / 1.1 | 0 | 0 | 129 to 135 |
| slow thread, paged | 14.6 | 0.24 / 0.19 | 0 (66), 1 (2) | 7 | 135 to 168 |

- Firefox goes from about 1 frame to about 2; Chrome already ran at the cap of 3 and gets the time back (1.7 ms a frame).
- The slow thread stays at 0: a played frame takes 14.7 of the 16.7 ms, so the snapshot was never what kept it from a window; a redone
  frame costs about a played one. Its latency spread is noise at window 0.
