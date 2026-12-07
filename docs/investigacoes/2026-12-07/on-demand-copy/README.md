# The server's copy on its own machine, started on demand

Question: can the server's copy of a world fight (`wotm_server --sim-exe`) run on a different machine than `wotm_server`, so the
expensive VM runs only while someone uses the world and the rest (site, lobby, private matches, voice, accounts) lives on a small
always-on VM? Budget: about 20 USD a month for everything.

Answer: yes. The copy host (`wotm_server --copy-host`, `native/net/wotm_copy_host.hpp`, reference in `docs/ONLINE.md`, "The copy on
another machine") runs the copies on another machine over the internal network. Measured on two GCP VMs it adds about 1 ms of round
trip and nothing a member can see; a stopped copy VM is back and connected 19 to 20 s after the start call. The design for starting
and stopping it, the move of the site to the small VM and the monthly costs follow.

## What was built

- **Server** (small VM): `wotm_server --world ... --copy-secret-file <file> --copy-listen <internal IP>[:7779]` with no `--sim-exe`.
  With a copy host connected each world fight's copy runs there; with none the fight runs as before `--sim-exe` (lockstep, members as
  donors, the members' quorum), logged `event=sim_failed why=no-host`. The fight after the host connects gets its copy.
- **Copy host** (copy VM): `wotm_server --copy-host <server internal IP>[:7779] --copy-secret-file <file> --sim-exe <wotm> --sim-elf
  <SCUS_971.97> --sim-iso <iso> --sim-log <folder> [--copy-host-idle <minutes> --copy-host-idle-command <command>]`. It dials the
  server's copy port, retries every 2 s, and runs each copy as `--sim-exe` does on the server, pointed back at the server's address.
- **The copy port.** Copy hosts never use the public lobby port (it answers `ERROR copy-host-off`): `--copy-listen` binds a port of
  their own to the internal address, and the firewall takes it from the copy VM alone. It holds 4 connections at once, closes one
  that has not proved itself in 5 s, and after 5 wrong proofs in a minute refuses every `COPYHOST` until the minute is over.
- **Authentication.** A shared secret (16 characters at least), proved both ways over fresh nonces, one `COPYHOST` per connection:
  the host proves it to the server and the server to the host (the host runs programs on the server's word, so a stranger answering
  at the server's address must not be obeyed). Every line after the handshake carries an HMAC under a key from the secret and both
  nonces, with a line counter, so a relay can pass lines on or drop them but not make or replay one. The host passes a copy only
  `WOTM_*` and `PS2X_*` variables (no `LD_PRELOAD` and the like). The link is not encrypted (the copy's match token rides in it): it
  stays on the internal network, and the copy VM needs no external address at all.
- **Liveness.** Each side sends a sealed `COPY PING` after 2 s with nothing else to say and takes the other for gone after 6 s of
  silence, so a frozen VM or a link dropped without a reset is noticed in seconds (`event=sim_exit status=host-gone`), not when TCP
  gives up about 15 min later. A send that fails is a host gone at once.
- **Stops.** The server sends a retiring copy `COPY STOP`, then one `COPY KILL` 2 s later if the host has not said it ended, and gives
  it up 10 s after that (`event=sim_abandoned`). The host runs at most 2 copies at once and refuses a start whose `WOTM_NET` names no
  port; both come back as `COPY FAILED` (exit status 127 to the server).
- **The copy VM's own watchdog.** With `--copy-host-idle <minutes>` the host runs `--copy-host-idle-command` once (a poweroff) after
  that long with no copy run and none asked for, whatever the server did: a stop that was never sent, or failed, does not leave the
  VM billing.
- **Diagnostics:** `event=copy_view rtt_ms= hash_wait_avg_ms= hash_wait_max_ms= frames=` every diagnostics period, for the local copy
  and the remote one alike: the copy's round trip and how long the frames every member had hashed waited for the copy's hash.
- **Checks:** `wotm_net_test copy_host` and `copy_port` (a real copy host whose game is a shell script, and hand-made ones for what
  the real one never does: environment, the copy port and its caps and throttle, proof both ways, an impostor server, a relay
  slipping a line in or playing one back, the variables passed, stop at the fight's end, one kill, an exit, a copy that can't start,
  the host's limits, a host or a server that goes silent, a host that goes away mid-fight, one that comes late, a newer host, the
  watchdog, idle server) and `servers_copy_view`; end to end `sh tools/copy_selftest.sh --copy-host`.

## Measurements

The game in all runs: the AI on every seat, 8 seats (one or two humans, the rest bots), 30 Hz, the copy headless.

| Where | Copy round trip (`copy_view rtt_ms`) | Frames waiting for the copy's hash | Donor state to the joiner | Copy CPU per frame |
| --- | --- | --- | --- | --- |
| Mac, copy as the server's child (`copy_selftest.sh`) | 1 ms | none (81 frames judged) | 4.9 MB in 392 ms | 17-18 ms |
| Mac, copy host on loopback (`copy_selftest.sh --copy-host`) | 2 ms avg | none (82 frames) | 5.0 MB in 379 ms | 17 ms |
| GCP, e2-small server and c4d-standard-4 copy VM, us-east1-b, internal network | 1 ms (ping 0.28 ms avg, 1.8 ms max) | 0.26 ms avg, 3.1 ms max (89 frames) | 4.7 MB in 343 ms | 10.6-11.8 ms |
| GCP, the same pair, the fixed code (copy port 7779, heartbeat), `gcp_pair.sh all` | 2 ms (ping 0.44 ms avg, 2.4 ms max) | 0.23 ms avg, 5.2 ms max (112 frames) | 5.4 MB in 376 ms | 11.6-12.7 ms |

- Both local runs pass every check of `copy_selftest.sh` (the copy reached the fight, never left, its state hash equal to the
  members' on every frame both ran: 2508 frames for Ana, 1547 for the joiner; the joiner's state came from the copy alone; the copy's
  process ended with the fight). A first loopback run under load (a Docker build at the same time) showed 8 ms and 1065 ms for the
  donor state: load, not the link.
- On GCP the member and the joiner ran headless on the copy VM (on the server clock, so their frames are paced by the server), so
  their hashes and the copy's travel the same internal hop: the wait above is what the copy itself adds. The joiner (Cy) restored the
  copy's state, caught up 39 frames in 0.4 s and took its seat 3.0 s after joining. No desync, no `sim_desync`.
- **A host that goes away**, on the VMs: SIGTERM to the copy host mid-fight logs `event=sim_exit status=host-gone` and
  `sim_gone refereed=92 why=exited` at once; the members played on.
- **Cold start**, the copy VM (c4d-standard-4, Debian 12, the copy host as a systemd unit) stopped and started through the API, three
  tries (`boot_time.sh`): the start call returns after 8 to 9 s (RUNNING), and the server logs "a copy host connected" 19 to 20 s
  after the call (the polling over ssh adds about a second). The scripted run (`gcp_pair.sh boot`, ssh answering instead of the copy
  host): RUNNING after 8 to 9 s, ssh after 22 to 24 s.
- **Cost of these runs:** seven short lives of the pair (e2-small and c4d-standard-4, about 54 min of wall time in all, the c4d stopped
  part of it), boot disks deleted with the VMs, no snapshots, no addresses left: at most 0.20 USD at the list prices below (wall time
  times both VMs, two external IPs and the disks). `gcloud compute instances list`, `disks list`, `addresses list` and
  `snapshots list` on `playwotm` are empty after. The Compute Engine and Cloud Billing APIs were enabled on `playwotm` for this
  (free).
- **The fixed code on the VMs** (`gcp_pair.sh all`, the last row): the server listened for copy hosts on its internal address only
  (`copy hosts on 10.142.0.14:7779`), the host proved the secret there, the link stayed up on its pings through the 2 min fight, the
  copy refereed 116 frames, Cy took seat 5 from the copy's state 2.8 s after joining, no desync. The script's cleanup (`pkill -x
  wotm`) ended the copy with the members (exit status 143 before the fight's own end), so that run shows no stop by the server; the
  tests and the loopback run do. Restarts: RUNNING after 9 to 10 s, ssh after 23 to 24 s. That run cost about 0.03 USD (7 min).

Tools in this folder: `gcp_pair.sh` (create the pair, copy the files, one fight, fetch the logs, time a restart, delete; `all` does
everything and deletes on any failure), `boot_time.sh` (stop and start the copy VM, time until the server sees the host) and
`wotm-copyhost.service` (the copy host as a systemd unit). The first measured fight was run by hand; an
earlier version of `gcp_pair.sh run` left a background game holding its ssh session, so its joiner came after the world's rotation;
it now detaches every process (`setsid -f`) and its last run is the fixed-code row above. `boot_time.sh` and the unit file use the
copy port and the watchdog now but have not been run since.

## Start and stop on demand

### Who calls the GCE API

`tools/copy_vm.sh start|stop|status|budget|enforce` on the small VM, called by `wotm_server` through `--copy-wake <script>
[--copy-wake-idle <minutes>]`. `wotm_server` keeps no cloud credentials and no HTTP client: it only decides when, and runs the script
detached (as it runs the copy today), capturing its output non-blockingly so failures carry their reason into diagnostics. The script
takes an access token from the metadata server (`http://metadata.google.internal/computeMetadata/v1/instance/service-accounts/default/token`),
passes the bearer header to `curl` via a lock-scoped mode-600 config file (`-K`) so it never shows in `ps`, and calls
`POST https://compute.googleapis.com/compute/v1/projects/<project>/zones/<zone>/instances/<copy VM>/start` (or `/stop`, or a `GET` of
the instance for its status): no gcloud on the e2-micro. Configuration comes from `/etc/wotlane/copy-vm.conf` (or `--config <file>`)
and/or `COPY_VM_*` environment variables (forwarded by `wotm_server` alongside `PATH`, `HOME` and `TMPDIR`).

### Service account

- A service account for the small VM, say `copy-waker@<project>.iam.gserviceaccount.com`, the VM's own (access scope
  `cloud-platform`; IAM does the limiting).
- A custom role `copyVmPower` with exactly `compute.instances.start`, `compute.instances.stop` and `compute.instances.get`.
- Bound on the copy VM alone, not the project: `gcloud compute instances add-iam-policy-binding <copy VM> --zone <zone>
  --member serviceAccount:copy-waker@... --role projects/<project>/roles/copyVmPower`. It can start, stop and read that one VM and
  nothing else. Confirmed in `playwotm` (two temporary e2-micro VMs, 6 min wall time, under 0.01 USD, all deleted after): `start` and
  `stop` through `tools/copy_vm.sh` over the metadata server work with this single-instance binding and need no disk IAM binding;
  reading an unbound VM returns `forbidden` (403).
- Threat note: any process on the small VM (Caddy, coturn, the accounts service) can read the VM's metadata server token and start or
  stop the copy VM directly without going through the ledger; blast radius is bounded by the single-instance IAM binding (at most the
  copy VM running all month, about 65 USD).

### When it wakes and when it sleeps

- **Wake and budget enforcement.** Wake on a `JOIN WRLD` or `WATCH WRLD` while no copy host is connected; nothing passive (a page
  load, a crawler, the world list) wakes it. `wotm_server` runs `copy_vm.sh start` at most once a minute (backing off to hourly once
  `budget-exhausted` is reported so logs stay quiet until the next UTC month). While a copy host is connected or the VM may be running,
  `wotm_server` runs `copy_vm.sh enforce` every 5 min (and `wotm-copy-budget.timer` + `wotm-copy-budget.service` on the small VM run
  `copy_vm.sh enforce` every 10 min independent of `wotm_server`) so neither a session that stays occupied nor a dead or crash-looping
  copy host or server can outrun the monthly cap: once `used >= budget`, `enforce` (and `start` on an already-running VM) stops the
  running copy VM and the world plays on without the copy, as on a cold start. The cost bound is in the script, not in who asks: it
  keeps the month's start and stop times in a local ledger (`COPY_VM_STATE_DIR/ledger.log`, pruned to the current month past 200 lines,
  reconciling watchdog poweroffs and out-of-band starts from GCE's `lastStartTimestamp`/`lastStopTimestamp`) and refuses to start (or
  stops on `enforce` or `start`) past `COPY_VM_BUDGET_HOURS` (default 75 h to stay under 20 USD with a paid e2-micro and static IP).
- **Sleep** after 15 min (`--copy-wake-idle`, default 15) with nobody in the world (no member, no watcher, no world match):
  `copy_vm.sh stop`. Any join or watch cancels the timer. The timer is armed whenever the world is empty and a copy host is connected,
  also right after `wotm_server` starts (a restart forgets the timer it had).
- **The watchdog on the copy VM**, independent of the server: the copy host unit runs with `--copy-host-idle 25
  --copy-host-idle-command 'sudo /sbin/poweroff'` (a sudoers line allows that one command to the service user). 25 min with no copy
  run and none asked for powers the VM off, which stops its billing like an API stop: a lost or failed stop costs at most 25 min, not
  a month. A server that is gone or unreachable starts no copy either, so the watchdog covers that case too.
- **Cold start.** The VM is back in about 20 s; the world's countdown is 15 s (`--world-wait`). So the first fight after a cold start
  usually starts without the copy, as planned: lockstep, the members as donors, the members' quorum, no server clock and no thin
  devices in that fight (a thin seat or a thin spectator's drawing comes from the copy, so `wotm_server` gives neither without one;
  the page should say "the world is warming up" to such a device). The copy takes over from the next fight. A cheap way to give even
  the first fight its copy, for later: hold a countdown that started while a wake is in flight until the host connects, at most 30 s.
- **The VM fails to start** (no c4d capacity in the zone, a quota, an API error): the script logs the error and `wotm_server` logs
  `event=copy_wake_failed why=<GCE error>`, tries again every minute while the world is wanted, and the world plays on without the
  copy exactly as it did before `--sim-exe`. A spare stopped VM of another family or zone (an n2d-standard-2, say: only its disk costs
  while stopped) is a second name for the script to try after two failures (`COPY_VM_FALLBACK`; note it shares the same running-hours
  cap at its own hourly rate, and its stopped disk adds to the monthly fixed cost if provisioned). A copy VM that dies mid-fight is a
  host that goes away (measured above): its fight goes on without the copy.
- **The copy VM itself**: no external IP (nothing it does needs the internet; the deploy gives it one for the length of an update, or
  updates it through the small VM), the copy host as a systemd unit that starts at boot and restarts on exit
  (`wotm-copyhost.service` in this folder, the one the test used), the game, its ELF and the disc on its own disk.
- **Checks:** `wotm_net_test copy_wake` (passive traffic, private lobbies and rejected joins never wake; `JOIN WRLD` and `WATCH WRLD`
  wake with cooldown; startup and empty-world sleep timers cancelled by joins; failure logging and retries while wanted; cold start
  running the first fight without a copy and the next fight with it), `wotm_net_test child_process` (non-blocking output capture), and
  `python3 -m unittest tools/test_copy_vm.py` (`tools/copy_vm.sh` against a real local HTTP server for metadata and GCE APIs, plus an
  end-to-end test launching `wotm_server --copy-wake tools/copy_vm.sh`).

## Moving the site and the lobby to the small VM

For the deploy owner, who runs the migration; nothing here touches the live `wotlane-server`.

1. **One project and one VPC.** The copy host must reach the server's internal address, so both VMs go in the same project (or a
   peered VPC). `playwotm` is the new project with billing on; the live server is in `heylane-c6002`.
2. **The copy port in the firewall.** The default network's `default-allow-internal` rule (priority 65534) lets every internal address
   reach every port. For the copy port: an allow rule for `tcp:7779` from the copy VM's internal IP to the small VM (its network tag),
   priority 1000, and a deny rule for `tcp:7779` from `10.128.0.0/9`, priority 1100. The match port stays open to the copy VM (it is
   public anyway).
3. **The small VM** (e2-micro, `us-east1-b`, a static external IP): Caddy and the page, `wotm_server --world ...
   --copy-secret-file /etc/wotlane/copy.secret --copy-listen <its internal IP>:7779` (no `--sim-exe`), coturn, the accounts service,
   the 14-day disk snapshot schedule the accounts backup relies on. Same config as today otherwise.
   `docs/investigacoes/2026-12-02/server-sizing` sized an e2-micro for the lobby, but not with coturn, the accounts service and the
   nightly backup's `tar` on 1 GiB and a standard disk: load-test that set on the e2-micro (a world fight's lobby plus voice relay
   plus a backup run) before the cutover. If it does not fit, an e2-small.
4. **The copy VM** (c4d-standard-2 as today, 20 GiB Hyperdisk Balanced, no external IP): the Linux game build, its ELF and the disc
   image (1.26 GB), `/etc/wotlane/copy.secret`, the copy host unit pointing at the small VM's internal IP, with the idle watchdog.
   No snapshots: everything on it comes from the deploy again.
5. **The secret**: `openssl rand -hex 32`, the same file on both VMs, mode 600, owned by the service user. Never in a repo or in VM
   metadata.
6. **Waker**: the service account and role above, `copy_vm.sh` on the small VM with its monthly budget, `wotm_server --copy-wake`
   (the next step of this plan).
7. **Cutover**: bring both up beside the live server, test with the site pointed at the new IP by hand (a hosts entry), then switch
   DNS (Cloudflare) to the small VM's IP. Keep `wotlane-server` stopped, not deleted, until the new pair has run a week, then delete it
   and its disk.
8. **Rollback**: DNS back to the old IP and start `wotlane-server`.

## Monthly cost

Prices: Compute Engine on-demand in us-east1, from the Cloud Billing catalog on this date (E2 core 0.021812 USD/h, E2 memory
0.002924 USD/GiB-h, C4D core 0.032704 USD/h, C4D memory 0.003496 USD/GiB-h, Hyperdisk Balanced 0.09 USD/GiB-month with its baseline
3000 IOPS and 140 MiB/s free, standard persistent disk 0.04 USD/GiB-month, disk snapshots 0.05 USD/GiB-month, an in-use external IPv4
on a VM 0.005 USD/h). A month is 730 h.

The GCP Always Free `e2-micro` on billing account `0158FF-7CAD44-D5B46D` is already used by the cifdt WhatsApp bridge, so the wotlane
small VM is NOT free: the small VM, its static external IPv4 and its boot disk are priced as paid below.

| Item | How | USD a month |
| --- | --- | --- |
| Today: `wotlane-server` c4d-standard-2, always on | 2 vCPU, 7 GiB, 730 h | 65.61 + disk + IP |
| Small VM, e2-micro (paid) | 0.25 vCPU, 1 GiB, 730 h (free tier used by cifdt bridge) | 6.12 |
| or small VM, e2-small (paid) | 0.5 vCPU, 2 GiB, 730 h | 12.23 |
| Small VM disk | 30 GiB standard persistent disk (0.04 USD/GiB-month; 0.40 for 10 GiB) | 1.20 |
| Small VM snapshots | 14 days of daily snapshots, incremental: about 7 GiB stored for a disk with 5 GiB in use (an estimate) | 0.35 |
| Small VM external static IP | one in-use external IPv4, 0.005 USD/h for 730 h | 3.65 |
| Copy VM disk, always (stopped too) | 20 GiB Hyperdisk Balanced | 1.80 |
| Copy VM running, c4d-standard-2 | 0.0899 USD per hour of world use (plus the 15 min idle tail per session) | see below |
| Copy VM external IP, snapshots | none | 0 |
| Traffic between the two VMs | same zone | 0 |
| Internet egress | the page and its data through Cloudflare, the direct WebSocket host and coturn's voice relay: the same before and after the move | not counted |

Fixed part (with a 30 GiB standard disk): 13.12 with a paid e2-micro (12.32 with a 10 GiB disk), 19.23 with a paid e2-small (18.43
with a 10 GiB disk). Hours the world is used in a month, and the total (30 GiB disk):

| Copy VM hours | Copy VM | Total with e2-micro | Total with e2-small |
| --- | --- | --- | --- |
| 20 | 1.80 | 14.92 | 21.03 |
| 50 | 4.49 | 17.61 | 23.72 |
| 75 | 6.74 | 19.86 | 25.97 |
| 100 | 8.99 | 22.11 | 28.22 |
| 200 | 17.98 | 31.10 | 37.21 |

With a paid e2-micro and static IP, the 20 USD cap covers about 76 hours of world use a month (2.5 hours a day; about 85 hours with a
10 GiB disk), so `tools/copy_vm.sh` defaults to `COPY_VM_BUDGET_HOURS=75`. With a paid e2-small, the fixed part alone is 19.23 USD
(about 8 hours under 20 USD, or 17 hours with a 10 GiB disk). The egress left out is the one cost here not measured: read it from the
live project's billing before the move, as the voice relay's share can grow with players.
