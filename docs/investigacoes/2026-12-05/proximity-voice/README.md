# Proximity voice chat: build notes, relay choice and measured cost (2026-12-05)

The build of the design in `docs/investigacoes/2026-12-03/proximity-chat/README.md` (PR #278), with one change Lane made on
2026-12-05: **relay only**. Players must never see each other's IP addresses, so no peer-to-peer candidates at all: every WebRTC link
uses `iceTransportPolicy: 'relay'` through a TURN server, and the page also drops and strips every non-relay candidate both ways. The
reference is in `docs/ONLINE.md` "Voice chat".

## Relay: coturn on the VM, closed (Lane's pick)

| | coturn on the VM | Cloudflare Realtime TURN |
|---|---|---|
| Credentials | `wotm_server` mints one per `VOICE on` (HMAC-SHA1 of the expiry, coturn's shared-secret scheme): SHA-1 and base64 were already in `wotm_net_ws.hpp` | `wotm_server` asks Cloudflare's API (HTTPS, a key id and secret) for each, and revokes it when its player leaves |
| Open relay? | no: it relays only to its own public address (both ends of every link are its allocations) | yes: Cloudflare TURN relays to any address, so a credential is a general relay while it lives |
| Infra | one package, one systemd service, UDP/TCP 3478 and UDP 49160-49999 in the firewall | none on the VM; a Cloudflare account with a card on file |
| Price | VM egress: Google Cloud premium tier to the internet in North America, about $0.12 per GiB after 1 GiB free a month | $0.05 per GB after 1,000 GB free a month (shared with their SFU) |
| Memory | about 14 MB resident idle (measured on this Mac, coturn 4.19.2) | 0 |
| Audio through | our VM (encrypted end to end: TURN never sees inside DTLS-SRTP) | Cloudflare's edge, the same |

Lane first picked Cloudflare TURN, then coturn on the VM once Cloudflare turned out to need a card. A review of the Cloudflare path also
found it was an open relay anyone in the world lobby could hold a credential to; per-player credentials revoked on leave, with caps,
bounded that, but coturn's peer restriction removes it. The Cloudflare code (credentials per member from its API with `curl`, revoked
on leave, capped per address and in all, its tests and a stand-in of the API) is in this branch's history, commits c945e8c5 to
4e94208a, removed in 943989ca.

The relay is closed by its configuration (`tools/voice/turnserver.conf.in`): every peer address is denied except the VM's own public
one, there are no TCP relay endpoints, no STUN and no TLS listener; `tools/browser_mp_test/voice_relay_check.mjs` shows it with
coturn's own client. A credential copied out of a page is still good until it expires (600 s), but only to relay between this
server's own allocations: voice, never a general relay. coturn's shared-secret credentials cannot be revoked; past its expiry one opens
no new allocation, but an allocation already open keeps refreshing (coturn keeps the session's key). wotm_server caps how many a
connection and an address mint per credential life, and coturn's quotas and bandwidth reservation (measured: each allocation reserves
max-bps out of bps-capacity) bound the rest.
Prices are from Google's "Network Service Tiers pricing" and Cloudflare's "Realtime pricing" pages as read on 2026-12-05; read them
again before counting on them.

## Egress per listener, measured

`tools/browser_mp_test/voice.mjs` (two headless Chromium pages, muted, a fake microphone playing a speech-like test signal from
`lib/voice_wav.py`, local coturn and `wotm_server --world`): while Ana held V for 10 s, Bia's page read its link's selected candidate
pair (`getStats`):

- Chromium: 44.2 kbps of payload, 51.0 packets a second (Opus at its default bitrate, about 32 kbps, no DTX, 20 ms frames; the rest
  is RTP and SRTP overhead). Firefox sent 76.4 kbps of payload on its own, so every sender is now capped at 32 kbps
  (`MAX_BITRATE`, `RTCRtpSender.setParameters`): Firefox then measured 46.2 kbps of payload, 48.0 packets a second, 58.5 kbps on the wire.
- On the wire, adding IPv4 and UDP headers (28 bytes) and TURN ChannelData (4 bytes) per packet: **57.2 kbps, about 25.8 MB an hour
  per listener per speaker**. coturn's own per-session usage lines agree in kind (`rp`/`rb`/`sp`/`sb`, received and sent packets and
  bytes per allocation, about 80 bytes per packet including the RTP and SRTP overhead).
- Range gating works on the traffic, not only on the sound: out of range the speaker's page stops sending to that listener (under 5
  packets a second in the check, 0 in practice), so a voice nobody can hear costs nothing.

At Google Cloud's $0.12 per GiB (1 GiB free a month): an 8-player fight with 3 people talking, everyone in range, is 21 streams, about
0.54 GB and $0.07 an hour; a 30-player world, 3 talking, 8 in range each, 24 streams, about $0.08 an hour. Ingress (the speakers'
upload) is free. Both ends of every link are relay addresses of the VM, so the relay also sends each packet to its own public address;
whether Google Cloud carries (and bills) that leg as egress was not measured: if it does, the figures double. The deploy owner reads it
from the VM's network graph in the first voice session (`tools/voice/setup_turn.sh` step 4 is the check that the leg works at all).

coturn's CPU, measured (`tools/browser_mp_test/voice_mesh.mjs`, this Mac, coturn 4.19.2): 8 pages all on open mic, 56 streams, 3,448
packets a second delivered to the pages: 16.7% of one core, about 0.24% per stream. The e2-micro's vCPU is slower and shared (about a
quarter of a vCPU sustained, server-sizing), so the realistic fight (3 talking, 21 streams, about 5% of a core here) costs a noticeable
share of it next to the match relay and Caddy; everyone talking at once in a full lobby would not fit. Measure on the VM in the first
session (`top -p $(pidof turnserver)`).

## What was checked, and how

- Unit: `native/net/wotm_net_test.cpp` (HMAC-SHA1 vectors, the coturn credential against a node-computed vector, signal kinds and
  payloads, the rate bucket, and the server's VOICE lines: refusal without a relay, credential expiry and no name in it, who is in
  voice, relay only to the named member, rate limits including `on`/`off`, teardown on leave, kick and drop, voice during the match);
  `native/tests/wotm_native_test.cpp` (positions, screen right, heights, the sequence number); `web/voice*.test.mjs` and
  `web/lobby.test.mjs` (transport with a stand-in `RTCPeerConnection`, mixer with a stand-in `AudioContext`, session, proximity).
- Browser (`voice.mjs`, 19 checks): both links connected with the selected pair relay to relay; no signal either page sent carried a
  host, server-reflexive or peer-reflexive candidate; push to talk heard while held and silent after; positions read from a real
  world fight on Tsunopolis (monster height 96 units, the two first spawns 1,341 units apart, so the default far radius of 15 heights
  hears them at the start); full volume inside `near`, about `near/d` past it, nothing and no traffic past `far`, heard again back in
  range; 400 frames of the fight together with voice on, no desync on the server, page hashes equal; no page error; coturn allocated.
- The simulation id does not move: the server's voice code is `SERVER_ONLY`, `native/wotm_voicepos.hpp` is `PRESENTATION`, and the
  simulation part of `native/` hashes the same as `wip/browser` (`8ae8418fa2da9a69`).
- Synctest (`tools/browser_mp_test/synctest.mjs --browser chromium`, two frames back at every frame, 3 minutes) on this build with
  the position hook publishing every frame: 7,500 checks, 0 mismatches.
- `voice.mjs` passed 19 of 19 in bundled Chromium, in Firefox and once in the real Chrome (headless, while Lane was away), on the build
  merged with `wip/browser`. The proximity check reads the gain the page applied (0.250 for near/d = 0.250), not a ratio of two peak
  levels: one Chromium run read 0.098 for that ratio with the gain right, because two 3 s windows of a varying signal peak differently.
- `world_rotation.mjs` passed 12 of 12 with the vote keys skipping V (X and B on the two cities).
- After the review of PR #297 (relay coturn, closed): `voice.mjs` 21 of 21 in Chromium and Firefox, now also checking that no IPv4
  address but the relay's (or 0.0.0.0) is in any signal and that no candidate was trickled; `voice_lobby.mjs` 15 of 15 in both (one
  session and one microphone request after Leave and Join again, the owner's note); `voice_mesh.mjs` 11 of 11 (8 pages, 28 links
  relay to relay in 7 s, every link back after a credential renewal, no signal refused); `voice_relay_check.mjs` 10 of 10.
- The mesh found a bug the 2-page runs could not: after a renewal no link came back. On an ICE restart the gathering state still says
  the last round's `complete` when `setLocalDescription` resolves, so the description went out with none of the new candidates, and
  with no trickle they never came. A description now always waits for the gathering it starts.

## Open

- The production relay is not set up: `tools/voice/setup_turn.sh` on the VM, the firewall rule and the coord unit lines it prints are
  for the deploy owner after review; `--check` and its step 4 confirm it.
- Not measured: whether Google Cloud carries (and bills) the relay's packets to its own public address; coturn's CPU on the e2-micro.
- Networks that block UDP and TCP 3478 get no voice (TURN over TLS on 443 is impossible while Caddy holds it). Brave not tried.
- Phase 3 pieces not built: the voice report line, a Settings section for the radii and devices, the mic test meter, the per-player
  volume slider, and choosing another push-to-talk key. Built: the owner's `SET voice=0`, per-player mute, and safe mode (voice is off
  until the player turns it on in each lobby; Hide voice chat keeps it hidden in that browser).
- Brave was not run, and the real Chrome only once; the project rule wants all three before calling it done. Firefox needs `media.peerconnection.ice.loopback` only because the check's relay is on 127.0.0.1.
