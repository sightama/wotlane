# Proximity voice chat: build notes, relay choice and measured cost (2026-12-05)

The build of the design in `docs/investigacoes/2026-12-03/proximity-chat/README.md` (PR #278), with one change Lane made on
2026-12-05: **relay only**. Players must never see each other's IP addresses, so no peer-to-peer candidates at all: every WebRTC link
uses `iceTransportPolicy: 'relay'` through a TURN server, and the page also drops and strips every non-relay candidate both ways. The
reference is in `docs/ONLINE.md` "Voice chat".

## Relay: Cloudflare TURN (Lane's pick), coturn on the VM as the fallback

| | coturn on the VM | Cloudflare Realtime TURN |
|---|---|---|
| Credentials | `wotm_server` mints them itself (HMAC-SHA1 of the expiry, coturn's shared-secret scheme): SHA-1 and base64 were already in `wotm_net_ws.hpp` | `wotm_server` asks Cloudflare's API for one credential every page shares, on a thread of its own with `curl` (the server has no HTTPS client), and renews it at half its life; the TURN key's id and secret are systemd credentials |
| Infra | one package, one systemd service, UDP/TCP 3478 and UDP 49160-49999 in the firewall | none on the VM |
| Price | VM egress: Google Cloud premium tier to the internet in North America, about $0.12 per GiB after 1 GiB free a month | $0.05 per GB after 1,000 GB free a month (shared with their SFU) |
| Memory | about 14 MB resident idle (measured on this Mac, coturn 4.19.2) | 0 |
| Audio through | our VM (encrypted end to end: TURN never sees inside DTLS-SRTP) | Cloudflare's edge, the same |

This note first picked coturn (no vendor account, no outbound HTTPS from the server). Lane picked **Cloudflare TURN** on 2026-12-05:
no daemon, port or memory on the e2-micro, a free first 1,000 GB a month, TURN on 443 and 80 for networks that block 3478, and no
question of the VM billing its own relay hairpin. The page takes whatever the `VOICE <code> turn` line gives it, so only how
`wotm_server` makes that line changed; coturn stays as a documented fallback (`--turn-secret-file`, `tools/voice/`).

One credential for every page, not one per player: Cloudflare's credential is a random user name, so sharing it tells nobody anything,
and one fetch per 300 s keeps the server's thread off the API. The cost is that one credential cannot be revoked for one player; a
page holds it at most 600 s. Cloudflare TURN relays to any address, so a credential could be used as a general relay for those 600 s
by someone who joined a lobby; the per-member rate limit bounds how often a page can ask for one. Prices are from Google's "Network
Service Tiers pricing" and Cloudflare's "Realtime pricing" pages as read on 2026-12-05; read them again before counting on them.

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

With Cloudflare ($0.05 per GB after 1,000 GB free a month, counted as data from their edge to the TURN client, TURN overhead
included): an 8-player fight with 3 people talking, everyone in range, is 21 streams, about 0.54 GB an hour; 1,000 GB is about 1,850
such hours a month, after which it is about $0.03 an hour. On coturn at Google Cloud's $0.12 per GiB the same fight is about $0.07 an
hour (and twice that if the VM's hairpin to its own address is billed, which was never measured).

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

## Open

- The production relay is not set up: Lane creates the TURN key in Cloudflare's dashboard, and the deploy owner puts its id and
  secret on the VM and changes the coord unit (`docs/ONLINE.md` "Voice chat" has the steps).
- Brave's shields and office networks against Cloudflare's TURN: not tried.
- Phase 3 pieces not built: the voice report line, a Settings section for the radii and devices, the mic test meter, the per-player
  volume slider, and choosing another push-to-talk key. Built: the owner's `SET voice=0`, per-player mute, and safe mode (voice is off
  until the player turns it on in each lobby; Hide voice chat keeps it hidden in that browser).
- Brave was not run, and the real Chrome only once; the project rule wants all three before calling it done. Firefox needs `media.peerconnection.ice.loopback` only because the check's relay is on 127.0.0.1.
