# In-game proximity voice chat: design and plan (2026-12-03)

*Dated design record, kept as written on 2026-12-03. Voice chat was built afterwards (#297, #378); what was built is in
`docs/investigacoes/2026-12-05/proximity-voice/README.md` and `docs/ONLINE.md`.*

Design only; nothing here is built. The browser version plays online fights of 2 to 8 players through `wotm_server` (lockstep, inputs
only) and the global world lobby `WRLD`; the goal later is 10 to 30 players in one fight. This note designs voice chat whose volume
follows the monsters' distance in the fight, compares the transports with numbers, and ends with a phased plan.

Lane asked for a brainstorm and was away, so the coordinator asked for the brainstorm to be done for him: every place where it would have
been his call is in "Decisions taken for Lane" at the end, with the pick and one line of why. All of them are open to reversal before the
plan is written.

**Claims checked:** no open issue, PR or branch about voice, audio chat or WebRTC (`gh issue list --search`, `gh pr list --state open`,
remote branches of the last two weeks). Nobody else is on this.

## 0. What exists today, and what this touches

| Fact | Where |
|---|---|
| The page talks to the server over one lobby WebSocket (`/lobby`) with text lines; the match runs on a second socket (`/match`) | `web/lobby.js`, `docs/ONLINE.md` "Wire versions" |
| The wire grows only by adding, negotiated per connection with `wire=<n>` in `HELLO`; the page is at level 3 | `web/lobby.js` `WIRE`, `native/net/wotm_net_proto.hpp` `kWire` |
| Text chat exists, lobby only: `CHAT <text>` up, `CHAT <code> <name> <text>` down, 200 bytes, 5 lines per 10 s, refused once the match starts | `wotm_net_server.cpp` `Server::chat`, `web/front.js` `showChat` |
| The lobby socket stays open during the match (it carries `WORLD`, `HOLD`, pings); the match socket carries inputs only | `docs/ONLINE.md` |
| The server is one thread, C++, no audio code; one 8-player room costs about 9.2% of a vCPU on the prod e2-micro, Caddy about as much again | `docs/investigacoes/2026-12-02/server-sizing/README.md` sections 1 and 6 |
| The VM is an e2-micro (shared core, about a quarter vCPU sustained, 2 vCPU burst), about 480 MB free, Caddy on 443, Cloudflare in front of the site, a direct hostname `ws.playwotm.com` without Cloudflare | same, section 3 and 4 |
| The game is wasm on the page's main thread (`window.Module`), built with pthreads (SharedArrayBuffer) | `web/boot.js`, `tools/build_web.sh` |
| The game publishes read-only numbers for the page as atomic cells polled from JS (`wotm_web_result`) | `native/wotm_matchresult.hpp`, `web/match_result.js`, `web/kd_overlay.js` |
| The monsters' slots are `TheGame + 0x120380` (`Monster *[]`, players first, seat order = `MATCH` order); a Monster's `_cs` is at `+0xC`, and a `_cs` holds the world position at `+0x10` and the orientation rows at `+0x20` | `native/wotm_matchresult.hpp` `kMonsters`, `native/runtime/wotm_orbit.inc`, `native/wotm_native.hpp` line 544 |
| The camera of a view is `viewInfo[view]` (the camera's `_cs*` first), same layout | `native/wotm_native.hpp` `addr::viewInfo` |
| The game's own sound is mixed at 48 kHz on the game thread into a raylib `AudioStream`, which in the browser is a `ScriptProcessorNode` | `native/wotm_snd.hpp`, `docs/passos/WEB.md` |
| Every test run is muted: `--mute-audio`, `WOTM_MUTE=1`; a check that needs an audio signal reads the buffers, never the speakers | `CLAUDE.md` "Test runs are silent", `tools/browser_mp_test/lib/audio.mjs` |
| Spectators are designed (not built) as drop-ins that take no seat: `docs/investigacoes/2026-12-03/spectate/README.md` on branch `sightama/spectate-design` | that note |
| The page keeps per-browser preferences in `localStorage` (`web/settings.js` `page` keys) | `web/settings.js` |

Two consequences shape everything below:

1. **Positions must come from the local simulation**, which is identical on every PC (lockstep, same seed, same build id). No position is
   sent over the network; each page reads its own game's memory for all 8 monsters, so every player's attenuation uses the same world.
2. **The server never needs to carry audio.** The lobby socket already reaches every member of a lobby by name and already does rate limits
   and kicks; it is the natural signaling channel. Whether the audio itself goes peer to peer or through a media server is the transport
   question of section 3.

## 1. User experience

### Joining voice

- Voice is **off until the player turns it on**. A microphone button sits in the lobby panel next to the text chat (the world's panel gets
  it too; it has no text chat) and in the match as a small icon in the corner where ping and delay are shown. The first click asks the
  browser for the microphone; a refusal leaves the button in a "no mic" state with a one-line reason and the player keeps hearing others.
- **Listening needs no microphone.** A player who refuses or has no mic still hears everyone (receive only). This is also what a spectator
  gets later.
- Voice follows the player's lobby: it starts in the lobby (before the match, flat volume, where the text chat is) and continues into the
  match (proximity) and back to the lobby after it, with no rejoin. Leaving the lobby ends it.

### Push-to-talk and open mic

- **Default: push-to-talk.** Hold a key (default `V`; a controller button in the keybinds screen, `web/keybinds.js`; on touch, a hold
  button on the pad overlay) to send. Released: the track is disabled (`MediaStreamTrack.enabled = false`), so nothing leaves the
  browser, and the microphone indicator in the tab still shows the mic is open (browser behavior, out of our hands; releasing the device
  entirely costs a 200 to 500 ms reacquire and a new permission prompt in Safari, so the track stays acquired while voice is on).
- **Open mic** is a setting (voice section of Settings), with the browser's voice activity detection on: Opus DTX on the sender
  (`RTCRtpSender.setParameters` with `dtx` where supported, otherwise the track is left on and Opus sends comfort noise at about 1 kbps),
  plus a page-side level gate so a silent open mic sends nothing.
- A speaking indicator: the speaking player's name lights up in the lobby's member list and, in the match, a small mic icon appears next
  to the monster's name in the K/D overlay (world) or near the ping line (private match). The indicator comes from the received audio level
  (`AnalyserNode` on each remote stream, polled with the K/D overlay's 250 ms poll), so it needs no extra message.

### Who you hear, and how loud

- **In the lobby, before and after the match:** everyone at the same volume (no positions yet).
- **In the match:** each remote player's voice is attenuated by the distance between **your monster** and **theirs** in world units, and
  panned by where they are relative to **your camera**. The listener's position is the monster, not the camera: the camera orbits and pulls
  back, and a voice that got louder as the camera swung would feel wrong; the camera only decides left and right. Section 4 has the model.
- A player you cannot hear at all (beyond the far radius) is not sent to you (section 3, range gating), which is also what makes 30 players
  affordable.
- **Dead or respawning monsters** keep talking and are heard from where they died (the position stays valid); a player whose monster is
  not in the fight yet (the world's countdown) is heard flat, as in the lobby.
- **Teams** do not exist in this game; there is no team channel. "Discarded" below.

### Per-player controls

- The lobby member list and the pause overlay in the match get, per player: **mute** (toggle) and a **volume** slider (0 to 200%). Mute
  persists in this browser by player name (`localStorage`, like the page's other preferences); names are not unique across the internet,
  so a persisted mute is a convenience, not a security measure. Mute stops the stream being played, and in a mesh also tells the peer to
  stop sending to us (saves their upload).
- Global: **voice volume** (the whole mix against the game's sound), **input device** picker, **mic test** (a level meter of your own
  mic, never played back), **push-to-talk key**.
- Mute everyone: one button, also the fallback when the page thinks voice is hurting the frame rate (section 6).

### World lobby vs private lobby

- Private lobby: the owner can turn voice **off for the lobby** (`SET voice=0`; default on). Players who were on are dropped from voice.
- The world: voice is always available; nothing to configure. Members come and go every rotation and the fight is a free for all, which is
  where proximity matters most (a monster across the city should be a murmur or nothing).

### Spectators (later)

A spectator (the spectate design) joins voice receive-only, with the listener at the followed seat's monster and the followed seat's
camera for panning, so a watcher hears the fight as that player does. A spectator cannot talk (no seat, no monster to attenuate from). No
change to the transport: a receive-only peer is one more subscriber.

## 2. Privacy and safety

- **Microphone permission** is asked only after a click on the mic button, never on load, with a line above the button saying what it is
  for ("Talk to the players in this lobby. Nothing is recorded."). The permission state is read with `navigator.permissions.query` where
  supported so the button can show "mic blocked in the browser" instead of failing silently.
- **No recording, no storage, no transcript.** In the recommended transport the audio travels peer to peer, encrypted end to end by
  WebRTC (DTLS-SRTP); the server sees only signaling text (session descriptions and ICE candidates) and never a byte of audio. This is a
  claim the privacy page can make and the architecture keeps true. The page records nothing, the server logs no voice signaling content
  (it logs that a `VOICE` line was relayed, not its body), and the diagnostics report (`report_ui.js`) stays voice-free: it already
  says "no chat"; "no voice" joins that sentence.
- **Kids and strangers.** The world lobby is public: anyone can hear anyone. Protections: voice is opt-in; push-to-talk is the default
  (an open mic in a child's room is the common accident); a player can mute anyone in two clicks and the mute persists; **mute everyone**
  is one click; the lobby owner's `KICK` already exists and removes the player from voice too (the kick ends the lobby membership, and
  voice follows the lobby). A **safe mode** switch in Settings turns voice off entirely and hides the button (for a shared family browser;
  it is a page preference, not a parental control, and the note says so).
- **Report.** The existing Send report card gets a "voice: <name> was abusive" option that sends the name, the lobby code and the time to
  the server's journal (no audio, by construction there is none). Enough for the owner to ban a name for a while with the mechanism `KICKED`
  already has; a real moderation system is out of scope.
- **The microphone indicator** of the browser tells the truth: while voice is on the mic is acquired. The page never hides this and the
  mic button shows the same state. Turning voice off releases the device (`track.stop()`).
- **Address exposure.** WebRTC peer-to-peer reveals each peer's public address to the others (ICE candidates). Players already share a
  lobby code with friends; in the public world this is new exposure. Mitigations, in order of cost: send only server-reflexive and relay
  candidates (`iceTransportPolicy` cannot do that alone; filtering host candidates before relaying them in the page can), and the option
  of **relay only** (`iceTransportPolicy: 'relay'`) in Settings for players who want to hide their address, at the price of TURN
  bandwidth on the VM. An SFU hides everyone's address by design; this is one of the reasons section 3 keeps that door open.
- **Consent of the lobby.** Private lobby owners can turn voice off (above). The world has no owner; voice there is a stated feature of
  the world and the page's world card says "voice chat is on in the world; push V to talk".

## 3. Transport: three options, with numbers

### Shared numbers

- Opus voice at 24 to 32 kbps (Chrome's default for a mono voice track is about 32 kbps; it can be pinned with `maxBitrate`). Packets
  every 20 ms, 50 a second. Per packet over the wire: 20 bytes IP, 8 UDP, 12 RTP, 10 SRTP auth tag, about 40 to 50 bytes of headers,
  so 2 to 2.5 KB/s of overhead per stream: **one stream costs about 5 to 6 KB/s, 40 to 48 kbps**, while the sender speaks. Silence with DTX
  is 1 to 2 kbps. The planning figure below is **48 kbps per active stream**.
- Who talks: in a fight, 2 to 4 people speak at once at the most; everyone at once is the worst case, not the plan.
- Compare with the game itself: about 5.5 KB/s per client each way for an 8-player match over wss (server-sizing, section 6). One voice
  stream is the whole game's traffic; a mesh of 7 is seven times it.

### Option A: WebRTC mesh, peer to peer, the VM only signals (and relays for the few who need TURN)

Each page opens one `RTCPeerConnection` per other member of the lobby. Signaling (offer, answer, ICE candidates) travels as `VOICE` lines
on the existing lobby WebSocket. The server relays them by name, nothing more. NAT traversal: STUN (free, any public server or coturn on
the VM) gets most pairs through; the pairs that cannot (symmetric NAT on both sides, UDP-blocked networks, about 10 to 20% of pairs in
published WebRTC statistics; measure ours) need a TURN relay, which is coturn on the VM.

| Players | Peer connections per page | Upload while you speak (all peers in range) | Download, 3 speakers | Opus decoders per page |
|---|---|---|---|---|
| 8 | 7 | 7 x 48 = 336 kbps | 144 kbps | 7 |
| 16 | 15 | 720 kbps | 144 kbps | 15 |
| 30 | 29 | 1.4 Mbps | 144 kbps | 29 |

With **range gating** (a sender stops sending to a peer beyond the far radius; the receiver tells it with one signaling line, or the sender
computes it from the same positions, since both run the same simulation), upload while speaking is 48 kbps times the players in range,
in a 30-player city perhaps 5 to 10: 240 to 480 kbps. The decoders stay allocated but idle.

- **VM cost:** signaling only: a few KB per join (an SDP is 2 to 4 KB; ICE candidates a few hundred bytes each). coturn: about 10 to 20
  MB resident, a few percent CPU per relayed stream, egress 48 kbps per relayed stream each way. With 15% of pairs relayed in an 8-player
  room and 3 speakers, that is about 3 relayed streams, 150 kbps, 65 MB an hour. Read the GCP egress price when it matters; at the order of
  ten cents per GB this is cents a night.
- **Pros:** no audio on the server (privacy claim, no new process to run, no new memory on a 480 MB VM); lowest latency (one hop); the
  server change is 100 lines of relay; the page owns everything; works with 2 players and the same code works with 8.
- **Cons:** scales with N squared in connections; 29 peer connections on a page is heavy (each has its own DTLS handshake, ICE agent and
  encoder instance; Chrome is fine at 30, but the handshakes on join of a 30-player world take seconds and a reconnect storm when the
  world rotates is possible); upload cost falls on the speaker; peers see each other's addresses; a weak uplink (mobile, 1 to 2 Mbps up)
  cannot speak to 15 people at once without gating.
- **Fit for the page:** the game runs on the main thread; WebRTC's network, encode and decode run in the browser's own threads, so a
  mesh costs the game thread little. The Web Audio graph (section 4) runs on the audio rendering thread.

### Option B: an SFU on the VM

A selective forwarding unit: each page sends its one stream to the server and receives from it the streams it should hear. The server
decrypts and re-encrypts each packet (every peer connection has its own SRTP keys) but does not decode audio. Candidates: Pion (Go, the
SFU is a few hundred lines on top of the library, 30 to 60 MB resident), mediasoup (Node plus a C++ worker, about 100 MB), LiveKit server
(Go, batteries included, selective subscription built in, 100 MB and up). Writing an SFU into `wotm_server` in C++ (libdatachannel plus
libsrtp) is the biggest build and the only one with no new process; not recommended.

| Players, 3 speakers | Server receive | Server send (no gating) | Server send (gated, 8 in range) | Packets a second out |
|---|---|---|---|---|
| 8 | 144 kbps | 3 x 7 x 48 = 1.0 Mbps | same (all in range) | 1,050 |
| 30 | 144 kbps | 3 x 29 x 48 = 4.2 Mbps | 3 x 8 x 48 = 1.15 Mbps | 1,200 to 4,350 |
| 30, worst case all talking | 1.4 Mbps | 30 x 29 x 48 = 42 Mbps | 30 x 8 x 48 = 11.5 Mbps | 12,000 to 43,500 |

- **VM cost:** CPU is per packet (SRTP decrypt plus encrypt, about 5 to 10 microseconds each on a slow vCPU): 4,350 packets a second is
  2 to 4% of a vCPU, within the e2-micro's quarter-vCPU share next to one 8-player game (9.2%) and Caddy; the all-talking 30-player worst
  case (43,500 packets a second) is not. Egress is the real cost: 4.2 Mbps for a 30-player fight with 3 speakers is 1.9 GB an hour, about
  two hundred dollars a month at the order of ten cents per GB for 24 hours a day, cents to a few dollars for a few game nights; the gated
  figure is a third of it. Memory: 50 to 100 MB of the 480 MB free is the tightest number on this VM.
- **Network:** the SFU needs a UDP port open on the VM (and a TCP fallback for UDP-blocked networks, on a port other than 443, which
  Caddy holds). WebRTC media cannot pass through Cloudflare's proxy; the direct hostname `ws.playwotm.com` already exposes the VM's
  address, so the SFU uses it. No TURN is needed in practice: the server has a public address, so every client's own NAT lets the
  return traffic in (a client on a UDP-blocked network still needs the TCP fallback).
- **Pros:** one upload per speaker whatever N; the server knows who is in range (the page tells it which seats it hears, or the server
  reads positions from a per-page `HEAR` line) and forwards only those; hides addresses; spectators are cheap subscribers; the join of a
  30-player world is one connection, not 29.
- **Cons:** audio passes through the server (still encrypted hop by hop, but the server could decrypt it; the privacy claim becomes "we
  do not record" instead of "we cannot"); a new daemon, a new port, a new systemd unit and its upgrades on a VM the deploy owner
  already runs at its memory limit; egress bills grow with players; a second hop of latency (20 to 40 ms more).

### Option C: a hosted SFU

Cloudflare Realtime (formerly Calls), LiveKit Cloud, Daily and the like: the page connects to their media servers, our server does only
room tokens. Pricing is per GB of media or per participant minute and has free tiers that cover a hobby project; read the current
pages before counting on a figure, and expect to leave the free tier only with regular 30-player nights.

- **Pros:** no VM cost, no new daemon, global edge (lower latency for far players than our single us-east1 VM), scales to 30 and beyond
  without thinking, built-in TURN, selective subscription in every product.
- **Cons:** a vendor account and API keys in the deploy, a third party that hears the audio (their terms say they do not record; still a
  third party), the page gains an SDK (LiveKit's is about 300 KB; Cloudflare's is plain WebRTC with an HTTP API, no SDK), a dependency
  the "built from your own ISO, played on a server with no game code" story did not have, and a bill tied to someone else's pricing.

### Comparison

| | A: mesh | B: SFU on the VM | C: hosted SFU |
|---|---|---|---|
| Server work to ship | 100 lines of relay, coturn package | new daemon, port, unit, token code; 500 to 1,500 lines if Pion | token endpoint, 100 lines |
| Page work | the same WebRTC code in all three; mesh adds per-peer bookkeeping | subscription messages | subscription via vendor API |
| Audio on our server | never | yes (encrypted per hop) | no, on theirs |
| VM memory | 10 to 20 MB (coturn) | 50 to 100 MB | 0 |
| VM egress, 8 players, 3 speakers | 0 to 150 kbps (relayed pairs only) | 1.0 Mbps | 0 |
| VM egress, 30 players, 3 speakers, gated | 0 to 500 kbps | 1.2 Mbps | 0 |
| Speaker's upload, 30 players, gated | 240 to 480 kbps | 48 kbps | 48 kbps |
| Latency | one hop, best | plus the VM round trip | plus the edge, usually less than B for far players |
| 2 to 8 players today | fits | fits, over-built | fits |
| 10 to 30 players later | fits with range gating; join storms are the risk | fits CPU-wise when gated; egress bill; memory tight | fits |
| Address exposure | peers see each other (relay-only option hides) | hidden | hidden |

### Recommended: A now, designed so B or C can replace the transport later

Mesh is the right first step for 2 to 8: it needs almost no server, keeps audio off the VM (the strongest privacy claim, and the VM is
already at its memory and CPU comfort limit with Caddy and one match), and the page code it needs (`getUserMedia`, peer connections,
the audio graph, positions) is the same code every option needs. Range gating from the local simulation makes the mesh hold at 30 for
the bandwidth; what it does not fix is the connection count and the join storm, and that is the measurement that decides the next
transport: when a 16-player world shows joins slower than 3 s or the page's frame pacing moves (`web/diag.js` already measures `late`
frames), move to C (Cloudflare Realtime, since the site is already behind Cloudflare and the API is plain WebRTC with no SDK) or B
(Pion on a bigger VM). The page therefore puts the transport behind one small interface (`VoiceTransport`: `join`, `leave`, `send(track)`,
`onRemote(seat, stream)`, `setHear(seat, bool)`), and nothing above it (audio graph, UI, positions) knows which one is in use.

## 4. Proximity: how the volume is computed

### Positions from the local simulation

A native hook publishes, once per game frame after the simulation step (the same place `publishKillsAndDeaths` is called from), for each
of the 8 slots: x, y, z of the monster's `_cs` position (`Monster + 0xC` is the `_cs*`, position at `+0x10`), and for the local view the
camera's position and its right and forward rows (`viewInfo[view]`'s `_cs`, rows at `+0x20`). Published as atomic cells the page reads
through one exported function (`wotm_web_voice(i)`, the pattern of `wotm_web_result`), about 40 floats, with a frame counter cell written
last so the page can read a consistent set (the two-reads-agree trick of `readStable` works here too). Monster slots follow the `MATCH`
seat order, so seat `i` of the lobby is slot `i`; the page already knows its own seat (`WOTM_LOCALPLAYER`).

The hook reads game memory and writes cells; it never writes game state, so it is `PRESENTATION` in `tools/build_id.py` and does not move
the simulation id. The world's K/D overlay already polls cells at 250 ms; voice polls them per animation frame (`requestAnimationFrame`),
since a 250 ms step in panning is audible.

### The attenuation model

Per remote seat, each animation frame:

- `d` = distance between my monster and theirs, in game units. The game's units are unknown to this note; the spike of phase 2 measures a
  monster's height (`h`) by reading two monsters' positions in a known pose, and the radii below are in heights.
- Gain `g(d)`: 1 up to the near radius `R0` (about 2 heights: punching distance, full volume), then `R0 / d` (inverse distance, the
  natural law and what the Web Audio `PannerNode` does with `distanceModel: 'inverse'`, `rolloffFactor: 1`) down to the far radius
  `Rmax` (about 15 heights, roughly a city block), where it is cut to 0 and the sender is told to stop (range gating), with a 1 height
  hysteresis so a monster dancing at the edge does not flap the stream.
- Panning from the camera: the `PannerNode` takes the source position and the `AudioListener` takes the camera's position and orientation
  (`forwardX/Y/Z`, `upX/Y/Z`), so left and right follow where the camera looks; `panningModel: 'equalpower'` (HRTF costs more CPU and is
  wrong for a third-person camera). The listener's **position** for attenuation is the monster, not the camera (section 1), so the graph
  uses a `GainNode` for `g(d)` computed in JS and a `PannerNode` with `distanceModel: 'linear'` and a huge `maxDistance` for direction only.
  Positions are set with `setValueAtTime` ramps over one frame to avoid zipper noise.
- The lobby (no fight) sets `g = 1`, centered.
- Settings expose `R0`, `Rmax` and a **proximity off** switch (flat volume in the fight) for players who want a party line.

### The audio graph

```
remote MediaStream (one per seat)
  -> MediaStreamAudioSourceNode
  -> GainNode (per player: mute, volume slider)
  -> GainNode (proximity g(d), set per frame)
  -> PannerNode (direction from the camera)
  -> AnalyserNode (speaking indicator; tap, not in the chain)
  -> GainNode (voice master volume)
  -> AudioContext.destination
```

One `AudioContext` of its own at 48 kHz, separate from the game's (raylib's `ScriptProcessorNode`): the movie overlay suspends the game's
contexts (`installAudioHold`) and voice should keep going through an intro movie; and a separate context can be resumed on the mic click
(autoplay policy) without touching the game's. No `AudioWorklet` is needed for the mix: the nodes above do it on the audio thread with no
JS per sample. An `AudioWorklet` enters only if we later add our own voice processing (a noise gate, a level meter cheaper than an
`AnalyserNode` poll); the sender side uses the browser's processing (below).

The two mixes (the game's and the voice's) meet at the device. Ducking the game under speech is a setting for later, done by scaling the
game's master volume (raylib `SetMasterVolume` through an exported function) from the speaking indicator.

### Known browser pitfall

Chrome needs a remote WebRTC `MediaStream` to be attached to a media element before Web Audio receives its data (a long-standing bug):
each remote stream also goes into a muted `<audio>` element that is never heard. Firefox and Safari do not need it and do not mind it.

## 5. Browser support and audio processing

- **Chrome, Edge, Brave:** full WebRTC, Opus with DTX, `setParameters` for bitrate, `PannerNode`, `AudioWorklet`. Brave's shields can
  block WebRTC's address leak (its "WebRTC IP handling policy"), which makes mesh ICE fall back to relay; the page's "no voice link"
  state (section 6) covers it. Brave is in the test matrix.
- **Firefox:** full WebRTC; `RTCRtpSender.setParameters` encodings exist; `dtx` is not configurable (the page's level gate does the
  same). Firefox references all of the page's output in its echo canceller, so a speaker player's game sound is removed from their mic.
- **Safari:** WebRTC and Opus since 11; `getUserMedia` only on HTTPS and only after a user gesture (the mic click is one); the
  `AudioContext` must be resumed from a gesture too (same click). Safari does not implement `dtx` and its `AudioListener` lacks the
  `positionX` AudioParams on older versions (use `setPosition` fallback). The page's browser check already gates play on JSPI and
  SharedArrayBuffer; voice adds nothing to that gate, it only hides the mic button when `RTCPeerConnection` is missing.
- **Echo cancellation:** the sender asks for `echoCancellation: true, noiseSuppression: true, autoGainControl: true` and the
  `voiceIsolation` hint where it exists. What the canceller removes differs: Firefox removes all of the page's output; Chrome's reference
  signal covers the page's output on macOS and Windows and only WebRTC playback on others; Safari's covers system output. A speaker player
  with a fast game mix can therefore leak game sound into their mic on some platforms, and push-to-talk by default limits the damage. The
  Settings line says "headphones recommended". Measured, not assumed: the audio probe (`tools/browser_mp_test/lib/audio.mjs`) reads the
  buffers; the voice tests read what the sender's track carries while the game plays sound into a muted output.
- **Mobile:** the page already treats phones as 30 Hz devices; voice on a phone adds encode and the WebRTC stack to a device that is at
  its limit, so the mic button is shown but open mic is not offered there (push-to-talk only).

## 6. Failure modes

| What goes wrong | What the player sees | What the code does |
|---|---|---|
| Mic permission refused or no device | "no mic" button state and reason; still hears others | receive-only peer; a later click asks again |
| Browser blocks the mic at the site level | "mic blocked in the browser settings" | `permissions.query` where available |
| A peer cannot be reached (NAT, firewall, Brave shields) | a crossed-out link icon on that player's name; others fine | ICE fails after its timeout; retry with relay-only (`iceTransportPolicy: 'relay'`) once; then give up for that peer |
| No UDP at all (office network) | the whole lobby shows no voice link | TURN over TCP 443 is not possible on this VM (Caddy); coturn on TCP 3478 and TLS 5349; if those are blocked too, voice is off and the icon says so |
| A player's uplink is too weak (mesh, speaking to many) | others hear them choppy | `getStats` shows packet loss; the page lowers `maxBitrate` to 16 kbps and shrinks `Rmax` for that sender's gating; a last step is "your connection cannot carry voice to this many players" and mute-mic |
| Tab in the background | Chrome throttles timers to 1 s; WebRTC keeps flowing; positions stop updating | the per-frame gain update pauses; the last gains stay, which is right for a hidden tab |
| The game stalls or a Waiting for <name> hold | voice keeps going (it is not in lockstep) | nothing; this is a feature: players can say "I'm back" |
| Rollback or a resync of the simulation | positions jump a frame or two | gains are ramped over one frame; a jump of a few units is inaudible |
| The lobby socket drops and the page rejoins the world | voice drops with the lobby | peers are torn down on `LEFT`; the rejoin runs the join again |
| The world rotates (everyone leaves and rejoins) | voice reconnects with the lobby | the same as above; with 30 players this is the join storm to measure |
| Signaling flood or abuse | nothing | `VOICE` lines get the chat's rate limit (a burst for the handshake, then a few a second) and a size cap (8 KB: an SDP with many candidates) |
| Someone shouts or plays music | mute them (two clicks), mute everyone (one), report | per-player and global mute; the report line |
| Voice is costing frames | an advisory on the ping line | `diag.js` `late` frames rise while voice is on and not otherwise: the page says so and offers mute everyone; no automatic action |
| `AudioContext` suspended by autoplay policy | no voice until a click | the mic click resumes it; a receive-only player gets a "click to hear voice" line, as the game already asks for a click to start |
| Server too old for `VOICE` | the mic button is hidden | the wire level: the page sends `wire=4`; a `WELCOME` without `wire=4` or above means no voice on this server |

## 7. Wire additions (level 4)

Client to server, only from a member of a lobby, any time (before and during the match):

- `VOICE on|off` : I am in voice (receive-only members say `on` too). The server tells the lobby `VOICE <code> <name> on|off` and sends
  a joiner the current list (`VOICE <code> <name> on` per member).
- `VOICE to <name> <kind> <payload>` : a signaling message for one member; `kind` is `offer`, `answer`, `ice` or `bye`; the payload is
  the SDP or candidate JSON, base64 to keep it a single word (the lobby protocol is words separated by spaces). The server relays it as
  `VOICE <code> from <name> <kind> <payload>` and never looks inside. Size cap 8 KB (`kMaxVoiceBytes`), rate: a burst of 40 lines then
  5 a second per member (a 29-peer join sends 29 offers and about 100 candidates; the limit is per sender, so the storm is bounded).
- `VOICE hear <name> 0|1` : range gating; the server relays it like `to`. Optional: in a mesh both ends know the positions, so phase 2 can
  skip this and have the sender gate itself; it exists for an SFU later.
- `SET voice=0|1` (owner, private lobbies): voice allowed in this lobby; the lobby's `SETTINGS` line carries it; `0` tells every member
  `VOICE <code> off`.
- `REPORT voice <name>` : the report line (the Send report card). Journal only.

Server to client: the `VOICE <code> ...` lines above, only to members at wire level 4 or above (the rule in "Wire versions"). The TURN
credentials: `TURN <url> <user> <password> <ttl>` on `VOICE on`, generated with coturn's shared-secret scheme (HMAC of expiry and name),
so no static password is in the page.

## 8. Phased plan, with line estimates and tests

Line estimates are for a frontier model writing it, counted as lines of code and tests added, not time.

**Phase 0: spike (throwaway).** Two pages on `localhost`, mesh over a hand-written WebSocket relay, push-to-talk, headless Chromium with
`--use-fake-device-for-media-stream` and `--use-fake-ui-for-media-stream` (no real mic, no prompt, muted output). Learn: does a muted
`<audio>` plus Web Audio graph receive the stream in Chrome and Firefox; how long a 7-peer and a 29-peer join takes; what `getStats`
shows. About 250 lines, kept out of the repo (or under `tools/spike/` and deleted). Tests: none; it is a spike.

**Phase 1: lobby voice, flat, mesh, push-to-talk.** `VOICE` lines in `wotm_net_server.cpp` and `wotm_net_proto.hpp` (relay, list, rate
limit, size cap, `SET voice=`), about 150 lines plus 120 of unit tests in `wotm_net_test.cpp` (relay reaches the target only, a non-member
is refused, the burst limit, the level-4 gate, `SET voice=0` drops everyone). `web/voice.js` (`VoiceTransport` mesh, `getUserMedia`,
push-to-talk, join and leave with the lobby), about 400 lines, plus `voice.test.mjs` (node, with a fake `RTCPeerConnection`: state
machine, offer collision handling by name order, teardown on `LEFT`), about 200 lines. The mic button and the speaking indicator in
`front.js` and `index.html`, about 120 lines. `WIRE = 4`, `kWire = 4`, `docs/ONLINE.md` section. The real-browser test (`browser_mp_test`)
gets a `--voice` case: two Chromium tabs with fake devices, one holds the key, the other's `AnalyserNode` reads a level above the floor
and nothing when released; the output stays muted. About 150 lines. Done when two players in a private lobby and in the world hear each
other in Chrome, Firefox and Brave (the project rule: a claim is proven in real browsers).

**Phase 2: proximity.** The native hook (`native/wotm_voicepos.hpp`, `wotm_web_voice`, the call after the simulation step), about 80
lines, filed as `PRESENTATION`; a unit test against a RAM image is impossible without the disc, so the test is the page-side one: the
`browser_mp_test` match case reads the cells during a real fight and checks that two monsters that start on opposite sides of the
stage have a distance in the expected band and that it falls when one walks toward the other (scripted inputs exist in the harness).
The audio graph and `g(d)` in `web/voice_space.js`, about 150 lines, with `voice_space.test.mjs` for the gain law, hysteresis, the
camera-to-listener mapping and the ramp, about 120 lines. The unit calibration (a monster's height in game units) is a one-off
measurement written into the note that closes this one. Settings: `R0`, `Rmax`, proximity off, about 60 lines.

**Phase 3: controls and safety.** Per-player mute and volume in the member list and pause overlay, persisted by name; voice master
volume; device picker; mic test meter; open mic with the level gate; safe mode; the report line; the privacy page sentence. About 300
lines of page code and 150 of tests (`settings.test.mjs` additions, a `report_ui.test.mjs` case). Headphones note and the "no voice
link" states.

**Phase 4: NAT traversal in production.** coturn on the VM (a package, a systemd unit, a shared secret in the private Caddy-side config
the deploy owner keeps), the `TURN` line with HMAC credentials, about 80 lines of server code and 60 of tests (credential format, TTL).
The relay-only privacy option. Measure the relayed share with `getStats` (`candidate-pair` `relay`), reported in the DIAG lines as a
count, never an address.

**Phase 5: 10 to 30 players.** Range gating with the sender's own positions (about 100 lines, tests for the hysteresis with scripted
positions), `getStats`-driven bitrate backoff (about 80 lines), and the measurement that decides the transport: a `load_voice.sh` that
opens N headless pages with fake devices against a test server and records join time, late frames and CPU, for N = 8, 16, 30. If the
join storm or frame pacing fails at the target, phase 6 is the second `VoiceTransport` (Cloudflare Realtime first, about 300 lines plus
the token endpoint), with no change above the interface.

Total through phase 4: roughly 1,100 lines of code and 800 of tests, over six or seven PRs, each one shippable (phase 1 alone is a
usable lobby party line).

## 9. Non-goals and anti-goals

- **Non-goals (now):** video; text-to-speech or speech-to-text; team channels (no teams in the game); recording or clips; voice in the
  native (Windows) build (its launcher has no browser; it can come later over the same `VOICE` lines with libdatachannel, and the mesh
  is cross-platform by nature); a moderation backend beyond mute, kick and the report line.
- **Anti-goals (this would make it a failure even if it works):** voice that costs the game frames (the game is the point; voice
  measures itself and offers to get out of the way); any path where audio is stored or where the server could listen without a visible
  architecture change (the mesh keeps the server deaf; moving to an SFU is a documented decision, not a drift); a mic that is on
  without the player knowing (opt-in, push-to-talk default, the browser's indicator never worked around); a feature that needs a
  vendor account to play at all (hosted SFU, if ever, is the transport for big worlds, with mesh still the fallback).

## Discarded

- **Voice over the game's own match socket or the lobby WebSocket** (raw Opus frames in WebSocket messages, mixed in an `AudioWorklet`):
  every byte would pass Caddy and the single-threaded server as TLS WebSocket frames, which already costs more than the game relay
  (server-sizing, section 6), and WebSocket is TCP, so one lost packet stalls the voice behind it. WebRTC gets UDP, jitter buffers,
  Opus with packet-loss concealment and echo cancellation for free.
- **Positions over the network** so the server or the peers attenuate: unnecessary, the simulation is identical everywhere, and it would
  add a message per frame per player. Positions are read locally.
- **Server-side mixing** (an MCU that decodes, mixes per listener and re-encodes): 30 listeners times a mix is far beyond the e2-micro
  and gives up end-to-end encryption for no gain.
- **HRTF panning:** more CPU on the audio thread for a third-person camera where left and right is all the player can place.

## Decisions taken for Lane

Each line: the question the brainstorm would have asked, the pick, why.

1. **Why this feature, and what is success?** Pick: social fun in the global world, the free-for-all city where strangers meet; success
   is players talking during a fight with the game's frame pacing unchanged and nobody surprised by an open mic. Why: the world is the
   newest and most public part of the page and the one with no text chat.
2. **Which transport first?** Pick: WebRTC mesh with the VM signaling (option A), behind a `VoiceTransport` interface. Why: no audio on
   a VM already at its memory and CPU comfort limit, the strongest privacy claim, and the smallest server change; the page code is the
   same for any later transport.
3. **Push-to-talk or open mic by default?** Pick: push-to-talk, open mic as a setting (not on phones). Why: a public world, kids, and
   echo of the game's sound from speaker players; the browser's echo cancellation does not cover every platform.
4. **Where is the listener for attenuation?** Pick: the player's monster, with the camera deciding only left and right. Why: the camera
   orbits and pulls back; distance that changed with the camera would feel wrong in a fight.
5. **Voice in the lobby before the match?** Pick: yes, flat volume, the same session continues into the fight. Why: a party line while
   waiting is the common case in the world's countdown, and a rejoin at match start would drop the first seconds of the fight.
6. **Can a lobby owner turn voice off?** Pick: yes for private lobbies (`SET voice=0`); the world always has it. Why: private lobbies are
   friends who can decide; the world has no owner.
7. **Mute persistence?** Pick: by player name in `localStorage`, stated as a convenience. Why: no accounts exist; a name-based mute is
   what the page can do today without inventing identity.
8. **Address exposure of peer-to-peer?** Pick: accept it for now, filter host candidates, offer relay-only in Settings; note it as a
   reason to move to an SFU later. Why: the players already share a lobby; a public world is the only new exposure and the switch exists.
9. **Where does the design live?** Pick: this folder, as the task asked, not `docs/superpowers/specs/`. Why: the repo's convention puts
   dated design notes in `docs/investigacoes/<date>/`, next to the spectate and server-sizing notes it cites.
10. **Spectators?** Pick: receive-only, listener at the followed seat, designed in but built with the spectate work. Why: nothing in the
    transport changes for a receive-only peer; the spectate design is not built yet.
11. **Phase 1 scope?** Pick: lobby party line, push-to-talk, mesh, three browsers; proximity is phase 2. Why: it is the smallest
    shippable slice that proves the transport and the browser matrix before the native hook is written.
12. **Builder check?** Pick: not run; the coordinator decides whether a reviewer reads this before the plan. Why: the task asked for
    the spec and the decisions; a review by the other model family is the project's rule for code, and the plan is where the questions
    would land.
