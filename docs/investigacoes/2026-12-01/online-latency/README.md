# Online latency: where it goes and how to cut it (2026-12-01)

Research and measurement only: no prod change, no merge, no ssh to the VM. First outside feedback (a Windows player with an RTX 3070
and a GTX 980 box, Jake's friend group): "super stable", but online lag was the one bummer, about 100 ms ping with 2 players, and he
asked whether the server can live somewhere else.

**Short answer.** For a 2-player lockstep match about 60% of the press-to-screen time is the input delay, and the delay is
`ceil(path / 16.7 ms)` where the path runs player A to the server to player B. So the lever is the path (where the server is, whether the
server is in the path at all, what Cloudflare adds) and the number of frames rollback can take off (about 27 ms measured, at every RTT
tested). Asset streaming is ruled out as a cause of in-match lag. The transport (WebSocket over TCP) costs nothing at 0% loss and only
matters on lossy links, so it is the last thing to rebuild.

Provenance: local runs, code reading and the 3 RTT probes are mine (Claude). The research parts (regions, costs, transports,
NAT traversal, browser support) were meant for Neon xhigh; its quota was empty (HTTP 429, resets about 22:47 ET), so Claude did them
with web searches and they are marked **[Claude-checked, Neon re-check pending]**. Prices and public figures there are from search
results or from memory and must be re-read on the vendors' pages before spending money.

## 0. Claim check

No open issue, PR or recent branch by Jake (`jrkubic`) or anyone else covers regions, transport or the delay rule (`gh pr list`: his 3
open PRs are CLAUDE.md, Windows checks and a launcher bug report; issues #28 lobby ping display and #30 rollback have no assignee).
Rollback snapshot cost work belongs to worker ctx_1659918f2b13 and is not touched here. Deploys and server config belong to
ctx_466da7b64acd. Everything below is a proposal.

## 1. Where the milliseconds go (2-player live match)

### 1.1 The path of one press

press (page sees `keydown`) -> game samples it at its next frame (about half a frame) -> the input is stamped for frame `now + delay`
-> client sends it (WebSocket, page main thread) -> Cloudflare edge -> Cloudflare to the origin (Caddy) -> `wotm_server` relays at
once -> back out the same way to the other player -> that PC has the input before frame `now + delay` starts -> frame computed ->
drawn on the next animation frame -> scan-out. (`native/net/wotm_net_client.cpp:212`, `wotm_net_server.cpp:1788`,
`web/front.js`, `docs/investigacoes/2026-11-25/input-latency-breakdown.md`.)

### 1.2 Measured stages (this Mac, Chrome headless with GPU, 2 tabs, lag proxy, lockstep, jitter 4 ms, 60 s of play)

`node tools/browser_mp_test/latency.mjs --players 2 --rtt <R> --jitter 4 --secs 60 --browser chrome`, 70 presses per tab. Machine load average was 12 to
117 (other workers), so **sim and present are inflated and noisy; the delay stage is the trustworthy column**. Server and dist are
a snapshot of the deploy owner's tip (same netcode as `wip/browser`, plus a close-reason log line). Means of per-window medians, ms:

| RTT set | delay frames used | sample | delay | waits | sim | present | total (P1 / P2) |
|---|---|---|---|---|---|---|---|
| 30 | 3 | 8.7 to 10.6 | 49.8 / 49.0 | 2.1 / 1.5 | 6.6 | 24.1 / 21.6 | 95.0 / 88.7 |
| 60 | 4 to 5 | 10.6 | 80.5 / 81.2 | 5.5 / 0.7 | 7.0 / 7.4 | 39.9 / 27.5 | 143.5 / 131.8 |
| 100 | 7 to 8 | 9.4 to 11.4 | 119.1 / 120.4 | 6.5 / 9.0 | 7.3 | 39.1 / 37.0 | 193.8 / 187.7 |
| 150 | 10 | 8.9 to 21.8 | 164.6 / 165.2 | 3.8 / 4.7 | 6.7 / 6.8 | 32.3 / 29.8 | 219.1 / 233.1 |
| 20 and 100 (one far player) | 5 to 6 | 9.0 to 10.5 | 85.3 / 84.5 | 0.9 / 1.8 | 6.8 | 42.4 / 45.0 | 146.5 / 148.3 |

Live reference (2026-11-25, 4 presses, not repeated here): sample 7.0, delay 96.3, waits 11.5, sim 0.4, present 21.4, total 131
(`input-latency-breakdown.md`).

### 1.3 Decomposing a live RTT 60 match (the outside player's case: server RTT 53 to 69 ms in the 2026-11-18 prod logs, delay 5)

The path the delay must cover is `(rtt_self + rtt_other)/2 + 3 ms` (`pathFrames`, `wotm_net_proto.hpp:473`), then rounded **up** to whole
frames. At RTT 60 each way that is 63 ms, so a 4-frame delay (66.7 ms) fits and the live game used 5 (83 ms) when the rise level sat a few ms over.

| stage | ms | what it is | notes |
|---|---|---|---|
| network RTT, half each way, both players | 60 | last mile + internet + Cloudflare + VM | the part regions/P2P can cut |
| of which Cloudflare proxy | about 8 | Cloudflare ws ping median 45.2 ms vs 37.4 ms direct to the origin IP, from Florida, 100 pings each (single vantage; Argo does not apply to WebSockets per Cloudflare docs) | removable |
| server relay | 0.3 | median WS ping to a local `wotm_server` under load 100: 0.1 min, 0.3 median, 5.3 p99 (#214 made the loop wait on WS sockets) | nothing to win |
| margin | 3 | `kDelayMarginMs` | tiny |
| frame rounding slack | 3 to 20 | `ceil` to 16.7 ms; at 63 ms path a 5-frame delay wastes 20 ms | avg 8 ms; only rollback or finer steps absorb it |
| sample wait | 8 to 10 | half a game frame plus page | inherent |
| waits (late packets) | 1 to 6 | jitter | |
| sim | 7 (local, noisy) | one frame computed | |
| present | 21 live, 28 to 40 in my loaded runs | draw on next animation frame + display | #210 already trimmed; 1 display frame inherent |

Main-thread queueing is not the problem on Chrome: the page's `lag_ms` (how late a task posted to the main thread runs, which is where the
browser's WebSocket and the game's sends and receives pass: `wotm_net_transport_web.cpp`) had a median of 0.1 ms and a p95 of at most
2.3 ms in all 10 runs. The browser answers WebSocket pings in its network stack, so the server's RTT never includes main-thread lateness;
on a CPU-bound Firefox page it could be larger and nobody has measured it live (data request below).

### 1.4 What "100 ms ping" means

The in-game number is the server's RTT to that player. The 53 to 69 ms logged for the two Windows PCs, with delay 5 (83 ms), plus sample, sim and
present, lands near 130 ms press-to-screen. The 100 ms feeling is probably press-to-screen, not the ping itself. A fresh look at
that player's recent matches (RTT, `lag_ms`, `waits`, country) needs the prod diag files: see "Data I need".

## 2. Server placement  **[Claude-checked, Neon re-check pending]**

### 2.1 Estimated RTT by region

Computed, not measured: great-circle distance, light in fiber at 200 km/ms, route factor 1.5, plus 4 ms (`geo.py` method; real values come from
gcping / the Network Intelligence Center dashboard and run 10 to 40% higher on poor routes). Calibration: Florida to us-east1 computes to 16 ms,
measured 27.6 min / 37.4 median on a real home link (last mile is not in the formula). One-way search hints agree on the large pairs: us-central1 to
europe-west1 90 to 110 ms (third-party guide), us-central1 to us-east1 20 to 30 ms.

| player in | us-east1 (SC) | us-east4 (VA) | us-central1 (IA) | us-west1 (OR) | europe-west1 (BE) | asia-northeast1 |
|---|---|---|---|---|---|---|
| Miami | 16 | 26 | 38 | 68 | 115 | 184 |
| New York | 19 | 9 | 32 | 61 | 92 | 167 |
| Chicago | 22 | 18 | 14 | 45 | 104 | 156 |
| Dallas | 27 | 32 | 18 | 42 | 123 | 160 |
| Los Angeles | 57 | 59 | 36 | 24 | 140 | 136 |
| Seattle | 62 | 59 | 37 | 8 | 123 | 119 |
| London | 102 | 93 | 107 | 122 | 8 | 147 |
| Frankfurt | 111 | 102 | 116 | 129 | 9 | 144 |
| Sao Paulo | 112 | 119 | 136 | 165 | 148 | 282 |
| Tokyo | 174 | 167 | 150 | 122 | 147 | 4 |
| Sydney | 234 | 239 | 217 | 191 | 256 | 121 |

### 2.2 What a pair pays (path = (rtt_a + rtt_b)/2 + 3 ms, then ceil to 16.7 ms frames; "direct" = estimated A to B RTT/2 + 3)

| pair | via us-east1 | via best single region | direct (P2P) |
|---|---|---|---|
| both West coast (LA + Seattle) | 62 ms, 4 fr | 19 ms at us-west1, 2 fr | about 17 ms, 1 fr |
| NY + Frankfurt | 68 ms, 5 fr | us-east4 59 ms or europe-west1 54 ms, 4 fr | about 52 ms (est. A to B RTT 97), 4 fr |
| Chicago + Dallas | 28 ms, 2 fr | 19 ms at us-central1, 2 fr | about 15 ms, 1 fr |
| two Midwest friends in the same city, server in SC | 25 ms | 17 ms | about 5 ms, 1 fr |
| London + Tokyo | 141 ms, 9 fr | 80 ms at europe-west1, 5 fr | about 77 ms, 5 fr |

Reading: the nearer-region win is real for West-coast and European pairs (about 2 frames, 33 ms), almost nothing for the East. The big
cases are when both players are far from the server **and close to each other**: the relay doubles their path, and only P2P or a regional server
removes it. For a far-apart pair (NY + Frankfurt, London + Tokyo) a server near either end is as good as P2P, because the pair's own distance sets the floor.

### 2.3 Options and cost  (prices: search results, then memory; re-read vendor pages)

| option | ms saved | cost | notes |
|---|---|---|---|
| Move the one VM (e.g. to us-central1) | East coast players lose 10 to 20 ms, West gain 20 to 25; a wash | free tier stays | the free tier is 1 e2-micro in us-west1, us-central1 or us-east1 (Google docs); picks the middle but helps nobody much |
| Add a second e2-micro (us-west1 or europe-west1) | 20 to 35 ms for West coast or European pairs | roughly $6 to 7 a month for the VM (free hours are counted as total hours across all e2-micros, so a second VM is not free) plus egress above the free 1 GB at about $0.12 per GB; 90 MB per player-hour at 25 KB/s means about $10 for 1000 player-hours | the doc's estimate is about 150 lines plus ops |
| Region pick (client): ping race over `us.`, `eu.`, `usw.` hostnames, each gets 1 round trip before the lobby | picks the lowest of the lobby's players' max RTT | no extra | needs the lobby to be region-scoped, so friends in two regions must agree: pick the region that minimises the larger of the two RTTs |
| Cloudflare Workers + Durable Objects relay (WebSocket) | an edge-near relay per room, so both players hit the closest PoP to the room's first member | pay per request and duration; free plan limits tight; WebSocket hibernation exists | not evaluated in depth: unverified, and it forks the relay (the server is 1,881 lines in C++) |
| Oracle Cloud always free ARM, Hetzner (about 4 EUR), Fly.io (about $2 shared) | same as any second region | $0 to $5 | multi-cloud ops; verify |

### 2.4 Cloudflare in front of the WebSocket

Measured from Florida (edge MIA): ws ping median **45.2 ms through Cloudflare vs 37.4 ms direct to the origin IP** (min 36.6 vs 27.6, p90 52.8 vs 45.8,
100 pings each, 20 s, idle link). That is about 8 ms per player, 8 ms off the path, half a frame on average. Cloudflare says Argo Smart Routing is not
compatible with WebSockets, so the Free plan cannot buy this back. A DNS-only (grey cloud) hostname for `/match` (and `/lobby` if wanted) skips it.
Costs: the origin IP is already public (the old sslip.io hostname), a second Caddy site and certificate, no Cloudflare DDoS cover on the match socket.
For a far player Cloudflare's edge near them and the backbone to the origin could beat the public path, so this must be A/B-tested per country
(`CF-IPCountry` is already logged).

## 3. Netcode

### 3.1 How the input delay adapts today

`adviseDelay` (`wotm_net_proto.hpp:494`): rises as soon as the 4/5 level of the last 16 server pings (8 s) needs another frame, falls only when the 15/16
level leaves 0.2 frame to spare; the game moves it one frame at a time between button changes; clamp 1 to 15, at least 2 at the start. Measured here: RTT
30 gave 3 frames (model 2: jitter 4 ms plus load put the level at 34 to 41 ms), RTT 60 gave 4 to 5 (model 4), 100 gave 7 to 8 (model 7), 150 gave 10 (model 10). The
rule is already tight: its slack is the 3 ms margin, the round-up (0 to 16.7, 8 avg) and the spike level. Lowering any of them trades delay for waits.
Could it be smaller? Only by moving the round-up into a rollback window (below) or by shortening the path.

### 3.2 What rollback buys at real RTTs (measured, same harness, `WOTM_ROLLBACK=3` on both tabs, adaptive window, lockstep as the control)

| RTT | lockstep delay stage | rollback delay stage | saved | lockstep total (P1 / P2) | rollback total (P1 / P2) |
|---|---|---|---|---|---|
| 30 | 49.8 / 49.0 | 22.1 / 22.9 | 27 | 95.0 / 88.7 | 67.3 / 76.4 |
| 60 | 80.5 / 81.2 | 56.4 / 52.7 | 26 | 143.5 / 131.8 | 113.6 / 119.0 |
| 100 | 119.1 / 120.4 | 91.0 / 91.8 | 28 | 193.8 / 187.7 | 173.7 / 160.9 |
| 150 | 164.6 / 165.2 | 137.4 / 138.2 | 27 | 219.1 / 233.1 | 185.9 / 188.5 |
| 20 and 100 | 85.3 / 84.5 | 50.9 / 51.1 | 34 | 146.5 / 148.3 | 105.1 / 103.9 |

The saving is the same 27 ms (about 1.6 frames, the window the machine affords: the cut is limited by what a redone frame costs, not by RTT) at every RTT, so
rollback is worth a fixed 25 to 35 ms. In relative terms: 30% off a 30 ms game, 14% off a 150 ms game. A bigger window needs cheaper frames or snapshots (the
other worker's page-dirty work). Match-start stalls (a 4 fps first window while both load) are in `p95` and are not rollback's. The earlier 60 ms A/B
(`rollback-window/README.md`: Chrome 128 to 93 ms, Firefox 114 to 98, slow thread no gain) agrees. Caveat: 60 s runs, one pair each, Mac load 12 to 117.

### 3.3 Head-of-line blocking and message size

- The browser path is one WebSocket (TCP) per player; the game's input protocol is already datagram shaped: each message carries the acks and every frame
  the other side has not acked (`sendInput`, `sendInputs`), so a lost UDP packet would be repaired by the next one with no stall. On TCP a lost segment
  stalls everything behind it for about one RTT plus the 3-dup-ack wait (about 50 ms at 60 msg/s; 200 ms RTO if the tail is lost) **(estimate, not measured)**, which is
  1 to 2 extra frames of waits on that player. `TCP_NODELAY` is on for the server's sockets (`wotm_net_socket.hpp:288`), so Nagle does not add delay there.
- Size: an input is 1 + 12 bytes when the pad changes, 1 byte when equal (`Writer::run`, `wotm_net_proto.hpp:154`); a 2-player `Input` is about 15 to 30 bytes, a
  relayed `Inputs` about the same, plus WebSocket framing and TLS (roughly 40 to 60 bytes on the wire per message). At 60 messages a second that is 5 to 8 KB/s
  per direction per player. The server relays each input as it arrives (no tick batching); batching per tick would cut packets and CPU at 8 players
  and would add up to a tick of latency, so it is not a latency win.
- Only measured packet loss decides if this matters. Local proxy runs have no loss; the prod diags (waits, `wait_ms`, p95 stalls) give real numbers: "Data I need".

## 4. Does asset loading touch in-match latency?  Ruled out (with one caveat)

- The game's own disc reads (`[boot] disc: LSN ...`) are all before the match's first frame. In the local 2-player match (ls30): 84 disc lines, the last at 5.03 s,
  match start 3.57 s, frame 31 at 6.10 s, 3,100 frames played to 59.8 s with no disc read after it.
- `web/game_prefetch.js` stops for good when an online match starts (`docs/passos/WEB.md`, Disc section); `web/match_prefetch.js` fetches the lobby's stage and monsters
  while the lobby waits; both go through Cloudflare's cache (`/data/<digest>/<n>.bin`, 1 MiB chunks). Disc chunks do not share the match's WebSocket, so
  they do not queue behind it, but a download can contend for a slow line's bandwidth during the load.
- What is real is the **start**: a player whose chunks are still downloading holds the others at the first frames (documented; "the slowest player's download"), and my runs show it
  as 69 stalls (1.07 s) in the first 600 frames. That is a start stall, not steady lag. "Serve the whole game up front" (download the 270 MiB match set, or
  the 1.2 GiB disc, before a match is allowed) would remove that start wait and leave the in-match latency exactly as it is. Cost: a big first visit; it
  already prefetches in the background (about 270 MiB) when no match is running.
- Caveat: one stage, one monster pair were logged. A streamed sound or stage asset on another stage could still read the disc in a fight; the
  disc-read lines with timestamps make that a one-grep check on any fight log.

## 5. Transports  **[Claude-checked, Neon re-check pending]**

| transport | ms saved at 0% loss | at 2% loss | size here (estimate) | risk | ongoing cost |
|---|---|---|---|---|---|
| WebSocket over TCP (today) | 0 | stalls 1 to 2 frames on the lossy player | 0 | none | none |
| WebRTC DataChannel `ordered:false, maxRetransmits:0` through a server peer (the relay stays) | 0 | removes the HOL stall | 800 to 1,500 lines: signalling over the lobby WS, STUN, a server-side peer (libdatachannel, libjuice, pion, str0m), wasm pthread bridge | high | a server-side library; TURN not needed when the server is the peer |
| WebRTC P2P with relay fallback | 25 to 50 ms for co-located friends (section 2.2), 0 to 30 for far pairs | same as above | about the same, plus P2P hash/desync and holdback logic that the server does today | highest | STUN free (public); TURN fallback (see below); the server stops seeing pings and match diags |
| WebTransport (HTTP/3 datagrams) to the VM | 0 | removes the HOL stall | about 600 to 1,200 lines plus a QUIC server library (quiche, msquic, ngtcp2, wtransport) | high | needs DNS-only (grey cloud) and its own certificate; browsers: Chrome and Edge, Firefox 114+, Safari 26.4 and later; MDN marks it Baseline 2026 |
| UDP from the browser | impossible | | | | |

Public figures for P2P: about 75 to 85% of WebRTC sessions connect directly, 15 to 25% fall back to TURN (callstats.io 2015 and later vendor figures; old and loosely defined;
about 70% hole-punching success in a 2025 study of 4.4M generic P2P attempts). So P2P needs a relay fallback for about a fifth of players, which this server already is.
TURN relay traffic costs bandwidth: hosted TURN is priced per GB; with 6 KB/s per player a fallback hour is about 20 MB, so even a paid TURN is cents. Whether
a wasm game thread can open an `RTCPeerConnection` (main thread only in Firefox, workers allowed in Chrome) is not checked here and would need a bridge like the
existing WebSocket transport has.

## 6. Ranked changes

| # | Change | Expected ms saved (2p) | Size | Risk | Cost | Owner / area |
|---|---|---|---|---|---|---|
| 1 | Rollback default-on after the soak (WOTM_ROLLBACK) | 27 ms measured at every RTT (25 to 35) | about 5 lines to flip, plus the soak and the sound-bank check in TODO | medium (desync class; sound bank limit) | none | rollback worker ctx_1659918f2b13, TODO "Rollback hybrid" |
| 2 | Grey-cloud hostname for the match (and lobby) WebSocket, A/B per country | about 8 ms per player (0.5 frame avg) from Florida; other countries unknown | 10 to 30 lines in `web/front.js` `serverUrl` plus Caddy and DNS | low to medium (origin exposure, certificate, no DDoS cover, far players may lose) | none | deploy owner ctx_466da7b64acd with a browser worker |
| 3 | A second region (us-west1 or europe-west1) with a client ping race and a region-scoped lobby | 20 to 35 ms for West coast and European pairs, 0 for the East | about 150 lines plus ops (doc estimate) | medium (lobby per region splits the player pool at the start) | about $6 to 7 a month plus egress | deploy owner and browser worker |
| 4 | Fix the start stall: wait for every player's chunks before the first frame, or start the match when all report loaded | removes 1 s class stalls at the start (not steady lag) | not sized | low | none | browser worker |
| 5 | Direct P2P for co-located pairs with relay fallback | 25 to 50 ms for same-region friends far from the server | 1,500+ lines | high | STUN free, TURN cents | not recommended before 1 to 3; needs Lane's decision |
| 6 | Unreliable transport (WebRTC server peer or WebTransport) | 0 at 0% loss; removes 1 to 2 frame stalls under loss | 800 to 1,500 lines | high | a QUIC or WebRTC library, DNS-only for WebTransport | only if the prod diags show loss |
| 7 | Cheaper rollback frames and snapshots (page-dirty) | larger window: each extra frame is 16.7 ms | owned elsewhere | owned elsewhere | none | rollback worker; do not overlap |

Order of attack: 1 (free, already built), 2 (cheap, measurable), then 3 if the diag countries show distant players. 5 and 6 are large and
wait for evidence. Nothing here changes what is already well tuned: the relay (0.3 ms), `TCP_NODELAY`, #214, the delay rule's slack and message size.

## Data I need from the deploy owner (I did not ssh)

For the last 14 days of prod `--diag-dir` and match logs, per player: country (`join country=`), `ping_ms`, `ping_max_ms`, `jitter_ms`, `lag_ms`,
`lag_max_ms`, `waits`, `wait_ms`, `late`, the rise level and `delay`, per browser. From those: the live RTT by country (decides item 3), the share of
players with `lag_ms` over 5 ms (main thread is the problem), the loss proxy (`waits` with no ping spike, decides item 6), and the delay each real
pair used (decides whether 1 to 3 pay).

## How it was measured, and limits

- Harness: `node tools/browser_mp_test/latency.mjs` (lag proxy per player), local `wotm_server`, Chrome with GPU, headless and muted, 60 s per run, runs in sequence; raw
  results in the author's scratchpad (not committed). Server binary and dist are a copy of the deploy owner's tip, not the exact `c54a5f7d` build.
- Load average on this Mac was 12 to 117 (several other workers): sim and present are inflated; delay and rollback savings are consistent across all five pairs.
- One pair of tabs per cell, 60 s each. Medians are per-window; the p95 columns are dominated by the match-start load window and are left out.
- Live probes: 100 WebSocket pings each through Cloudflare and to the origin IP, plus 5 ICMP pings, from this Mac in Florida only. One vantage point.
- Not measured: Firefox, Windows, real packet loss, WebRTC or WebTransport on any wire, P2P NAT success for these players.
