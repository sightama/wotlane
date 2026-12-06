# The game on the server: a headless copy of every world fight (2026-12-05)

Step D4 of the architecture report (`sightama/architecture-report:docs/investigacoes/2026-12-05/architecture/README.md`, section D4).
Lane approved the server running the game (a dedicated-core VM, tens of dollars a month). This is the design and the plan of the PR
series; the measurements are in section 9.

Base: `sightama/spectate` (#301, spectators) merged with `origin/wip/browser` at `c47ae5bf`. The server's copy of a fight is a
spectator with three extra jobs, and #301 already has every piece a spectator needs on the server (a match peer with no seat that gets
every input and sends acks and hashes), so the series builds on it rather than next to it.

## Summary

- **What runs.** `wotm_server` (no game code, as today) starts one `wotm` per world fight, headless (`WOTM_HEADLESS=1`: no window, no
  GL, no audio device, nothing captured for drawing, fight frames unpaced), as a child process. The child joins its fight over the
  match connection on loopback, like any native PC, as a spectator the server trusts (`WOTM_NETSIM=1`). It never sends an input.
- **Its three jobs.** (1) The drop-in donor: a joiner's and a watcher's state comes from it alone, and no member uploads a state from
  a home link while it is healthy. (2) The desync referee: its state hash decides who is out. (3) Honest kills and deaths: it reports
  the fight book (`Score`), the server keeps it in the match summary; clients' own reports are never read.
- **Bits.** The child is the same native build players run (x86-64 Linux on the VM). Native and browser clients already compute the
  same bits (the desync matrix plays them against each other); the proofs below compare the server's copy with both, on every
  hash window.
- **Pace.** It runs each frame as soon as every seat's input for it is in (the lockstep frontier), never earlier and never slower than
  the room unless the CPU is short. Nobody waits for it: it is not a seat. A copy that falls 15 s behind is dropped and the match goes
  on as today (quorum, member donors).
- **Cost.** One 8-monster world fight at 30 Hz costs the numbers in section 9. Recommendation for 1 to 2 rooms in section 10.

## 1. Process model

```
                         wotm_server (relay, lobby, world; no game code)
   browsers / natives  ──  WebSocket / ENet  ──┐
                                               │ match connection on 127.0.0.1 (ENet), a spectator's token
                       fork + exec per fight   │
                       ─────────────────────► wotm (headless, WOTM_NETSIM=1), cwd = discroot, stderr to a log file
```

- **One process per running world fight**, started when the world's match is made (the moment the members get `MATCH`), stopped when
  the match ends or rotates (`SIGTERM`, then `SIGKILL` after 2 s). A sibling process, not a thread: the game code stays out of
  `wotm_server` (which can still be shared freely), a crash in the game cannot take the lobby down, and the OS gives each fight its own
  core.
- **Inputs to the child** are the environment a native member gets from its `MATCH` line (`tools/net_lobby.py` `match_env`,
  `web/lobby.js` `matchEnv`): `WOTM_NET=127.0.0.1:<port>`, a spectator token the server made for it, `WOTM_MATCH`, `WOTM_PLAYERS`,
  `WOTM_FIXEDSTEP`, `WOTM_SEED`, `WOTM_KILLTARGET`, `WOTM_MODIFIERS`, `WOTM_NETBOTS`, plus `WOTM_NETWATCH=1`, `WOTM_NETSIM=1`,
  `WOTM_HEADLESS=1`, `WOTM_MUTE=1`, `WOTM_SETTINGS=0`, `PS2X_CD_IMAGE=<iso>` and the movie skips (a match boots straight into the fight
  and plays no movie in its frames; `native/net/wotm_confighash.hpp` leaves the movie switches out of the config hash for that reason).
  Its config hash and build id are checked at join like anyone's: a server copy built from another simulation id is refused, logged,
  and the fight goes on without it.
- **Files on the VM:** the `wotm` binary, the ELF (`discroot/SCUS_971.97`), the ISO and the `mods/` folder the pages use. This is the
  game on the server (Lane accepted the exposure); none of it goes into the repo.
- **Server flags** (`wotm_server`): `--sim-exe <wotm>`, `--sim-elf <SCUS_971.97>`, `--sim-iso <iso>`, `--sim-log <dir>` (one stderr log
  per fight, the last few kept). Without `--sim-exe` nothing changes.

## 2. Threads

- `wotm_server`: unchanged, one loop. Starting and reaping the child is a `fork`/`execve` and a `waitpid(WNOHANG)` per tick.
- The child: the game thread (the whole simulation, as on every PC), one more thread of the runtime's that wakes on the vblank clock,
  the net client's thread (ENet) when it plays online, and a main thread that only sleeps until the game thread ends
  (`ps2_runtime.cpp` `run`, headless). Measured offline (`ps -M` at the end of `tools/headless_cost.sh`): three threads, the game
  thread 69 s of CPU, the other two under a second together. The game is one thread by nature (architecture report, section A), so
  one fight costs one core's share of the numbers in section 9, never more.

## 3. Memory

The child holds the guest's 32 MB, the RAM above it the game uses (stage and monster files), the recompiled code and the host state;
no rollback snapshots (it never predicts) and one encoded state while it donates (a few MB, `docs/ONLINE.md` drop-in). Measured
resident size: section 9.

## 4. How inputs reach it

Through the match connection, exactly as a spectator of #301: the server relays every seat's input runs (bots' too) and the child acks
them. Its acks pin the input history like any receiver's (`Server::tickMatches` discards only what every receiver acknowledged); a copy
15 s behind is dropped (`watchBehindMs`), so it never pins the history for long.

## 5. How it keeps pace

- In headless mode the fight's pacing wait (`waitMinRateByVblanks`) is skipped, so each frame starts the moment `waitFrame` has every
  seat's input for it. The room's inputs arrive in real time, so the copy runs in real time, a frame behind the members' frontier at
  most plus its loopback hop.
- It boots in parallel with the members (a native boot to the fight is seconds; a browser's first load is longer), so it is normally at
  frame 0 first. If it starts late or stalls (the VM's CPU stolen for a moment), it catches up unpaced at the most this CPU does
  (section 9: several times real time).
- Nobody waits for it: it is not a seat, it is out of the delay, the holdback and the pace note.

## 6. The three jobs

**Donor.** `pickDonor` takes the server's copy first. Its state is taken alone (no second donor, no byte comparison): it is the server's
own computation. Members are asked only when the copy is gone, behind or refused, with today's two-donor rule. A transfer from the copy
crosses loopback, so the joiner waits only for its own download.

**Referee.** `quorum::judge` gets the copy's hash as the referee's. On a frame where at least one member holds the referee's hash, that
hash is the truth: every member that differs is taken out (as today's minority is), whatever the count. This settles the cases that
end a match for everyone today (two players who disagree, two against two). When no member agrees with the copy, the copy is the one
out: it stops refereeing (logged as `event=sim_desync` with the differing blocks, the alarm for a bit-exactness bug between platforms)
and the match goes on under today's quorum. A copy that is gone or behind is simply not waited for. Its hash arrives a few frames after
the members' (it runs behind the frontier), so judging waits for it while it is healthy.

**Kills and deaths.** The world counts kills and deaths per slot in the fight book (`native/runtime/wotm_world.inc`, `wotm_lms::g_book`).
The copy sends a `Score` match message (frame, per seat kills and deaths) whenever the book changes. Only the copy's peer is listened
to; the server keeps the last one and writes `kills=` and `deaths=` into each player's line of the match summary
(`Server::writeSummary`) and an `event=score` diagnostics line. A leaderboard reads those later; none is built here.

## 7. Failure modes

| What fails | What happens |
|---|---|
| The copy crashes or exits | Its connection drops: the server logs `event=sim_gone` with the exit status, the match goes on with today's quorum and member donors. A later PR restarts it through the spectator's road in (the room's state from two members, then refereeing again once its hashes match the room's) |
| The copy falls 15 s behind (CPU starved) | Dropped as a spectator is; same as above |
| The copy's state differs from every member's | It stops refereeing (`event=sim_desync`), see section 6; the match goes on |
| A member's state differs from the copy's while another member agrees with it | That member is taken out with today's desync message |
| Wrong build or config on the server | Refused at join, logged; the fight goes on without it |
| The binary or the ISO is missing | `wotm_server` logs the start failure once per fight and goes on without it |
| The server restarts | Every match ends anyway (today's behaviour) |

## 8. Bits: native x86-64 against wasm and Apple silicon

The copy runs the same `wotm` players build. Native Windows and macOS builds already play lockstep with browsers (the desync matrix and
the cross-play checks compare their hashes); the recompiled code builds with `-ffp-contract=off -fno-fast-math`
(`tools/runtime_patch/wotm-runtime.patch`) so no compiler fuses a multiply and an add on one platform only, and the VU0 float edge cases
are unit tested on Linux, Windows and wasm in CI. What has not been run before is the Linux x86-64 build in a match: the proofs run it
in an x86-64 Linux container against native and browser members. Running the wasm build under node instead would give the browsers'
exact bits, but it links JSPI, WebGL2 and WASMFS and would be several times slower per frame (Chrome's 7.45 ms against native's 4.71 ms
per 8-monster frame, `docs/investigacoes/2026-12-01/sim-speed/README.md`), so the native build is the choice.

## 9. Measured on this Mac

Pending (filled in by this PR before it is opened): process CPU per fight frame of the headless copy, 8 monsters at 30 Hz, from its
`[headless]` lines; frames per second it reaches unpaced; peak resident memory.

## 10. VM recommendation

Pending the numbers above.

## 11. Toward the server clock (D3) and prediction (D5)

The prediction spike (`sightama/prediction-spike:docs/investigacoes/2026-12-05/prediction/README.md`, PR #305) recommends this game
on the server plus a server clock as the base: the server stamps each arriving input with the frame it applies to, nobody waits, and
devices that can afford it run the whole game with rollback against the stamped stream (its design A). This design leaves the clock
where the inputs already are:

- **The clock and the stamping live in `wotm_server`'s match** (`Match::inputs`, the timeline every receiver is fed from; it already
  makes the bots' inputs at the room's pace, `Server::fillBots`). The copy is a receiver of that timeline like any device, so stamping
  changes nothing in the copy: it runs whatever frames the server says, as soon as they are complete.
- **The copy must keep the server's clock**, not the slowest member's: with stamping the frontier moves with the server's clock, and the
  copy, unpaced, follows it at the most its CPU allows (section 9 gives the headroom). A copy that falls behind is dropped exactly as
  now.
- **Repair and seating** in design A ("server state is sent only to seat a joiner and to repair a device whose hash differs") is the
  donor path built here: the copy's state, taken alone, through the transfer that already carries drop-in's encoding.
- **The referee becomes the reference.** With stamping there is no quorum left to fall back on; the copy's hash is the only truth, and
  a device whose hash differs is repaired from the copy's state instead of taken out. The rule "a copy no member agrees with is the
  one out" (section 6) then becomes an alarm for a bits bug rather than a fallback.
- **Presentation-only clients (design C)** need a scene stream; the copy is the one full simulation on the server, so a scene capture
  would run in the copy's process (headless with the capture on) and its output go out through `wotm_server`. Not built here.

## 12. Plan of the series

1. **Headless game** (`WOTM_HEADLESS`): the runtime seam, unpaced frames, no sound output, a `[headless]` cost line; proof
   `tools/headless_check.sh` (the same state frame by frame as a hidden-window run); this design with its measurements.
2. **The server's copy on the net side**: `quorum::judge` with a referee, the copy as the first donor, the `Score` message, all with
   unit tests in `wotm_net_test.cpp`; the spectator entry the server makes for it; the child process (start, stop, reap, log) with its
   own unit test on a stand-in process.
3. **Proofs end to end**: a native world with the server's copy (every hash window equal), a browser world with it (Chrome, headless,
   muted), a joiner whose state comes from the copy only, a desync referee check (one member made to differ is taken out, the copy and
   the others play on), and the x86-64 Linux build in a match.
4. Then: restart a crashed copy through the spectator's road in; the world fighting with bots and no human (the always-on world).
