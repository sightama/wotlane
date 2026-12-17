# Does one laggy member lag the others? A local audit of the shipped defaults

Lane's goal: one laggy client never lags the others. This audit measured it locally on wip/browser 1a323698 (simulation id
`wl-76f3268d835c828a`), with the defaults that ship: the server clock (`--server-clock`), the copy's thin stream (`--thin-stream`), and
the page's stream-first joins and desync repair (on by default since #506). Nothing touched prod.

## Setup

`tools/browser_mp_test/latency.mjs --world --clock --thin --players 5 --join-after 40 --secs 120 --browser chrome --unlock-frames`: a
local `wotm_server --world --world-bots` with the server's own copy, an 8-seat world fight at 30 Hz with bots in the seats nobody
holds, and headless, muted Chrome tabs pressing Space now and then (each a latency probe; the game's AI plays every seat). The script
for all runs: `/tmp/globallag/audit_runs2.sh` (kept below).

- **clean:** P1 to P4 start the fight, P5 joins 40 s in; every link 60 ms round trip, 15 ms jitter.
- **bad:** the same, with P3 on a bad link (250 ms round trip, 300 ms jitter, 3% loss, 256 kbit/s uplink: `--rtt`, `--jitter`, `--loss`,
  `--uplink`) and P4 a starved CPU (`--player-env 4:WOTM_FRAMESPIN=22`: 22 ms burned per 33 ms frame).

P1 and P2 are the members measured. Each run held every heavy-run slot (`--exclusive`).

**Eight tabs saturate this Mac.** A first round with 8 real tabs (7 starters and a joiner) had `cpu_pressure=critical` in all 182
page reports, the game threads busy 32 ms of each 33 ms frame, 400 to 450 ms of input latency and up to 9 frames of delay with every
link clean: it measured the Mac, not the netcode. With 5 tabs every page presents at 60 Hz (frame pacing p95 16.7 ms) and keeps 30
game frames a second, though macOS still reports serious to critical pressure, so two runs of each case show the noise.

The harness gained what this needed: `net_lagproxy.py --loss` and `--uplink`, and in `latency.mjs` `--loss`, `--uplink`, a per-player
`--jitter` list, `--player-env`, `--join-after` and `--thin`; its summary adds each player's network waits, the frames rollback redid
and the worst window's frame pacing.

## Results: the measured members (P1, P2)

| Run | Start delay | Input latency, mean (ms) | Delay stage (ms) | Delays seen | Worst window p95 (ms) | Network waits (count / s) | Frame pacing p95 | Game fps |
|---|---|---|---|---|---|---|---|---|
| clean1 | 3 | 165.9 / 164.2 | 98.1 / 98.3 | 0, 2-5 | 239 / 241 | 943 / 5.3, 707 / 5.9 | 16.7 | 30 |
| clean2 | 3 | 168.7 / 171.1 | 95.6 / 96.4 | 2-5 | 414 / 254 | 1025 / 7.1, 1057 / 6.8 | 16.7 | 30 |
| bad1 | 4 | 137.1 / 146.3 | 70.9 / 77.1 | 0-4 | 237 / 351 | 627 / 4.0, 1183 / 8.3 | 16.7 | 30 |
| bad2 | 5 | 144.4 / 143.2 | 71.4 / 74.3 | 2-5 | 1326 / 1343 | 1280 / 10.0, 835 / 6.2 | 16.7 | 30 |
| bad3 | 6 | 159.1 / 158.5 | 85.9 / 85.7 | 0-6 | 1473 / 964 | 945 / 6.9, 1013 / 7.9 | 16.7 | 30 |

The bad members themselves: P3 had 576 to 715 ms of input latency at a delay of up to 15 frames and was taken out for falling behind
the clock in every bad run; P4 was demoted to the stream in every bad run (1 to 2 network waits, no rollback after it).

## Findings

**During the fight, no cross-member lag.** With a member on a bad link and another starved, the clean members' input latency, delay,
network waits, frame pacing and game rate stay within what the clean runs show; their latency is even a little lower (137 to 159 ms
against 164 to 171), most likely because the starved member, once on the stream, leaves the shared Mac more CPU. The server clock
seals without waiting for anyone, each member's delay advice follows its own path, and the slow members are demoted or taken out on
their own.

**At the fight's start, the bad member costs the others a little.**
- **The start delay is the largest member's** (`proto::startDelay`: "the delay everyone starts with: the largest player's"). It was 3
  frames in the clean runs and 4, 5 and 6 with P3's link. Each member's own advice then takes it down: in bad3, P1 started at 6, was at
  4 about 3 s after the clock started moving, 3 at 12 s and 1 at 17 s. That is up to 3 frames (100 ms) more input delay for the first
  few seconds, and 1 frame for about 10 s more.
- **The clock waits up to 3 s for every member's first frame** (`clockStartWaitMs`). Every run hit the cap (`event=clock_start ...
  ms=3004 to 3044 all=0`), clean ones too: some page is always slow to draw its first fight frame here. A press during that wait takes
  as long as the wait: the 1.3 and 1.5 s worst windows of bad2 and bad3 are each the fight's first report window. Nothing in the data
  ties that wait to the bad member; the clean runs had the same wait and pressed less inside it, by chance.

**The copy fell behind once (bad2), and took the streamed seats with it.** Right after P4 was demoted to the stream (the copy draws its
seat) and P5 joined on the stream, the copy dropped to 22.5 frames a second over frames 600 to 1200 and was taken out
(`event=sim_gone why=behind`). Without the copy, thin seats cannot play, so the server took out P4 and P5, though P5 was a healthy
joiner not yet promoted. The copy used 15.7 ms of CPU per 33 ms frame and waited less for sealed frames than in bad1 (5.4 s against
about 10 s per 600 frames), so about 12 s of that 26.7 s window are not its own work: most likely it was descheduled on this
saturated Mac. In bad1 (same demotion and join) it kept 30 frames a second; in bad3 it dipped to 25.7 and caught up (35.8) with P5
promoted normally. In prod the copy runs on its own VM, which this audit did not measure.

## What is left
- **Per-member start delay on the server clock.** Each member could start at its own delay (its own round trip's `playerDelay`) while
  the frames before the largest one stay neutral for everyone, as they are now. That removes the start cost above. It changes what
  the `Start` message means per member, so it is a design decision for Lane before any code.
- **The 3 s start wait** is by design (one slow device holds the start back at most that long); a shorter cap trades it against
  pages that draw their first frame slowly.
- **The copy's headroom in prod** with demoted members and stream-first joiners being drawn (a check on the copy VM, not done here).

## The run script

```sh
#!/bin/sh
# Laggy-member audit, 5 real tabs: an 8-seat local world (bots in the 3 free seats), server clock and thin stream as in prod, headless
# muted Chrome. P1 and P2 clean (measured), P3 the bad link, P4 a starved CPU, P5 joins 40 s in. Usage: sh audit_runs2.sh clean1 bad1 ...
set -u
cd "$LA" || exit 1   # a worktree with runtime/ built (build_runtime.sh), runtime/web_dist (build_web.sh) and wotm_server (test_net.sh notest)
common="--world --clock --thin --players 5 --join-after 40 --secs 120 --browser chrome --unlock-frames --site runtime/web_dist --data /tmp/globallag/webdata --runtime runtime --rtt 60 --jitter 15"
bad="--rtt 60,60,250,60,60 --jitter 15,15,300,15,15 --loss 3:3 --uplink 3:256 --player-env 4:WOTM_FRAMESPIN=22"
for run in "$@"; do
    extra=""
    case $run in bad*) extra=$bad ;; esac
    caffeinate -i heavy-run --exclusive -- gtimeout 900 node tools/browser_mp_test/latency.mjs $common $extra --out "/tmp/globallag/a2_$run" \
        > "/tmp/globallag/a2_$run.txt" 2>&1
done
```
