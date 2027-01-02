# The server copy's cost with thin streams (2026-12-08)

Is the copy's thin-stream work a real limit at 16 seats, or was the copy falling behind on the server clock (#425's A/B) this Mac's
load? Measured with `tools/thin_copy_cost.sh` on the M1 Max, in an exclusive heavy-run slot, two rounds in rotating order, 90 s per run.
Every run is `tools/headless_cost.sh`: headless, silent, unpaced, 30 Hz, AI on every seat, Tsunopolis, the copy's view
(`WOTM_LOCALPLAYER=1`). The thin runs use `WOTM_THIN_STREAM=1` with no match, which now takes its followed seats from
`WOTM_THIN_SEATS` (nothing is sent; the server's packing is not the copy's cost).

## CPU per frame, offline

Process CPU per frame (all threads), median of the 600-frame windows, mean of the two rounds; the parts from the `[thin]` lines.

| Setup | 8 seats | 16 seats |
|---|---|---|
| the game alone (no capture) | 7.66 ms | 10.92 ms |
| seat 1 captured and recorded | 7.91 ms (record 0.21) | 12.03 ms (record 0.20) |
| every other seat followed too | 10.11 ms | 16.43 ms |
| the same, area of interest 1500 | 9.50 ms | 15.99 ms |

Every other seat followed (the worst case: each thin client on a different seat), 16 seats: the other 15 seats cost 4.40 ms a frame,
of which recording 2.43 ms and collecting the 12 chase cameras' scenes 1.60 ms; at 8 seats 2.20 ms (recording 0.89, 4 chase cameras
0.41). Seat 1's own capture costs 0.25 ms at 8 seats and 1.1 ms at 16. The area of interest saves 0.4 to 0.6 ms (smaller records; the
cut itself is cheap).

## Against the 33 ms frame

A C4D core runs this code as fast as an M1 Max core, and a copy paced at 30 Hz online costs about 1.59 times its unpaced offline frame
on a C4D core (`docs/investigacoes/2026-12-05/server-sim/README.md`, sections 9 and 10; measured at 8 monsters with no thin streams,
so applying it here is an estimate). Its rule for a copy: busy at most about half a core, so that it catches up after a stall (a hash 5
s late takes it out).

| Fight, every seat followed | Offline | Online, estimated (x 1.59) | Share of one core at 30 Hz |
|---|---|---|---|
| 8 seats | 10.1 ms | 16 ms | 49% |
| 16 seats | 16.4 ms | 26 ms | 79% |
| 16 seats, the game alone | 10.9 ms | 17 ms | 52% |

So 16 seats with every seat streamed fits one core (26 of 33 ms) but not the half-core headroom; 8 seats sits at the bar. With fewer
thin clients the cost falls by about 0.3 ms a frame per followed seat. In #425's A/B the copy fell behind on the server clock in both
plain wip/browser and #425 at loads of 17 to 37, and kept 30 fps in every run of both at load 11 to 12: there the limit was this Mac's
other work. On a dedicated core the 16-seat worst case leaves about 7 ms a frame, a thin margin for catching up.

## Cheapest cuts, at 16 seats with every seat followed

| Cut | Saves on the game thread | What it costs |
|---|---|---|
| Record on a second thread (the snapshot is the copy's own once captured; its particle RAM is a shadow copy) | about 2.6 ms (all recording): 16.4 to 13.8 ms offline, about 22 ms online | a thread and a queue of one frame per seat; the frames leave one frame later; about 100 lines in `wotm_thin.inc` |
| Chase seats every second frame (15 frames a second for their thin clients) | about 1.8 ms (half of the chase collection and of their recording) | those seats' thin clients see 15 fps (interpolation would hide some of it) |
| Every other seat at 15 frames a second | about 2.2 ms | the same for seats 2 to 16 |

The second thread keeps every client at 30 fps and takes the most off the game thread, which is what has to keep up; it brings the
16-seat worst case near the half-core bar (22 ms of 33 online). The frame-rate cuts are a few lines each and can follow if more is
needed. None of these is needed for 8 seats today.

## The recording on a second thread (built)

The copy now records its thin streams on a second thread (`wotm_thin.inc`, `Recorder`): the game thread hands each seat's frame over
once it holds nothing the game changes later, and the thread records and sends them in order, at most 2 frames behind (the one it
records included). When the copy's match stops (`netFail`) or the copy exits, the frames handed over are sent and the thread is
joined first (`Recorder::finish`, `wotm_ordered_worker.hpp`); the server ending its copy with SIGTERM at the fight's end drops the
frames still in hand (at most 2).
`tools/thin_record_check.sh` (16 seats, every seat followed, 60 s): 28757 seat frames recorded on the thread, none different from the
game thread's recording of the same frame (`WOTM_THIN_CHECKTHREAD`), and the state hashes of a threaded run and one recorded on the game
thread (`WOTM_THIN_RECORDSYNC=1`) identical over 1811 frames.

Before (`WOTM_THIN_RECORDSYNC=1`) and after, `tools/thin_copy_cost.sh` in an exclusive slot, alternating, two rounds each (8 seats: one
round before). Process CPU counts the recording thread too, so the measure here is the game thread's: the copy runs unpaced, as fast as
its game thread allows, and its frame time is 1000 / frames a second.

| Every seat followed | Before: frames/s, game thread a frame | After | Saved on the game thread |
|---|---|---|---|
| 8 seats | 108.9, 9.18 ms | 113.8, 8.79 ms | 0.4 ms |
| 8 seats, area of interest 1500 | 107.9, 9.27 ms | 112.9, 8.86 ms | 0.4 ms |
| 16 seats | 58.1, 17.23 ms | 73.6, 13.59 ms | 3.6 ms |
| 16 seats, area of interest 1500 | 61.0, 16.39 ms | 69.8, 14.34 ms | 2.1 ms |

The game alone (no capture) varied between rounds by 5% (83.7 to 92.9 frames/s at 16 seats), so the differences are good to about half a
millisecond. Process CPU per frame stays where it was (16.4 to 17.2 ms at 16 seats): the work moved, it did not shrink. At 16 seats with
every seat followed the game thread goes from about 27 ms a frame online to about 22 ms (x 1.59), 65% of a core; the recording thread adds
about 2.6 ms a frame on another core (or the other thread of the same core on a 2-vCPU shape, which is slower: section 9 of the
server-sim README measured two copies on one core's two threads at 1.45 to 1.57 times each).


## Sharing record()'s work between a frame's seats (measured 2026-12-29, dropped)

The idea: what `record()` writes the same for every followed seat (palettes, particle RAM ranges) is encoded once a frame and copied to
each seat. A bench (`WOTM_THIN_RECORDBENCH=5`, commit 827e100a on the local branch sightama/thin-record-shared, not pushed) timed
`record()` alone in thread CPU time on recorded frames of a 30-seat offline fight on the dense CENTRAL (128 MB build, `WOTM_PAST16=1`,
every seat followed), 5 repetitions a sample, part by part, and counted each part's bytes that are the same as an earlier seat's.

| Seats | Savings on (area of interest 1500, quantized palettes): ms a seat, median (reps) | Savings off |
|---|---|---|
| 1 | 0.318 (0.242 to 0.393) | 0.267 (0.253 to 0.340) |
| 8 | 0.232 (0.199 to 0.266) | 0.236 (0.232 to 0.279) |
| 16 | 0.198 (0.189 to 0.227) | 0.232 (0.211 to 0.262) |
| 30 | 0.229 (0.220 to 0.251) | 0.210 (0.197 to 0.262) |

A seat costs about 0.2 to 0.23 ms, not the 0.4 ms estimated before. At 30 seats the part the same as an earlier seat's is 0.173 ms a seat
with the savings on (palettes 0.132 ms, 90% of their bytes the same; items 0.047 ms, 60%; particles 0.029 ms, 90%) and 0.159 ms with them
off: under the 0.2 ms a seat that would pay for the change. The cache keyed palettes by object, and no palette was ever the same object
as an earlier seat's (0%: each chase seat's snapshot has its own palette objects), so only the particle ranges were shared: 0.229 to
0.222 ms a seat with the savings on, 0.210 to 0.185 off. Every seat's bytes stayed identical to the unshared recording. Keying palettes
by content would need a hash of each one, about the cost of encoding it. Dropped.
