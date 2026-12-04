# Server sizing, visitor counts and the idle VM CPU (2026-12-02)

Limitations 3.5 (one single-threaded server, input history in a `std::map`), 5.1 (one e2-micro) and 5.2 (no analytics).
Base: `origin/wip/browser` (tip `0bb77c7f`) plus the branch `sightama/wotlane-server-infra`.

## Summary

- **CPU per room is small and close to linear.** One 8-player room costs about 3.4% of one core on loopback; 4 rooms about 9.4% in
  all; 8 rooms about 18%. An idle server costs 0.05%.
- **Memory is not a limit.** 2 to 3 MB resident for 1 to 8 rooms, flat from a 60 s match to a 300 s match.
- **The flat ring buffer is not needed.** The "15 to 18 MB per 5-minute room" estimate in the global-world doc is wrong:
  `Server::tickMatches` calls `InputTimeline::discardBefore` with the oldest frame every member has acknowledged, so the map holds
  seconds of input, not minutes. Item 3 closes with no code change.
- **Visitor counts** now reach the journal (this branch). Nothing changes for players.
- **On the VM, Caddy costs more than the server.** The deploy owner's run of the first probe version (upper bounds) shows a 2-player match
  at Caddy 4.5% and `wotm_server` 3.2% of one vCPU, so the loopback numbers understate the VM's cost per match; plan for 3 simultaneous
  matches on the e2-micro until an 8-player match is probed.
- **The idle VM is idle inside.** The same run shows 99.5% idle and `wotm_server` at 0.14% of a vCPU with no players, so the 28 to 34% in
  Cloud Monitoring is not in-guest CPU work (hypothesis 4 below). `tools/server_vm_probe.sh` stays as the read-only check, and the
  reference for an 8-player match.

## 1. Server load measurements

Setup: local build of the server (`tools/test_net.sh`), `tools/load_server.sh --ws` (bots play real lockstep input at 30 Hz over the
server's WebSocket on loopback), `heavy-run`, no browser, one match per room. CPU is the server process's CPU time from `ps` divided by the
wall time of the run (about 5 s more than the match, for lobby setup and teardown). Memory is the peak resident size sampled once a second.
Raw outputs: `run_*.txt` in this folder.

| Run | Match length | Server CPU time | Share of one core | Peak resident memory | Frame wait p99 / max |
|---|---|---|---|---|---|
| idle, no clients | 65 s | 0.03 s | 0.05% | 1.3 MB | n/a |
| 1 room x 8 | 60 s | 2.24 s | about 3.6% | 2 MB | 0.1 ms / 6.6 ms |
| 4 rooms x 8 | 60 s | 5.31 s | about 8.5% | 3 MB | 0.0 ms / 4.7 ms |
| 8 rooms x 8 | 60 s | 11.36 s | about 18% | 3 MB | 0.0 ms / 2.9 ms |
| 1 room x 8 | 300 s | 10.29 s | about 3.4% | 2 MB | 0.2 ms / 17.8 ms |
| 4 rooms x 8 | 300 s | 28.69 s | about 9.4% | 3 MB | 0.1 ms / 16.8 ms |

Every match finished with no failure. Per room the cost is 2.4 to 3.6% of a core (shared fixed cost makes the 4 and 8 room runs cheaper per
room).

What these numbers do not include:
- Caddy and Cloudflare per message. Behind them every `Inputs` message is a TLS WebSocket frame handled by Caddy, which is probably more
  than the relay itself. This is the first thing to measure on the real VM (probe below, compare Caddy's CPU with the server's).
- The network. The server sends each client up to 100 to 200 `Inputs` messages a second (global-world doc 3.9 estimates 10 to 25 KB/s down per
  player with 8 in a room). That estimate is not measured here; egress, not CPU or memory, sets the cost at scale (section 3).
- Real clients, which resend and stall; bots are well behaved.

## 2. The input history does not need a ring buffer

`InputTimeline` (`native/net/wotm_lockstep.hpp`) keeps one `std::map<uint32_t, PadState>` per player. The server trims it every tick up to the
oldest frame any connected member still needs (`m->inputs.discardBefore(oldest)`, `wotm_net_server.cpp`, the loop after `sendInputs`). A
member who falls behind keeps frames alive only for as long as they are behind, and a member who left (`gone`) no longer counts.
The 300 s runs show it: resident memory is 2 MB for one room and 3 MB for four, identical to the 60 s runs. A flat buffer would save a
few hundred bytes of map overhead per room and change a class the clients share (`InputTimeline` is used by `wotm_net_client` too), so it
is not worth the risk. If a stalled member ever holds history for minutes, that is a lobby policy question (drop the stalled member), not a
data structure one.

## 3. Sizing the e2-micro

Facts from the repo and docs (not re-verified on the VM): e2-micro in us-east1-b, about $9.76 a month (coord `STATE.md`), 482 to 492 MB
available during a 2-browser match plus 1 GB swap, Caddy and Cloudflare in front. GCP documents e2-micro as a shared-core machine with
2 vCPUs and a sustained share of a quarter of a vCPU, bursting above it; check the current machine-type page before relying on that number.

- **Memory:** the server uses 3 MB for 8 rooms. Memory is not what fills the VM; Caddy, the guest agent and the page's static files are.
  Not a limit before 100 rooms.
- **CPU:** on loopback the server costs 3.4% of a core per 8-player room, but the VM says more (section 5, old probe): a 2-player match
  cost Caddy 4.5% and the server 3.2% of one vCPU, at most (the old probe's own spawn cost is in those numbers). Caddy costs more than the
  server, and the VM's cost per match is above what loopback predicts for a bigger room, so the loopback numbers do not carry over
  directly. A 2-player match is therefore already about 7.7% of a vCPU, and the quarter-vCPU sustained share would be used by about 3 such
  matches. Treat **3 simultaneous matches** as the proven ceiling on an e2-micro until the new probe is run during an 8-player match, and
  anything above that as untested. The cost of one 8-player room on the VM is the number to get next.
- **The server's own caps:** 16 open lobbies (`--lobbies`), 8 players each. The cap is not what limits the VM.
- **Egress:** the cost grows with players, not rooms, and is not measured here. Using the doc's 10 to 25 KB/s per player, 32 players is
  0.3 to 0.8 MB/s. Check the current egress price on the GCP pricing page for the exact cost; I could not read a price in this session and do
  not quote one.

When to upgrade (each is a reading the probe or Cloud Monitoring gives):
1. The probe's `steal` or CPU `some` pressure is above a few percent while players are in matches, or the VM's CPU stays above its sustained
   share for a whole match. Move to a machine with a dedicated vCPU (an e2-standard-2 or similar). Read its price from the GCP calculator.
2. More than about 3 matches at once is a normal peak (the journal's `visitors` lines and the match counts show it).
3. The latency to the players is the problem rather than the load: a second VM in another region helps there (limitation 3.6), a bigger
   VM does not.
A bigger VM does not make the single server process faster; the first scaling step is one process per few rooms (each process takes its own
`--port` and `--ws-port`, with Caddy routing by path or hostname).

## 4. Visitor counts in the journal (limitation 5.2, step 1)

`native/net/wotm_net_visitors.hpp` and a few lines in `wotm_net_server.cpp`. Every browser `/lobby` WebSocket is counted when it opens.
The journal (`journalctl -u wotlane-server | grep visitors`) gets one line an hour and one when the UTC day ends:

    visitors day=2026-12-03 connections=41 visitors=9 countries=BR:2,DE:1,US:6

- `connections`: lobby sockets opened that day. `visitors`: distinct clients (by the address the proxy reports, or the peer when there is
  no proxy). `countries`: distinct clients per Cloudflare country, `-` when the header was missing.
- **No personal data:** clients are told apart by a hash of the address with a random 64-bit salt drawn at the start of each day and dropped
  at its end. The set of hashes is in memory only, is freed at the day change and is never written. The address is not logged. (The process
  still holds peer addresses in memory for its lobbies, as it did before; the counter adds nothing identifying to the journal or the disk.)
- **Bounded memory:** the set remembers at most 100,000 distinct clients a day (about 4 MB). Past that a connection is only counted, and the
  line gets `untracked=N` (the number of new clients not remembered), so `visitors` is then a lower bound. Countries must be a two-character
  upper case code (or `T1`), anything else is `-`, so the line has a bounded number of countries.
- **Header trust is unchanged:** the address is what `proto::clientAddress` already used for removals: the TCP peer, or the proxy's
  `CF-Connecting-IP` / `X-Forwarded-For` only when the peer is the local Caddy. Through Cloudflare that header is Cloudflare's; on the direct
  hostname (`ws.playwotm.com`, Caddy without Cloudflare) a client can send its own `CF-Connecting-IP`, which Caddy passes on. A forged header
  can therefore inflate `visitors` up to the cap but cannot grow memory past it. Making Caddy drop or overwrite that header on the direct
  hostname is a change in the (private) Caddyfile for the deploy owner; it would also tighten the owner's address-based removals.
- **What it cannot do:** it is a count of lobby connections, so it approximates page loads. A page that never reaches `/lobby` (an
  unsupported browser, a `?WOTM_MATCH` link, an offline click) is not seen. A restart empties the set; the server logs a `visitors (shutdown)`
  line when it stops cleanly, so a deploy loses at most the clients between the last hourly line and a crash. Distinct visitors cannot be
  added across restarts (the same client counts again), so take the largest `visitors` of the UTC day and add `connections` across the
  restarts. It is a trend, which is what the global-world doc asked for; Cloudflare `Analytics:Read` (step 2 there) gives true page loads.
- A clock stepped back across midnight is ignored (a day only moves forward).
- Tests: unit tests in `wotm_net_test.cpp` (counting and countries, a fresh salt each day, a clock stepping back, country codes, IPv6, the
  limit), and `server_counts_browser_lobby_connections_as_visitors`, which opens real sockets: a browser `/lobby` is counted, a `/match` socket
  and a native TCP client are not.

## 5. The idle VM CPU (limitation 5.1): what is known and how to settle it

Known from the global-world doc: Cloud Monitoring shows the VM's CPU at 28 to 34% a day since 2026-11-13, also on idle days; `top`
shows nothing using it (load average 0.04); `wotm_server` itself used 2 h 35 min of CPU in 4 days 23 hours (2.1% of one vCPU). Measured
here: an idle server costs 0.05% of a core on this Mac, which shows the polling is not the cause on that scale (the VM's 2.1% was measured
before `wotm_server` started waiting 100 ms instead of 5 ms while nobody is connected, commit `3e5b5c59`; once that is deployed the figure should fall).

**What the VM showed.** The deploy owner ran the first version of the probe on the VM. Those numbers are upper bounds: that version
started hundreds of short processes inside its sample and counted them (the current version does not). Idle (no players): 99.5% of all
vCPU time idle, `wotm_server` at 0.14% of one vCPU. A 2-player match: 95.3% idle, Caddy 4.5% and `wotm_server` 3.2% of one vCPU. So in the
guest almost nothing runs when idle, and Cloud Monitoring's 28 to 34% is a number the guest does not see: hypothesis 4 below, probably
how the metric treats a fractional-core machine. It is not a sign of work to remove, and not a number to size by. What is still open is
why a 2-player match costs the VM this much (Caddy's share included) compared with loopback; the new probe, run during an 8-player match,
gives the figure without its own cost.

I cannot read the prod VM myself, so the cause of the Monitoring number is still unproven. The hypotheses, in the order I would check them:

1. **The metric is relative to something other than what `top` sees.** On a shared-core machine the hypervisor can charge the guest for
   time the guest does not see as busy, and `steal` in `/proc/stat` shows part of it. Reading: the probe's section 1 shows steal above a
   few percent with an idle `idle` share.
2. **Another process.** The guest agent, the Ops Agent (if installed), `journald` or Caddy. Reading: the probe's section 2 (CPU used per
   process during the sample) and section 6 (CPU time since boot) name it.
3. **Swap.** With 482 to 492 MB available and 1 GB of swap, `kswapd` or page-ins cost CPU and I/O wait. Reading: section 3's `pswpin`
   and `pswpout` during the sample, and section 4's memory pressure.
4. **The 28 to 34% is the constant, unexplained base** of a fractional-core machine in Cloud Monitoring and nothing is burning it. Reading:
   sections 1 and 2 are all near zero while the monitor still says about 30%. Then the monitor's number is not a guide for sizing and
   the in-guest numbers are.

What the deploy owner can run (read-only, no restart, no change):

    ssh <vm> 'sh -s -- --seconds 120' < tools/server_vm_probe.sh

Run it twice: once with no players, once while a match is in progress (the second run also gives the real Caddy plus server cost per room
for section 3). Paste the output back. `journalctl` may need `sudo` for the `visitors` lines; the script says so when it is refused.
The probe reads `/proc`, `ps`, `systemctl show` and `journalctl` only and writes no file (it keeps the samples in memory). It reads the
process list with one `cat` and one `awk` each time, so it adds almost no CPU inside the sample. Its blind spot is a short-lived child
process that starts and ends inside the sample: that CPU shows in section 1 but in no process line of section 2.

## 6. 8-player matches on the VM, and Caddy's cost with TLS

The deploy owner ran the fixed probe (`tools/server_vm_probe.sh`) on the prod e2-micro (2 vCPU):

| Run | VM idle | `wotm_server` | Caddy | Notes |
|---|---|---|---|---|
| 8 native bots, full 30 Hz match, no TLS | 94.4% | 9.2% of one vCPU | not in the path | no swap |
| 8 browser tabs through Caddy over wss | not recorded here | 5.7% | 5.4% | the tabs ran 4.7 of 30 frames a second, so this is a fraction of a full match |

The bots have no TLS, so the first row has no Caddy cost, and the tabs were far too slow to show Caddy's cost at the full rate. A server
under 8 bots at 30 Hz costs the server about 9.2% of a vCPU, 2.7 times the loopback figure on this Mac (3.4%). The cause is not separated
here: a slower e2-micro vCPU is the likely part, and the bots there came over the internet, not loopback.

To measure Caddy at the full rate, `tools/load_wss.sh` plays the bots' matches over wss:// the way a browser connects: the bots speak plain
WebSocket to a local tunnel (`tools/wss_tunnel.py`) which rewrites the Host header and speaks TLS to the server, so Caddy sees TLS WebSocket
upgrades and TLS frames at the bots' full rate. TLS stays out of the netcode library on purpose; the tunnel is a tool. Certificates are always
checked (the system's authorities, plus `--cafile` for a local Caddy). Run it from a machine other than the VM:

    sh tools/load_wss.sh --lobby <vm-host>:7899 --wss wss://<ws-host>/match --groups 1 --bots 8 --seconds 60
    sh -s -- --seconds 60 < tools/server_vm_probe.sh      # on the VM, at the same time (ssh <vm> 'sh -s -- --seconds 60' < tools/server_vm_probe.sh)

**The rate check.** A slow client (a busy machine, a slow tunnel) sends fewer frames than a real match and makes the server and Caddy look
cheaper. The load tool measures the rate each match really ran at (frames over the time the loop took) and prints the slowest against the
nominal one: `frame rate min 30.0 of 30.0 Hz (100%)`. `load_wss.sh` ends with a `check:` line and **exits 1** unless every match was
played, the tunnel refused nothing and the slowest match ran at 95% or more of the nominal rate (`SLOW CLIENT SIDE` says the cost it shows
is understated). Only a run that passes counts for sizing. The script also caps the load it will point at a server (2 groups, 8 bots,
300 s, 3 rounds; `--force` lifts the caps).

The tunnel is one asyncio loop in one thread, so no TLS connection is used by two threads at once; it sets TCP_NODELAY on both sockets,
passes a half-close on where TCP has one and gives the other direction 2 s to deliver what is in flight, and refuses (and counts) a
certificate that does not verify, a request head over 64 KB and a server it cannot reach. It trusts the system's authorities plus
`--cafile`.

Local check (a real Caddy with its own throwaway authority, `sh tools/test_load_wss.sh`): 8 bots over wss for 8 s kept 100% of 30 Hz, 8
tunnel connections, 0 refused, about 337 KB up and 351 KB down in total (about 5.5 KB/s per bot).
