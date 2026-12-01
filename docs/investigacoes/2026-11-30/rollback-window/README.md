# Rollback hybrid: the matrix's pause desyncs, the browser proof and the costs (2026-11-30, #30)

The 2026-11-27 desync matrix with rollback on (window fixed at 2) failed 3p pause (frame 735) and 4p pause (frame 671, block
0x1000000) and reported a 2p "crash"; the latency A/B of that day ran at load 20 to 47 and is void. This note has the causes, the
fixes and the reruns.

## The 2p "crash"

A watchdog `FROZE` during the stage's disc load (a 6.4 s read at load average 20) on both tabs, before rollback ran a frame. Both
recovered. Not a rollback problem; the 11/30 matrix's 2p baseline passed.

## The 3p and 4p pause desyncs: the split screen's host state

Reproduced natively with 3 players, every prediction wrong (`WOTM_ROLLBACK_MISPREDICT=1`) and player 2 pausing
(`tools/net_checks.py --only rollback_3p_mispredict`), in about half the runs. The pause only exposed it: the server compares few
frames, and the per-frame hashes (`WOTM_STATEHASH`) first differed near frame 55, in one block, and agreed again from the next frame.

How it was found (the diagnostics are in the code now, `docs/passos/NATIVO.md`):
- `WOTM_STATEDUMP=53,54,55,56` (a frame's final state under rollback) and `tools/statediff.py --dumps`: one node of
  `_6CsPool$m_csPool` differed, its `trans` (node 786; `TheGame.m_huds[0]` and `[2]` point to it at `+0xF4`: the HUD bar's `_cs`).
- `WOTM_ROLLBACK_LOG=50,58`: the PCs that differed were the ones that redid that frame; a PC that played it once kept the old position.
- `WOTM_CALLTRACE=<file>,55` (now the frame's last computation): the redone and the once-played frame made identical guest calls with
  identical registers. So the write came from host code.
- The writer: `wotm_split4.inc` `stripHudBar` (3 players: HUD 2's bar in the bottom strip) moves the bar and keeps the position it
  wrote in `g_stripBarPos`, moving it again only when the bar is elsewhere. The mispredicted run updated `g_stripBarPos`, the restore
  brought back the bar's older position, and the redo moved it a second time.

The split screen keeps more host state the game's RAM depends on (`g_hudLive`, `g_hudAnim`, the cinematic and unified-view flags, a HUD
update paused midway); all of it is the "split screen" snapshot piece. Without the piece (`WOTM_SYNCTEST_SKIP=split`) the 4p check
desynced at frame 597 in block 0x10e0000, as the browser matrix did; with it, 8/8 short 3p runs and the full 3p and 4p checks were
identical. The synctest never saw it: it redoes frames with the same inputs, so leftover host state is rewritten the same way, and its
3-monster runs are 1 player plus AIs, without the split screen.

The review of that fix found a second, live problem in the same function: the strip bar's position followed each PC's window aspect,
so 3-player online matches between windows of different shapes desynced at frame 31 even in plain lockstep (#239, PR #244: placed as on
4:3 in a network match).

## Browser proof (build wl-71b5d6f241e95425, M1 Max, headless, muted)

Desync matrix (`tools/rollback_ab.sh --only matrix`: window fixed at 2, 60 ms round trip, 10 ms jitter, Chrome with the last tab of each
lobby in Firefox), 16:22 to 16:50, load 4 to 44 (the peak from the 4-tab lobbies themselves):

| players | baseline | pause | stall |
|---|---|---|---|
| 2 | PASS | PASS | PASS |
| 3 | PASS | PASS | PASS |
| 4 | PASS | PASS | PASS |
| 2, every prediction wrong | PASS | PASS | |

Before the full run, 3p and 4p pause alone: PASS, with 86 to 146 rollbacks per tab and the dialog unwind on 6 of 7 tabs.

Latency (`tools/rollback_ab.sh --only latency`: 2 tabs, 60 ms round trip, 10 ms jitter, 90 s of presses, the window adaptive with a
cap of 2), 16:51 to 17:05, load at most 11, no other heavy process. Median press-to-screen total per tab (ms):

| run | rollback off | rollback on | window |
|---|---|---|---|
| Chrome, run 1 | 128.4, 131.9 | 93.3, 87.2 | 2 |
| Chrome, run 2 | 129.0, 126.8 | 98.3, 95.2 | 2 |
| Firefox | 114.3, 113.8 | 98.4, 100.5 | 1 to 2 |
| slow game thread (`WOTM_FRAMESPIN=9`) | 130.1, 131.4 | 136.0, 130.7 | 0 |

The delay stage goes from about 83 ms to 51 (Chrome) and 67 (Firefox); the slow thread affords nothing and plays today's lockstep.

## What a frame costs (the matrix, window fixed at 2, medians of the measuring windows with real redos, ms)

| players | browser | played | save | restore | redone frame | inputs change |
|---|---|---|---|---|---|---|
| 2 (60 Hz) | Chrome | 6.02 | 1.22 | 1.25 | 6.24 | 2% |
| 2 (60 Hz) | Firefox | 8.58 | 1.94 | 2.02 | 8.78 | 3% |
| 3 (30 Hz) | Chrome | 8.10 | 1.19 | 1.19 | 9.24 | 8% |
| 3 (30 Hz) | Firefox | 13.02 | 1.98 | 1.86 | 13.43 | 7% |
| 4 (30 Hz) | Chrome | 15.40 | 1.36 | 1.38 | 16.06 | 11% |
| 4 (30 Hz) | Firefox | 23.98 | 2.30 | 2.34 | 25.02 | 9% |

A redone frame costs about a played one (the synctest's finding). With the budget rule of `docs/ONLINE.md`, a 2p Chrome affords 3
frames with button presses and 1 with a mouse moving every frame (6.0 + 1.2 + 1.25 + 6.2 = 14.7 of 15); a 2p Firefox 1 and 0.

## Open

- A snapshot that copies only the pages written since the last one: every save and restore copies about 40 MB today (1.2 to 2.3 ms
  each). Guest stores all go through `Ps2FastWriteT`/`Ps2FastWrite8`, so a dirty-page bitmap there is possible, but host code also
  writes guest RAM with `memcpy` (hooks, DMA, file loads, the sound engine), and a path that misses its mark is a silent desync; it is
  also a PS2Recomp seam. Lane's call.
- On a wide window the 3-player strip bar sits toward the center online (#239); drawing its offset presentation-only would place it
  exactly.
- Default-on: a separate change after a live soak (headless muted smokes and the server's diagnostics with no desync for a day).
