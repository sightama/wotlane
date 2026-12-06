# The game on the server: a headless copy of every world fight (2026-12-05)

Step D4 of the architecture report (`sightama/architecture-report:docs/investigacoes/2026-12-05/architecture/README.md`, section D4).
Lane approved the server running the game (a dedicated-core VM, tens of dollars a month). This is the design and the plan of the PR
series; the measurements are in section 9.

Base: the headless game, its Linux build and this design are on `wip/browser`; the server's copy of a fight is on `sightama/spectate`
(#301, spectators). The copy is a spectator with three extra jobs, and #301 already has every piece a spectator needs on the server (a
match peer with no seat that gets every input and sends acks and hashes), so the series builds on it rather than next to it.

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
  the room unless the CPU is short. Nobody waits for it: it is not a seat. A copy whose hash for a frame comes 5 s after the members'
  is out, and the match goes on as today (quorum, member donors).
- **Cost.** On this M1 Max an 8-monster world fight at 30 Hz costs the copy 12.4 to 14.2 ms of CPU per frame, about 40% of one core,
  and 150 MB (section 9). Recommendation for 1 to 2 rooms: section 10.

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
- **Server flags** (`wotm_server`): `--sim-exe <wotm>`, `--sim-elf <SCUS_971.97>`, `--sim-iso <iso>`, `--sim-log <dir>` (the fight's
  output in `copy-<lobby>.log`, the fight before's in `copy-<lobby>.prev.log`) and, for checks, `--sim-env NAME=value`. Paths are
  made absolute (the copy runs in the ELF's folder). Without `--sim-exe` nothing changes.

## 2. Threads

- `wotm_server`: unchanged, one loop. Starting and reaping the child is a `fork`/`execve` and a `waitpid(WNOHANG)` per tick.
- The child: the game thread (the whole simulation, as on every PC), one more thread of the runtime's that wakes on the vblank clock,
  the net client's thread (ENet) when it plays online, and a main thread that only sleeps until the game thread ends
  (`ps2_runtime.cpp` `run`, headless). Measured (section 9): the game thread does nearly all the work; the clock thread cost 7% to
  9% of a core whatever the frame rate (a yield spin before each vblank) until the copy got `WOTM_VBLANK_SPIN=0`, and almost nothing
  since; the network and main threads almost nothing. The game is one
  thread by nature (architecture report, section A), so one fight costs about one core's share of the numbers in section 9, never more.

## 3. Memory

The child holds the guest's 32 MB, the RAM above it the game uses (stage and monster files), the recompiled code and the host state;
no rollback snapshots (it never predicts) and one encoded state while it donates (a few MB, `docs/ONLINE.md` drop-in). Measured
resident size: section 9.

## 4. How inputs reach it

Through the match connection, exactly as a spectator of #301: the server relays every seat's input runs (bots' too) and the child acks
them. Its acks pin the input history like any receiver's (`Server::tickMatches` discards only what every receiver acknowledged); a copy
behind is out within seconds (section 5), so it never pins the history for long. The spectators' delay (`--spectate-delay`) does not
apply to it.

## 5. How it keeps pace

- In headless mode the fight's pacing wait (`waitMinRateByVblanks`) is skipped, so each frame starts the moment `waitFrame` has every
  seat's input for it. The room's inputs arrive in real time, so the copy runs in real time, a frame behind the members' frontier at
  most plus its loopback hop.
- It boots in parallel with the members (a native boot to the fight is seconds; a browser's first load is longer), so it is normally at
  frame 0 first. If it starts late or stalls (the VM's CPU stolen for a moment), it catches up unpaced at the most this CPU does
  (section 9: several times real time).
- Nobody waits for it: it is not a seat, it is out of the delay, the holdback and the pace note.
- Its lag is read from its hashes, not its acks: its connection acks every input on the network thread even when its game is slow (an
  emulated x86-64 copy ran 16 frames a second in a 30 Hz room and was never "behind" by its acks). A frame every member has hashed
  waits at most `copyBehindMs` (5 s, timed from when the last member hashed it, checked on every hash and on the server's tick) for the
  copy's hash; past that the copy is out (`event=sim_gone why=behind`) and the members judge the frame. 5 s covers a copy that boots a
  little after the members and catches up unpaced.

## 6. The three jobs

**Donor.** A transfer asks the server's copy first (`beginTransfer`). Its state is taken alone (no second donor, no byte comparison): it is the server's
own computation. Members are asked only when the copy is gone, behind or refused, with today's two-donor rule. A transfer from the copy
crosses loopback, so the joiner waits only for its own download.

**Referee.** `quorum::judge` gets the copy's hash as the referee's. On a frame where at least one member holds the referee's hash, that
hash is the truth: every member that differs is taken out (as today's minority is), whatever the count. This settles the cases that
end a match for everyone today (two players who disagree, two against two). When no member agrees with the copy, the copy is the one
out: it stops refereeing (logged as `event=sim_desync` with the differing blocks, the alarm for a bit-exactness bug between platforms)
and the match goes on under today's quorum. A copy that is gone or behind is simply not waited for. Its hash arrives a few frames after
the members' (it runs behind the frontier), so judging waits for it while it is healthy, at most `copyBehindMs`.

**Kills and deaths.** The world counts kills and deaths per slot in the fight book (`native/runtime/wotm_world.inc`, `wotm_lms::g_book`).
The copy sends a `Score` match message (frame, per seat kills and deaths) whenever the book changes. Only the copy's peer is listened
to; the server keeps every change in frame order and writes into each player's line of the match summary (`Server::writeSummary`)
the `kills=` and `deaths=` of the frames that player held the seat (a joiner from its takeover, so it never gets the bot's or the
previous holder's), and an `event=score` diagnostics line per change. A leaderboard reads those later; none is built here.

## 7. Failure modes

| What fails | What happens |
|---|---|
| The copy crashes or exits | Out at once (`event=sim_exit status=`, then `sim_gone why=exited`); the frames that waited for it are judged on the next tick and the match goes on with today's quorum and member donors. A later PR restarts it through the spectator's road in (the room's state from two members, then refereeing again once its hashes match the room's) |
| The copy falls behind (CPU starved) or hangs | Out once a frame waits `copyBehindMs` (5 s) for its hash (`why=behind`), and its process is stopped (`SIGTERM`, then `SIGKILL` 2 s later); same as above |
| The copy never reaches the fight | Out after the join timeout, its process stopped; a late connection of it is refused |
| The copy's state differs from every member's | It stops refereeing (`event=sim_desync`), see section 6; the match goes on |
| A member's state differs from the copy's while another member agrees with it | That member is taken out with today's desync message |
| Wrong build or config on the server | Refused at join, logged; the fight goes on without it |
| The binary is missing | `wotm_server` logs the start failure once per fight (`event=sim_failed`) and goes on without it |
| The ELF or the ISO is missing (not tried) | The game cannot boot: out at once if its process ends, as a crash is, or after the join timeout if it hangs |
| The server restarts | Every match ends anyway (today's behaviour) |

## 8. Bits: native x86-64 against wasm and Apple silicon

The copy runs the same `wotm` players build. Native Windows and macOS builds already play lockstep with browsers (the desync matrix and
the cross-play checks compare their hashes); the recompiled code builds with `-ffp-contract=off -fno-fast-math`
(`tools/runtime_patch/wotm-runtime.patch`) so no compiler fuses a multiply and an add on one platform only, and the VU0 float edge cases
are unit tested on Linux, Windows and wasm in CI. Running the wasm build under node instead would give the browsers' exact bits, but it
links JSPI, WebGL2 and WASMFS and would be several times slower per frame (Chrome's 7.45 ms against native's 4.71 ms per 8-monster
frame, `docs/investigacoes/2026-12-01/sim-speed/README.md`), so the native build is the choice.

The x86-64 Linux build (`tools/build_runtime_linux.sh`, in a container; `tools/build_id.py` gives it build_dev's simulation id) had
never run a fight before this series. Measured on this Mac, where the container emulates x86-64:
- `tools/linux_bits.sh`: one offline headless 8-monster fight at 30 Hz on build_dev (arm64) and on build_linux (x86-64): the same
  state, all 32 MB of guest RAM hashed, on all 2,921 frames the emulated run reached.
- `tools/copy_selftest.sh --copy-exe tools/linux_copy.sh`: the Linux build as the server's copy of a world fight with a native member
  on this Mac: the same state as the member on all 1,412 frames it ran. Emulated, it ran 16 frames a second (67 to 74 ms of CPU a
  frame) in a 30 Hz room, so it fell behind; that run is what showed the copy's lag must be read from its hashes (section 5).
The browsers' bits against the copy's come from the browser proofs (section 12): Chrome and Firefox members judged against the
copy's hash on every hash window of the fight.

## 9. Measured on this Mac

An M1 Max shared with other agents. Every run below held every `heavy-run` slot (`--exclusive`); load average 5 to 20. CPU is the
process's (all threads, `CLOCK_PROCESS_CPUTIME_ID`, the `[headless]` lines), median of 600-frame windows.

**Offline** (`tools/headless_cost.sh`: AI on every seat, unpaced, no state hash file):

| Fight | Rate | Unpaced | CPU per frame | One core at the fight's rate | Resident |
|---|---|---|---|---|---|
| 8 monsters on Tsunopolis | 30 Hz | 125 to 129 frames/s | 8.1 to 8.3 ms | 25% | 147 to 150 MB |
| the same with the world's rules (`glass,grow,kills`, no kill target) | 30 Hz | 125 frames/s | 8.3 ms | 25% | 151 MB |
| two 8-monster fights at once | 30 Hz | 128 frames/s each | 8.2 and 8.3 ms | 25% each | 150 MB each |
| 2 monsters | 30 Hz | 356 frames/s | 2.9 ms | 9% | 148 MB |
| 2 monsters | 60 Hz | 442 frames/s | 2.4 ms | 14% | 146 MB |

Threads, offline 8 monsters (`ps -M` at the end): the game thread 84.7 s of the 90 s, the runtime's clock thread (`EeScheduler::run`)
8.4 s, the main thread under 0.1 s.

**Online, the copy in a world fight** (`tools/copy_selftest.sh --no-copy-hash`: 2 native members and 6 bots, 8 monsters, 30 Hz, the
world's rules; and the browser proofs): the copy keeps the room's 29.9 to 30.2 frames/s at 12.4 to 14.2 ms of CPU per frame, 37% to
43% of one core. Per thread over 10 s: the game thread 3.16 s (10.5 ms a frame), the clock thread 0.74 s (7% of a core), the network
thread 0.10 s, the main thread none. A 2 s stack sample (`sample`) shows:
- the clock thread spends a fifth of its samples in a yield spin (`cthread_yield`) before each vblank: a precision the headless game
  does not need. The server now gives the copy `WOTM_VBLANK_SPIN=0` (the clock thread sleeps to each vblank): offline 8 monsters,
  the clock thread then takes 0.23 s of the 90 s instead of 8.4 s, and the frame 7.35 ms instead of 8.2 (about 9% of a core less);
  online (`copy_selftest.sh --members 2 --join-after 30 --no-copy-hash`) the copy then costs 11.0 to 11.5 ms a frame, 34% of a core;
- the game thread's own extra online work is small: the hash for each hash window (`netHash`, about 3% of its samples) and nothing
  else of the network. The sound engine mixes headless too, as it must (when a sound ends is part of the state), offline as well.
  Its remaining 2 to 3 ms a frame above offline are not explained by the sample; a thread busy a third of the time may run slower on
  this Mac than one busy all the time (clock and core choice), which a VM's dedicated core would not do. Not measured.
- With `WOTM_STATEHASH` (32 MB hashed and written every frame, checks only) the copy costs 18.4 to 19.4 ms a frame.

**The x86-64 Linux build** ran emulated in Docker on this Mac at 67 to 74 ms a frame: correctness only (section 8), never a speed.

**On cloud cores** (2026-12-06): one throwaway VM per machine type in `us-east1-b` (Debian 12, nothing else running, each deleted right
after its runs), the Linux build of #310 (`471a8580`, `tools/build_runtime_linux.sh`; its simulation id check against `build_dev`
failed only because that `build_dev` was from an older commit, which does not change the speed), the ELF, the ISO and `mods/`.
`tools/headless_cost.sh`, offline, 8 monsters on Tsunopolis, 30 Hz step; one copy for 120 s, then two copies at once for 90 s:

| Machine (CPU) | One copy: CPU per frame (median, range of the 600-frame windows), unpaced | Two copies at once, each | Against the M1 Max's 8.2 ms | Resident |
|---|---|---|---|---|
| `t2d-standard-2` (AMD EPYC 7B13, 2 cores, no SMT) | 13.42 ms (11.74 to 13.99), 76 frames/s | 13.19 and 13.21 ms (one per core) | 1.64 times | 159 to 160 MB |
| `c4d-standard-2` (AMD EPYC 9B45, 1 core, 2 threads) | 8.19 ms (7.25 to 8.78), 124 frames/s | 11.86 and 11.90 ms (the two threads of one core) | 1.00 times | 158 to 162 MB |
| `c4-standard-2` (Intel Xeon Platinum 8581C, 1 core, 2 threads) | 9.68 ms (8.45 to 10.27), 106 frames/s | 15.22 and 15.23 ms (the two threads of one core) | 1.18 times | 160 to 164 MB |

| `c4d-standard-4` (AMD EPYC 9B45, 2 cores, 2 threads each) | 8.35 ms (7.25 to 8.95), 122 frames/s | 8.39 and 8.39 ms (one per core) | 1.02 times | 147 to 148 MB |

So a C4D core runs this code as fast as an M1 Max core and a T2D core at 1.64 times its CPU per frame; on the 2-vCPU C4D and C4 shapes
two copies share one core's two threads and each costs 45% to 57% more, while on `c4d-standard-4` (two cores) they do not slow each
other.

**Online on a C4D core** (`c4d-standard-4`, the Linux builds of #311 `9d696cd7`: `wotm_server --world --sim-exe` and the game): the
server and its copy pinned to one core (`taskset`), one member (net_lobby.py, the AI on every seat) on the other, so the copy has its
core alone; the world filled the other 7 seats with bots (8 monsters, Tsunopolis, 30 Hz), 150 s:

| Member | The copy's pace | The copy's CPU per frame (600-frame windows) | Online / offline on that machine |
|---|---|---|---|
| windowed, drawing into Xvfb (software GL), paced like a player's game | 29.9 to 30.1 frames/s | 13.26 ms median (12.44 to 13.87), 40% of a core | 1.59 |
| headless (its fight frames run unpaced, so the whole room did) | 93 to 113 frames/s | 10.29 ms median (9.10 to 10.97) | 1.23 |

So the online factor on a dedicated cloud core, paced at 30 Hz, is 1.59, close to the Mac's 13.5 / 8.2 = 1.65: the extra cost of a
paced copy is not this Mac's doing. Run unpaced it is 1.23, so most of the extra comes with the pacing (a thread that waits between
frames), not with the network work. The windowed member's log ends with the boot watchdog's "still in sound" note for its last 24 s;
every window of the copy up to frame 4,200 (140 s) kept 30 frames/s. 12 monsters were not run: the stock `WOTM_MATCH` takes 8 (the
12-monster runs used the probe patch of `docs/investigacoes/2026-12-05/scale-measurements/README.md`).

**16 monsters** (an estimate: the engine runs 12 at most until D2 part 1, `docs/investigacoes/2026-12-05/scale-measurements/README.md`).
Those measurements put a 16-monster frame at 1.82 to 1.93 times an 8-monster one (native). Applied to the copy's game thread online
(10.5 ms, so 19.1 to 20.3 ms) plus the clock and network threads (2.8 ms a frame at 30 Hz): 22 to 23 ms of CPU a frame, about two
thirds of an M1 Max core.

## 10. VM recommendation

**What a copy needs:** one thread that keeps 30 frames a second with room to catch up after a stall (a copy whose hash comes 5 s late
is out), so its busy share must stay well under one core, about half at most; the clock and network threads add about 8% of a core.
The server program itself is light (`docs/investigacoes/2026-12-02/server-sizing/README.md`: about 3.4% of a core per 8-player room). Memory is
150 MB per copy; disk is the ISO (1.26 GB), the Linux game (55 MB), the ELF and `mods/`, about 1.5 GB in all.

**How fast a cloud vCPU runs this code** decides everything below: on the VM, `sh tools/headless_cost.sh` (the Linux build, the ELF
and the ISO in place) gives the offline 8-monster frame; multiply it by 13.5 / 8.2 for the copy online. The VM is right when that is
under 16 ms a frame (half a core at 30 Hz) for 8 monsters, and the 16-monster estimate (1.9 times the game thread) is under 33 ms with
room to spare.

**Measured (section 9): offline on each shape, times the online factor measured on a C4D core (1.59):**

| Machine | Copy online, 8 monsters | 16 monsters (game thread x 1.82 to 1.93, plus clock and network) | Price a month |
|---|---|---|---|
| `t2d-standard-2` | about 21 ms: misses the 16 ms bar | 36 to 38 ms: more than a 33 ms frame | $61.68 |
| `c4d-standard-2` | 13.26 ms measured online (on `c4d-standard-4`, the copy alone on its core): under the bar | 22 to 23 ms: fits, two thirds of a core | $65.61 |
| `c4-standard-2` | about 15.4 ms: just under the bar | 26 to 27 ms: fits, little room | $70.71 |
| `c4d-standard-4` (2 cores) | as `c4d-standard-2`, one copy per core | as `c4d-standard-2` | $133.77 |
| `c4d-highcpu-2` (same core, 3 GB) | as `c4d-standard-2` (not run) | as `c4d-standard-2` | $55.40 |

Prices: on-demand `us-east1`, 730 hours, vCPUs and memory only (no disk, no egress), from the Cloud Billing Catalog API (Compute Engine,
service `6F81-5844-456A`: the "T2D AMD", "C4D" and "C4 Instance Core/Ram running in Americas" SKUs priced for `us-east1`) on 2026-12-06,
with each shape's vCPUs and memory from `gcloud compute machine-types describe`. C4D and C4 boot only from Hyperdisk, billed apart.

So one room of 8 (and of 16 after D2) fits one C4D core: `c4d-standard-2` or `c4d-highcpu-2` (the copy uses 160 MB). Two copies on a
2-vCPU C4D share one core (11.9 ms each offline, about 18.9 ms online, over the bar), so two rooms want `c4d-standard-4`, two cores.
T2D misses for one room. Not measured: the clock thread's yield spin cut (about 7% of a core, most of the paced extra may be there:
unpaced the factor is 1.23) and 12 or 16 monsters on a cloud core.

**Machine types** (GCP `us-east1`, where `wotlane-server` runs now; on-demand per month, 730 h, from the billing catalog through
gcloud-compute.com; to check when provisioning):
- **T2D** (AMD EPYC Milan, 2.8 GHz all cores, 3.5 GHz max): one vCPU is one whole core (no SMT), so each copy gets a core of its own.
  `t2d-standard-2` (2 cores, 8 GB) $61.68, `t2d-standard-4` $123.36. No sustained-use discount.
- **C4D** (AMD EPYC Turin, 3.5 GHz all cores, 4.1 GHz max): the fastest single thread of these, but SMT: `c4d-standard-2` ($66.93) is
  two threads of one core, room for one copy only.
- **E2 standard** (`e2-standard-2`, $48.92): vCPUs are hardware threads on whatever CPU generation the host has, shared by Google's
  dynamic resource management; a busy thread can wait for a core. Not for a copy that referees.
- The current `e2-micro` (a shared core, a quarter of a vCPU sustained) cannot run a copy.

| Rooms | 8 monsters | 16 monsters (after D2) |
|---|---|---|
| 1 | `t2d-standard-2`, $62 a month: the copy on one core, `wotm_server` and the system on the other | `t2d-standard-2` if the measurement above clears 16 monsters on a T2D core; else `c4d-standard-2` (one faster core) |
| 2 | `t2d-standard-2`: one core per copy, the server's few percent beside them | `t2d-standard-4`, $123 a month (two cores for the copies, two spare) |

So 1 to 2 rooms of 8 is about $62 a month on one VM. Two rooms of 16 is about twice that, above "tens of dollars"; that choice waits
for D2 and the VM measurement.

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

1. **Headless game and its Linux build** (this design's PR, on `wip/browser`): `WOTM_HEADLESS` (the runtime seam, unpaced frames, no
   sound output, a `[headless]` cost line, the exit with its match), the GCC build of the runtime, `tools/build_runtime_linux.sh`,
   build_linux's simulation id, `tools/headless_cost.sh`. Proof: `tools/headless_check.sh`, the same state on every compared frame as
   a hidden-window run (1,719 frames).
2. **The server's copy** (on `sightama/spectate`, #301): `quorum::judge` with a referee, the copy as the only donor, the `Score`
   message and each holder's kills and deaths, the spectator entry the server makes for it, the child process, the lag and failure
   rules of sections 5 and 7. Unit tests in `wotm_net_test.cpp` (`servers_copy`, `child_process`, `quorum_referee`, `proto_score`).
   Proofs end to end, all on this Mac, silent:
   - `tools/copy_selftest.sh --members 2 --join-after 30`: two native members and a native joiner; each one's state equal to the
     copy's on every frame both ran (2,676, 2,678 and 1,746 frames, 32 MB hashed per frame), the joiner's state from the copy alone, no
     member upload.
   - `tools/copy_selftest.sh --members 2 --desync-at 600`: the member made to differ is taken out by the copy's verdict, the other
     member and the copy play on.
   - `tools/browser_mp_test/server_copy.mjs --members 2 --browser chrome --firefox 1 --native`: the installed Chrome, Firefox and a
     native member, then a Chrome joiner: no desync on any hash window, the joiner's state from the copy alone, 15 of 15 checks.
   - `server_copy.mjs --members 3 --browser chrome --desync-at 600`: the Chrome member made to differ is taken out, 11 of 11 checks.
   - `tools/linux_bits.sh` and the Linux build as the copy in a match (section 8).
3. Then: restart a copy that left through the spectator's road in (the room's state from two members, refereeing again once its
   hashes match); the world fighting with bots and no human (the always-on world); the server clock (section 11).
