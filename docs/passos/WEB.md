# The browser version

The whole port (the recompiled game, the PS2Recomp runtime and `native/`) built with Emscripten into one WebAssembly module, plus a
page in `web/`. It runs in Chrome, Edge, Brave, Firefox and Safari 27 on a computer, in Chrome on an Android phone and on an iPhone or iPad with iOS 27. The disc is never part of the build or the repo: the page reads it from a `data/`
folder its server provides.

**Direction: browser first.** The browser version is the product. Mac-native features, Mac friends zips and browser-versus-Mac cross-play
runs are not release gates. The native build and its tests stay in CI because the browser game is built from the same code. Chrome and
Firefox on a computer are supported (Edge works too), and so are Safari 27 on a Mac and iPhones and iPads with iOS 27 (JSPI arrived in
WebKit 27).

## Build
`sh tools/build_web.sh` configures `<runtime>/build_web` once (the same game flags as `build_dev`, raylib's web platform on WebGL2, no
FFmpeg), builds `wotm` and assembles `<runtime>/web_dist`:
- `index.html` and the `web/*.js` scripts;
- `wotm.js` and `wotm.wasm` (about 40 MB, about 4 MB brotli);
- `version.json`: the wasm's SHA-256, the full build id (`build`), the simulation id (`sim`, which the page sends and lobbies compare)
  and the page id (`page`, `tools/page_id.sh`: a hash of both ids and every file of the dist, the build's folder on the site)
- with `--big`: `big/wotm.js` and `big/wotm.wasm`, the game with 128 MB of guest RAM (`<runtime>/build_web128`, the same size and
  simulation id), and `"big": {"wasm": <its SHA-256>, "ram": 128}` in `version.json`. The page loads it only for a big-map stage
  (`docs/ONLINE.md`, "Big maps"). Its wasm is warmed once: for a big-map match (the 64 MB prefetch stops), or, once the 64 MB
  prefetch has settled, as soon as the front panel's list says the world plays a big-map city (`LOBBY ... bigmap=1`, `boot.js`
  `wotmWarmBigMap`), so a player who reads the panel first joins with it in the cache
  (`tools/build_id.py`, the same ids as `build_dev` for the same sources);
- `mods/`: the repo's enabled mods and `mods/manifest.json` (file list and hash), from `tools/web_mods.py`;
- `entry.html`: the site's entry page (below).

**Versioned builds.** The site serves each build at its own address, `/b/<page id>/`: the whole dist, `index.html` included, whose
references are relative, so a build's scripts and wasm never change at their address and a browser or the edge can keep them. The
site's `/` is the build's `entry.html`, an inline page that only sends the browser on to `b/<page id>/` with the address's query (an
invite's `?join=`) and hash; it costs one small request (`node tools/browser_mp_test/versioned_builds.mjs --measure N --rtt ms`
times it). The site is served at its origin's root: the disc is shared by every build at `/data/`, which the page and the game
(`native/wotm_webdisc.cpp`) name from there, and so are the public files (`/manifest.webmanifest`, the icons). Invite links name the site's root (`web/lobby.js` `inviteLink`),
so they open the newest build. `/b/index.json` lists the builds the site keeps (`{builds: [{page, sim, time}]}`): when a lobby runs
another build, the server refuses the join with that build's simulation id, and the page opens the newest kept build with it and the
lobby code (`web/builds.js`), so a deploy during a session doesn't turn players away. localStorage, the private file system (saves,
settings, creations) and the Cache API belong to the origin, so every build has them. `node tools/browser_mp_test/versioned_builds.mjs`
checks all of it on a local site laid out the same way.

It needs Emscripten (`EMSDK`, default `~/emsdk`) and the translated game (`sh tools/setup_runtime.sh`). The link options (JSPI, WASMFS,
pthreads, WebGL2, `web/data_retry.js` as a `--pre-js`) live in the PS2Recomp seam (`tools/runtime_patch/wotm-runtime.patch`).

## Run locally
`python3 tools/serve_web.py --site <runtime>/web_dist --data <folder with SCUS_971.97 and game.iso>` serves the page with the
cross-origin isolation headers (COOP `same-origin`, COEP `require-corp`) that SharedArrayBuffer needs, and the disc both as numbered chunk
files (below; the hashes of each file are computed on first use, a few seconds for the ISO) and as whole files with byte ranges.
`--chunks only` serves no whole files, as the site does once split; `--chunks off` has no chunk files, as a site that is not split yet.
For online play start `wotm_server --ws-port <port>`; a page opened from `localhost` or `127.0.0.1` takes `?server=ws://127.0.0.1:<port>`
(a public page always uses its own host). Use one browser profile per player: tabs of the same profile share the saves.

## In the page
- **Front panel loading:** Single player, Host online and Join are `disabled` in the HTML and `front.js` enables them in the same step that attaches
  their handlers, so no press lands on a dead button. `index.html` preloads every module `front.js` imports, directly or not
  (`<link rel="modulepreload">`; `web/page_startup.test.mjs` fails when the list and the import graph differ). The card is anchored to the top of
  the screen (on a phone held sideways, 500 px tall or less and 560 px wide or more, it drops the banner and the tagline and puts the
  choices in two columns, Single player and the world on the left and Play online on the right, so all of them show without scrolling:
  `node tools/browser_mp_test/front_fold.mjs`), the device note and the Firefox tip sit below the actions, and the open lobbies area is there from the start with
  "Looking for open lobbies…" and room for the two-line empty message; it stays on the page, greyed while a join is under way and with a
  message in its place when the server cannot give the list, so no control above it moves after the first paint (the controls below it move when several lobbies arrive). A button shows a pressed
  state at once (`:active`, `touch-action: manipulation`), and Host and Join say what they are doing in the status line. Join global world,
  Watch, Host and Join with an empty name also mark the name box (`aria-invalid`, a red ring), bring it into view and focus it, since the
  status line can be off-screen on a phone held sideways (`web/name_field.js`; a typed name clears the mark;
  `node tools/browser_mp_test/name_first.mjs` checks it in WebKit, Chromium and Firefox). Controls are 44px on
  any device with a touch screen (`pointer: coarse` or `any-pointer: coarse`) and 24px otherwise; field borders are 3:1 against the panel.
- **Front panel start:** the status line says "Loading…" (`data-pending`) until `init()` runs. A script of `front.js`'s module graph that cannot be
  fetched, has a syntax error or throws as it runs replaces it with "The page could not load…" (a head script decides from the page's module
  scripts and `modulepreload` links; a failed icon, stylesheet, preload link or unrelated script does not). After 6 s without `init()` it says
  "Still loading…". A broken classic script that `init()` needs ends in `init()`'s own message.
- **Front panel layout:** the panel is the page's `<main>`. Home has Name and Monster, one filled button (Single player) and a "Play online"
  region (Host online, join with a code, open lobbies). The lobby shows its code large next to Copy invite link, the members as rows with
  their ping and device chips, Stage and Wins side by side, the Rules group, then Start (the owner only) beside Leave, then the chat. A
  browser that cannot run the game (Safari before 27, an iPhone before iOS 27) sees only the reason, as a note, and no controls. The status bar under the panel is
  not drawn while the panel covers the stage. Colour scheme is dark (`color-scheme`), so selects, scrollbars and checkboxes match.
- **Disc:** `/disc` reads `data/` in 1 MiB range requests, each fetched once: in every browser the game fetches them itself, beside
  the page's thread (the range disc, `native/wotm_webdisc.cpp`, "Disc and saves" below); without the files' sizes (a HEAD that failed)
  it is a WASMFS fetch backend (`native/wotm_webfs.cpp`). `web/data_retry.js` retries network and 5xx failures in every thread and reports each chunk, which
  `web/loading.js` shows as "Downloading game data 34% (9 of 27 MB). Only the first visit downloads this much." over the game.
  After boot, a stage or monster not cached yet makes the game wait on its download on a black screen: while such a download goes on
  (over a second, gaps up to 3.5 s counted as the same load) a note in the middle of the screen says "Loading game data (N MB)"
  (`StreamActivity`; the count starts over after 10 s without a chunk). The chunks come from the disc channel: the fetch path's and
  the game workers' synchronous reads (`syncChunkReader`'s `onBytes`). Two game tabs of one site share the channel, so a
  download in one shows the note in the other.
- **Disc cache:** `web/disc_cache.js` (loaded by the page with a script tag and, in the game's workers, by `data_retry.js`; it is not in the `--pre-js` list, so a change to it leaves both build ids alone) keeps the disc's
  1 MiB chunks in the browser's Cache API, one cache per disc file and version (its ETag), each chunk stored with its SHA-256 and checked
  before use; a chunk missing or failing the check comes from the network. Nothing is stored when the Cache API is missing, the HEAD
  gave no ETag or storage is 90% full. From the page's load, while the player is on the front panel, `web/boot.js` drops the caches
  of other versions and fetches in parallel the chunks every boot reads (`web/boot_chunks.json`, written by
  `python3 tools/web_boot_chunks.py <boot log> <SCUS_971.97>` from a boot to the title); the game starts once they are in. For an online match
  `web/match_prefetch.js` fetches the chunks of the lobby's stage and of each member's monster and costume (`web/match_chunks.json`)
  once the lobby's choices have held still for 1 s, four at a time in the order the fight's load reads them: the stage's and the
  monsters' own files first, in the order of their first reads, then the sound banks, then the music (`kind` and `at` in
  `match_chunks.json`), a new choice stopping the fetch of the one it replaces; the
  game's boot asks again at once for what is still missing. A fight of 3 fighters or more (a world fight) loads the low resolution
  sound banks (`SND/*_LS.BNK` whose names the game's ELF holds, `many` in `match_chunks.json`; the disc's `3MILE_LS` and `GENMN_LS` are
  loaded by nothing) in place of the 2-fighter `_S` ones, but for the first fighter of exactly 3 (`SoundManager::loadRTSoundBanks`), so its
  prefetch leaves out the other fighters' `few`: the chunks that only their monster's `SND/<MONSTER>_S.BNK` covers, unless another list of
  the match has them; and it loads the stage's music (`music`: the
  stage chunks that only `VAG/*.VPK` streams of 2 MiB or more cover) once the stage is on screen; the music's header sectors are read
  during the load, on demand (prefetched, a header would make the whole stream load at once, beside the load). The boot's prefetch is
  what the load reads: the banks in, the music out, so the music's download does not share the line with the load; the range disc reads
  the music beside the page's thread, so the page never waits on it (on the WASMFS fetch backend a stream read the cache cannot serve
  would hold the page until it is in). A lobby that waits warms its match with the music and the banks; the whole-game prefetch has the
  banks. A fight's load reads the
  stage and each monster one file after another, so
  on a slow line a match waits at its first frames for the slowest player's download; the stage's two music tracks (11.5 MiB) start from
  their header sector and load on the sound engine's loader thread while the fight runs (`Engine::playStream`, silence until they are in;
  on the range-read disc the loader reads outside the file system's lock, `wotmWebRangeDiscRead`, because Firefox serves no worker's
  request while the main thread waits on one). The header read itself, and a bank's reads, are on the game's thread and decide handles
  and lengths the game reads back, so when one fails (a line down for longer than the fetch's own tries) it is tried again until it goes
  through, and the fight waits on that player (`Engine::readForGame`, `gameWait` in `wotm_snd.inc`). The wait ends without the
  read when the game stops or its match is over (rejected, desynced, connection lost); a read whose sectors are not all inside a file on this PC
  fails at once, the same on every PC. `match_chunks.json` comes from fight logs: `node tools/web_match_logs.mjs` (one direct fight per monster with that monster
  in both seats on stage 1, one per stage) then `python3 tools/web_match_chunks.py <data>/game.iso runtime/match_logs`: a file read in
  every monster's fight is the stage's, the rest of a monster's fight is the monster's, and its costumes follow the disc's file names
  (`MON/<NAME><costume>.*`, `RST/<NAME><costume>.AIC`), its `few` from its `_S` bank's file name, and `at` gives each stage's and
  monster's chunks their first read in ms after the match line in that stage's or monster's own log (a costume no log wore takes the
  times of the one its log wore); `music`, `many` and `kind` (a chunk's earliest kind of file: own files, `SND/*.BNK` banks, music)
  come from the disc alone, its directory and the bank names in its ELF (`--disc-lists` adds
  them to an existing file without logs). A map of the player's own (a map id as the stage) prefetches its monsters
  only. Once the boot's chunks and the wasm are in, `web/game_prefetch.js` fetches the rest of the game in the background: every chunk
  of `match_chunks.json` (every stage, every monster with all its costumes, the banks of fights of 3 or more) and the boot's, about 270 MiB, two 2 MiB runs at a time
  (one 1 MiB chunk at a time where the game runs on the page's thread: `support.js` `mainThreadFiles`, Firefox), skipping what the cache holds (`cachedChunks` reads the cache's keys only), so no later fight or menu waits on the network. It
  makes way for the game: from the game's start it holds until the runtime is up (the wasm download is no disc read), and any game
  read pauses it until the disc has been quiet for 5 s; a read says so as it starts and again as it ends (`{want}` on the
  `wotlane-disc` channel, from `cachingFetch`'s `onRead` and the Firefox XHR path: a slow read is no quiet disc), the first before the cache is asked, so a load the cache serves pauses it too (it wants
  the page's thread); a read the disc cache did not serve goes on the channel as it ends (a number: the HTTP cache may have answered it),
  a cache hit as `{hit}`, a chunk the cache keeps as `{stored}`, and bytes it leaves out (90% of the quota reached, a failed put, a
  worker's put of another file version) as `{refused, free}`, `free` being the room under 90% of the quota when that was the reason; the prefetch's own downloads
  go as `{prefetch: bytes}`, which the loading text, the streaming note and the diag leave out. It stops for good when an online
  match starts (the bandwidth is the match's), spares a phone's data plan where it can tell (`prefetchAllowed`: nothing with Save-Data on or on a
  cellular or wimax link, which `navigator.connection` gives on Chrome for Android; a touch-first device that does not say what link
  it is on, as Firefox and Safari do, waits until its player starts a single-player game, and then downloads the game even on a
  data plan), does nothing without a version (ETag) for a disc file, asks
  before every pass for room under 90% of the quota (the HTTP cache's copies of the chunk files count there too), and ends when a
  pass that asked for chunks left as many missing (the network keeps failing them, or the cache keeps nothing). In a fight it runs
  once the disc is quiet; its cost is the SHA-256 and the store of each chunk on the page's thread, which `prefetch_probe.mjs
  --flow fps` measures (frames of the seconds with background downloads against those without). It never calls `navigator.storage.persist()`: Chrome and Brave answer false to
  a new visitor and Firefox would ask with a prompt; the quota (2 GiB in Brave, 10 GiB in Chrome and Firefox on a desktop) holds the
  set. `node tools/browser_mp_test/prefetch_probe.mjs` measures it. The
  game's own reads from worker threads are synchronous XHR (below), which the Cache API can't serve, so the page starts a helper
  worker (`disc_cache.js` itself, named `wotlane-disc-cache`) that owns the cache for them: a game worker (its `XMLHttpRequest` is wrapped
  by `data_retry.js`'s `importScripts` of `disc_cache.js`) asks it over a MessagePort of its own, blocks on a SharedArrayBuffer until it
  answers, and after a read that went to the network hands it the bytes to keep. The page wraps its `Worker` constructor (`givePorts`)
  so that each worker Emscripten starts (named `em-pthread`) gets its port as its first message, which `disc_cache.js` takes in the
  worker ahead of Emscripten's handler (`takePort`); terminating the worker drops the helper's end. A BroadcastChannel can't carry the
  SharedArrayBuffer: Chromium delivers such a message as `null`. A worker without a port (a page of another build) reads from the
  network at once; a helper that doesn't answer within 300 ms is left alone for 2 s and the read goes to the network.
  `node tools/browser_mp_test/disc_helper_check.mjs` checks in the bundled Chromium, Firefox and WebKit that a worker's read is a hit. The page also fetches `wotm.wasm` from its load on, into the HTTP cache (served with an
  ETag and `no-cache`), so `wotm.js`'s own request only revalidates it. `web/wasm_cache.js` also keeps the wasm in the Cache API under its content hash (`version.json` `wasm`, checked against the downloaded bytes before it is kept; one copy, other hashes dropped), so a visit to a new build whose wasm is unchanged downloads nothing: a build's files have their own address, which the HTTP cache cannot match across builds. The prefetch compiles the wasm as it comes (`warmCopy`, `WebAssembly.compileStreaming`), while the page downloads the rest, and the game's load instantiates that module (`Module.instantiateWasm`, `boot.js`), so the compile is off the path to the game's start; a module that will not instantiate falls back to the cached copy, and a copy the browser will not run to the build's own wasm. `node tools/browser_mp_test/load_probe.mjs` times first, repeat and after-deploy visits to the title or a fight on a local copy of the site (the deploy owner's Caddyfile, brotli copies) behind a throttled line, in Chrome or Firefox (`--help`).
- **Disc chunks:** a split site serves the disc as 1 MiB files, so that a CDN caches all of it (Cloudflare Free caches no object over
  512 MB, and the ISO is 1.2 GiB): `/data/index.json` (`{chunkBytes, files: {name: {digest, size}}}`, the digest being the first 16 hex
  digits of the file's SHA-256), `/data/<digest>/manifest.json` (`name`, `size`, `chunkBytes`, `chunks`, `sha256[]`) and
  `/data/<digest>/<n>.bin` (a plain 200, the last chunk shorter, cacheable for good because a new disc is a new digest). The game, the
  fetch backend and `native/wotm_webdisc.cpp` know nothing of this: they still send HEAD and Range requests for `data/<file>`, and
  `web/disc_chunks.js` (a script tag in the page; the workers import it from `disc_cache.js`; like it, it is outside the `--pre-js` list, so
  the build ids stay) answers them: a HEAD from the index (the size, `Accept-Ranges` and an ETag of `"<digest>"`), a range GET from the
  chunk files that cover it, fetched in parallel (12 at a time in a thread) and each checked against `sha256[n]` before use. A chunk that
  fails its check, or comes the wrong length, is asked for again from `<n>.bin?retry=1` (another URL, so a bad copy kept by the edge or
  the HTTP cache is not served twice), three tries in all, and then the read fails. The Cache API layer above keeps its caches by the
  digest instead of the ETag. A 404 for `index.json` means the server is not split: every request goes to the whole-file URL as it does
  without this layer. An index that fails any other way is an error, not a fallback, so that a broken split is not hidden. Chunks are 1 MiB
  because the game reads the disc in 1 MiB aligned ranges (`kDiscChunkBytes`), the cache keeps 1 MiB blocks and `boot_chunks.json` lists
  them: a boot to the title is 27 requests of 1 MiB. Firefox's synchronous XHR path asks the helper first and reads the chunk files
  itself, one after another with synchronous XHR, when the helper doesn't have the range; it checks them with a JavaScript SHA-256
  (`sha256Sync`, because SubtleCrypto can't be awaited there) and hands the helper the bytes to keep. The loading counter counts each
  chunk that arrives, as it counts a range.
- **Saves and settings:** `/save` is the browser's private file system (OPFS) and the game's working folder (`WOTM_SAVEDIR=/save`), so
  `settings.ini`, the memory card and `mods/` survive a reload.
- **Disc and saves:** the WASMFS fetch and OPFS backends hand each read to a worker while the game's main thread waits; Chrome
  services those workers meanwhile, Firefox doesn't, and a read of the fetch backend holds the file while it downloads, so the sound
  engine's stream loader would hold the page's next read of the disc. So in every browser the page passes the disc files' sizes
  (`WOTM_DISC_SIZES`): `/disc` fetches its 1 MiB chunks itself, awaiting the fetch through JSPI on the main thread and with synchronous
  requests on the game's other threads, never holding a lock across a fetch (`native/wotm_webdisc.cpp`; the disc cache's helper worker
  serves those threads, `web/disc_cache.js`). Everywhere but Chromium (`web/support.js` `mainThreadFiles`) it also passes
  `WOTM_SAVE_MEMORY=1`: `/save` lives in memory, loaded from OPFS at boot and compared with OPFS every 60 frames, which writes back new,
  changed and removed files in the background (`native/wotm_websave.cpp`).
- **Mods:** before the game starts, `web/builtin_mods.js` mirrors the dist's `mods/` into `<OPFS root>/mods/<mod>/`, as
  `tools/sync_mods.sh` does natively; other folders (the player's creations, `web/creations.js`) are left alone. With the same files the
  mods digest equals a native install's. An online match starts without the files listed in `mods/web_after_first_frame.txt` (the
  title logo's PNGs; `tools/web_mods.py` marks them `afterFirstFrame` in the manifest, and a native test checks the digest leaves each
  out): once the fight is on screen the page fetches the ones missing from `mods/` at the lowest priority and stores them there for
  the next start (`storeTextures`). Every other file comes before the match. A match that started without a texture shows the
  original for that match. A game alone copies them at its start, as the title draws the logo. The marks count in the manifest's
  hash. Every tab copies and stores under one lock (`navigator.locks`, `wotlane-builtin-mods`). A copy or a store downloads first,
  outside the lock, so a failed download touches nothing and another tab's start never waits for it; it takes the lock only to look
  at the record (`builtin_mods.json`) again and write. While a copy rewrites the folders the record has an empty hash and lists the
  old and the new mods, so a copy cut off in the middle (a closed tab) is trusted by no build and redone whole at the next start.
- **Frames:** each presented frame awaits one `requestAnimationFrame` through JSPI. The game itself runs on its own thread and does not
  wait for presentation, so it keeps its 60 frames per second in a hidden tab.
- **Present phase:** each animation frame draws the newest captured game frame, so a capture that lands just before one is shown at once
  and one that just missed it waits a whole display frame. The present records every animation frame's time on `emscripten_get_now`'s
  clock (`performance.timeOrigin` plus the frame's timestamp) and the display's period (the median of the last 16 intervals,
  `wotmWebDisplayPhase`); each capture then slews the vblank grid by at most 0.5 ms (once per capture: every other vblank at 30 Hz)
  so that the latest of the recent captures (the 10th percentile of the last 32 errors, `framephase::Aim`: frame times jitter) lands
  2 ms before an animation frame (`native/wotm_framephase.hpp`, `EeVBlankClock::fire`). There is no slew while the window's spread
  passes half a display frame (frame times jittering by that much give no phase to aim at), and a hidden tab or a change of display
  period starts the window over. Only 60 and 120 Hz displays are aimed at (not 75, 144 or 165, whose frames never line up with the game's, nor 240, where the margin would be half a frame). The
  slew never adds or drops a vblank, so game time, frame count and lockstep are untouched; only the wall time of the next vblank moves,
  by a little each frame while the grid is being aimed, and on a display a little off 60 Hz (59.94) by a steady trickle, so the game's wall pace follows that display (within the 1% lock tolerance). A capture's step is added to what is still to apply, and each vblank applies up to 1 ms of it. `WOTM_PRESENT_PHASE=0` (also from the address) keeps the grid's phase as it is.
- **High frame rate:** the game logic always runs at 60, online and offline; only the drawing follows the display. Before the game starts
  the page measures the display's refresh rate from 60 animation frames (`web/display.js` `measureRefresh`: the median of 4-frame spans,
  snapped to a common rate within 4%; a hidden tab gives up after 2 s and the game assumes 60) and passes it as `WOTM_DISPLAY_HZ`, which
  stands for the monitor rate natively (`initPresentRate`, `wotm_window.inc`). Above 60 Hz every animation frame draws the blend of the game's
  last two frames (frame interpolation, `docs/passos/NATIVO.md`, "Presentation rate"), one game frame behind; at 60 the scene is redrawn
  once per game frame. The redraw's real cost is in the browser's GPU process, which runs the WebGL calls after this thread has moved on, so the native
  guard (the redraw time against the period) misses it; in the browser blending is judged by the frame interval it reaches
  (`interp::PaceGuard`, `wotm_interp.hpp`): a moving average over 1.4 periods suspends it (the scene goes back to one redraw per game
  frame, presented at the display rate), and it is tried again after 10 s, twice as long after each failed try (up to 160 s), with an
  `[interp]` line in the log each time. The Settings page's Frame rate (`WOTM_HZ`: Display rate or 60) caps the rate the drawing assumes (an unmeasured display counts as 60), so 60 turns
  interpolation off; Vsync has no effect in the browser. Online matches stay in step because nothing the drawing does reaches the game,
  and they never blend (`interp::wanted`): the newest game frame goes to the screen as soon as it is captured, since showing it a frame late
  is input lag.
  The rate is measured once: a window moved to a screen with another rate keeps the first one until the next Play. Measuring the rate
  from frame times follows nfsu2-web (`web/src/app/display.ts`, https://github.com/th0mk/nfsu2-web, MIT License, Copyright (c) th0mk).
- **Graphics:** the native layer's GL calls go to WebGL2 (`native/wotm_glad_web.cpp`); its GLSL 330 shaders become GLSL ES 3.00
  (`native/wotm_glsl.hpp`). Lens flares default off in the browser and can be turned on via `?WOTM_GPUFLARE=1` (runs on the GPU via a blitted depth texture in `native/wotm_flare_gpu.hpp`, never falling back to `glReadPixels`), and particles draw on instanced/batched VBOs (`native/wotm_part_gpu.hpp`, `WOTM_INSTPART=0` switches back to rlgl immediate mode). The canvas fills the page in
  device pixels (CSS size times `devicePixelRatio`, `fitCanvas` in `wotm_window.inc`: raylib sizes it in CSS pixels at start and on each page
  resize, so each present puts it back), so a high-density screen gets its full sharpness, and the game letterboxes its own frame in it.
  The overlays drawn in window pixels (the online ping and "Waiting for" message, the F3 counter, the F1 menu) grow by the pixel ratio.
  The picture options are the native ones (`docs/passos/NATIVO.md`, "PC graphics" and "Widescreen"), set on the Settings page's Display
  tab: resolution (Window size is the canvas in device pixels), render scale, aspect ratio (Hor+: the width grows, the vertical field of
  view stays the game's, so models are never stretched), anti-aliasing, texture filter, frame interpolation, frame rate and Wide HUD
  (`WOTM_HUDWIDE`: the bars at the screen's edges, or off, in the 4:3 middle where the game puts them).
- **Frame rate check:** `node tools/web_fps.mjs <chrome|firefox> <page url> [secs]` opens a direct AI fight in a visible browser and prints
  the presented frames per second, the frame times (median, p95, p99, late frames), the game's redraws and interpolated redraws per second,
  and saves a screenshot.
- **Main thread profile:** `node tools/web_profile.mjs <chrome|brave> <page url> [secs]` opens a direct AI fight, prints the presented frames
  per second, the page's work per present, what the page sees (cores, WebGL renderer, timer resolution) and the functions with the most
  self time in a CPU profile. `WOTM_BRAVE` names Brave's binary, `WOTM_BROWSER_ARGS` adds browser flags (`--disable-gpu`: software WebGL).
- **Address switches** (`web/pageenv.js`, tested in `pageenv.test.mjs`): only `WOTM_MATCH`, `WOTM_AIVSAI`, `PS2X_STATS`, `WOTM_MAPEDIT` (the Settings page's Mods tab, Your creations, has a Map editor row that opens the page with it, on a stock stage), `WOTM_VBLANK_SPIN` (a lone `0`: the vblank clock without its spin, for A/B runs; any other value keeps the spin), `WOTM_PRESENT_PHASE` (a lone `0`: the vblank grid keeps its phase against the display), `WOTM_GPUMESH`, `WOTM_GPUDUST` and `WOTM_GPUSIL` (the vertex math, the composite dust texture and the shadow silhouettes on the GPU: on by default in the page, `DRAWING_DEFAULTS`; `0` turns each off), `WOTM_DUSTCHECK` (with `WOTM_GPUDUST`, each dust texture checked against the CPU raster, `[dustcheck]` lines; `NATIVO.md`), `WOTM_SILCHECK` (with `WOTM_GPUSIL`, each shadow silhouette checked against the CPU raster, `[silcheck]` lines), `WOTM_GPUFLARE` (`1`: turns on GPU depth-texture lens flares in the browser; off by default), `WOTM_INSTPART` (`0`: rlgl immediate-mode particles instead of instanced draws, for A/B runs), `WOTM_ROLLBACK` and `WOTM_ROLLBACK_WINDOW` (the rollback netcode for this player, `docs/ONLINE.md` "Rollback") are read from the page address; the disc, save and renderer
  settings always win.
- **Browser check:** `web/support.js` lets through Chromium-based browsers, Firefox and Safari with JSPI, and iPhones and iPads with JSPI (iOS 27: every browser there is WebKit, so the check reads JSPI, not the browser's name); the rest get a plain message (update Safari or iOS to 27, update Firefox or Chrome, or use one of those) and the play buttons stay disabled. The front panel's `#supported` line names them. Everything but Chromium reads the disc and saves on the main thread (`mainThreadFiles`).
- **Settings page:** the front panel's Settings button swaps the panel for a card of tabs (Online, Game, Display, Mods, Controls;
  `web/settings_ui.js`, the list of options in `web/settings.js`). Every option is a `settings.ini` key of `native/wotm_settings.hpp`, so
  the page and the game's own "Recompiled options" panel edit one file: `settings.ini` at the root of the browser's private file system
  (the game's `/save`), which the game reads at boot. A change is written at once (`updateSetting`: read, change the one line, write; the
  other lines, such as the key bindings, stay) and applies the next time the game starts; the card says so. The options are the ones that
  matter in a browser: picture (resolution, render scale, aspect ratio, anti-aliasing, texture filter, frame interpolation), sound
  (volumes, narrator), fighting (enemy bars, damage numbers, lock-on toggle, modifiers), camera, keyboard and button icons. Options that
  need a window or a monitor (display mode, refresh rate, vsync) are not offered. An online match fixes lock-on toggle (off) and the
  close-up camera (on) and takes the modifiers from the lobby, as `native/wotm_settings.hpp` `kNetKeys` says; the Online tab and each
  option's hint say so. `settings.test.mjs` reads `native/wotm_settings.hpp` and fails when an option's key, default or values drift
  from the game. The Mods tab holds Your creations and the Map editor row. The Controls tab rebinds the keyboard (`web/keybinds.js`,
  `web/settings_ui.js`): each game button shows its keys (up to two, as the game takes), a click waits for a key, a mouse button or
  the wheel (Esc cancels; F1 to F12 stay with the game's runtime) and saves at once as `KB_<BUTTON>=KEY[,KEY]` lines plus `KB_LAYOUT` (the game
  reads the keys only for the layout number it knows, `kKbLayout`), through the same queue as the options. A key another button
  already has swaps (the other button gets the key the slot held); the card says which button got what. Letters show as the keyboard prints them where
  the browser has the Keyboard Map API (`navigator.keyboard.getLayoutMap()`, Chromium browsers only). Presets (WASD, arrow keys move) and Reset
  keys rewrite every row. Buttons the card does not list keep their lines (gamepad buttons are changed in the game's panel). The
  touch controls are listed beside it (`web/controls.js`; `controls.test.mjs` fails when a default key is missing from it, and
  `keybinds.test.mjs` reads `native/wotm_settings.hpp` for the key names and the layout number). `browser_mp_test`'s `single` session
  sets two options through the page and checks the game's log for them (`settings_page`); its `remap` session rebinds keys and holds
  one in a match (`remap_card`, `remap_mouse`, `remap_conflict`, `remap_file`, `remap_game`).
  A tab whose game runs holds a shared Web Lock (`wotlane-game`, taken in `boot.js`, read by `web/gamelock.js`); another tab's Settings
  turns its options off while it is held, because a running game writes `settings.ini` and the saves again from its own memory.
- **Startup movies:** Single player plays the two boot movies (`INTRO_M`, then `INT_MAIN`) in an overlay over the canvas (`web/movies.js`)
  while the game boots behind it, so the movie hides the loading instead of adding to it; the game never sees them, so the wasm and
  determinism are untouched, and an online match boots straight into the fight with none. The Game tab's Startup movies is
  **Skippable** (default: Esc, Space, Enter, a tap on the picture or a new gamepad button press skips the movie being shown, the next one
  starts; the touch controls and voice chat's on-screen buttons are hidden meanwhile, so a phone's tap reaches the movie), **Original** (the movie plays through; keys, taps and pads do nothing) or **Off** (nothing is fetched, not even `movies.json`). The
  choice is the page's own (`localStorage` `wotlane.movies`), not a `settings.ini` key: the game rewrites that file without keys it does not know.
  While the overlay is up its keys never reach the game (capture-phase listeners) and the page's audio contexts are held suspended, so the
  game's title music does not play under the movie (`installAudioHold`), and the game's own gamepad polling (`navigator.getGamepads`) sees no
  pads until the movies end (`holdGamepads`); the page reads them itself to skip. A
  movie that fails, or does not start within 15 s, is passed over. The files are made from the disc and never committed:
  `python3 tools/web_movies.py --iso <game.iso> --out <data>/movies` (FFmpeg needed) writes `intro_m.webm`, `int_main.webm` (VP9 picture, Opus
  audio, constrained quality: CRF 32, at most 500 kbit/s) and `movies.json`, about 6 MB in all against 85 MB of disc movies. FFmpeg reads the
  picture of a `.PSS` but not its audio, so the tool takes the audio apart itself (`docs/FORMATOS.md`). The page fetches `data/movies/` through
  the same data path as the disc (`serve_web.py` serves it from the data folder), and a server without the files plays no movie.
  `movies.test.mjs` and `tools/test_web_movies.py` cover the page and the tool; `browser_mp_test`'s `movies` session plays all three modes.
- **Saves tab:** the Settings card's first tab (`web/saves_ui.js`, logic in `web/saves.js`). The memory-card saves are `save.json` and the
  `mc0/` and `mc1/` card folders at the root of the browser's private file system (`settings.ini`, `mods/` and the rest are not saves). The tab
  lists them (files, size, last saved, and from `save.json` the battle tokens and each adventure slot) and offers:
  - **Back up:** one zip download of exactly those files.
  - **Restore:** reads a zip and checks it before anything is written: file names from an allowlist (`save.json`, plain names under `mc0/` and
    `mc1/`), no path that leaves the folder, at most 40 files and 8 MB unpacked, `save.json` under 1 MB and an object the game reads
    (`options`, `unlocks`, `battleTokens` or `saves` of the right kind). Files outside the saves are left out and named; a zip of the whole
    folder inside one folder works. An inline confirmation shows what the zip holds and what it replaces. The current saves are kept as an
    automatic backup, then replaced (the card folders go too, because the game imports adventures from card files that `save.json`
    lacks); a failed write puts the old saves back.
  - **Delete all saves:** the same confirmation and automatic backup, then `save.json` and both card folders go. One adventure slot can't be
    deleted from the page for the same reason: the game rebuilds the card files from `save.json` and imports a card's slots when the JSON has none.
  - **Automatic backups:** the newest 5 stay in `backups/` of the same file system (`saves-<date>-<time>.zip`), each with a Download.
  Both actions are refused while another tab's game runs (the game lock above). Creations export and import stay in the Mods tab.
  `saves.test.mjs` covers the file logic on a fake file system; `browser_mp_test`'s `saves` session drives the tab in a real browser.
- **Account (optional sign-in):** a section at the end of the Saves tab (`web/account_ui.js`, sync logic in `web/cloud_saves.js`), shown
  only when `/api/config` answers, so a site without the accounts service below shows nothing. Signed out it offers Sign in (the service's
  `/api/signin`, which comes back to the page); signed in it names the account, says that a game's progress goes up when it is quit to the
  menu, and offers Sign out, Delete my account and saves (the tab's confirmation; this browser's saves stay), and Sign out on every device.
  Signing out and deleting drop `wotlane.cloudSaves` (which holds the email) from this browser. Saves sync by themselves
  (`web/auto_sync.js`): at page load (which covers the return from sign-in and the end of a game, which reloads the page), 2 s after a
  restore or delete on the Saves tab, and when the page is hidden or closed (best effort, upload only: a hidden page may be killed
  mid-write, so what would download or ask waits for the page in front). A game tab closed without quitting keeps its progress in this
  browser until a page of the site loads again; a download or a choice a hidden page left waits until it shows again. Signed in, Delete
  all offers "Start fresh on this device" (the account keeps its saves; this browser neither downloads nor uploads until Restore from
  account or Use this device's saves for my account, `fresh` in `wotlane.cloudSaves`; it needs no connection) and "Delete everywhere"
  (`DELETE /api/saves` with the version this browser last synced, then this browser's saves; it needs a connection, and offline the
  choice says so and deletes nothing; another signed-in browser that synced before the deletion asks once, "Clear this device" (focused, its saves
  kept as an automatic backup) or "Keep this device's saves and upload them", and sends nothing up before the answer, from the
  `deleted` version in `/api/me`; a browser whose own saves came after it, or that never synced, uploads as usual; a conflict answered
  after the deletion turns into that question). Restore from account shows while the
  account has saves and brings them in, this browser's kept as an automatic backup. Use this device's saves for my account shows while
  this browser started fresh and, after a confirm, sends this browser's saves up in place of the account's, which are kept here as an
  automatic backup first; sync carries on from there. A service out of reach keeps the section signed in;
  at page load it shows "Checking your account..." until the service answers. A sync that fails waits 30 s before the next
  try, twice as long after each further failure, up to 30 min (the service allows 30 uploads and deletions an hour). A status line under the text says
  "Saves synced 2 min ago", "Syncing..." or the error. No sync starts by itself while a choice waits or a game runs. With no game running in this browser and one
  sync at a time across its tabs (Web Lock `wotlane-saves`, which a game started meanwhile waits for before it reads its saves, `web/boot.js`), it compares this browser's saves (a SHA-256 of every file's name and bytes),
  the account's (version and hash) and what the two last agreed on (`localStorage` `wotlane.cloudSaves`, per email): only this browser
  changed, it uploads (`If-Match` the agreed version); only the account changed, or this browser has no saves, it downloads (checked by
  `readBackup`, this browser's saves kept as an automatic backup first); both changed, or a first sign-in where they differ, or an upload
  that lost to another browser's (412), it asks (a choice applies only to the account's version it showed; a newer one asks again): "Keep this browser's" or "Keep the account's", with the front panel's `#cloudNote` saying
  a choice waits. A browser's saves never give way to no saves. `cloud_saves.test.mjs` runs the sync between fake file systems and the
  real service; `node tools/browser_mp_test/account_saves.mjs [--browser chromium|chrome|firefox]` signs two muted browser profiles in
  with the dev identity (`tools/serve_web.py --api` sends `/api/*` to the service and leaves `/api/signin` out of isolation, as the
  site's Caddy does) and carries saves across by the automatic sync, settles a conflict, signs out everywhere, deletes the account, and
  takes Delete all's two choices and Restore from account;
  `--keep-shots <dir>` keeps screenshots, the Account section at phone and desktop width among them. `auto_sync.test.mjs` covers the
  quiet moment, one sync at a time and the waits after failures.
- **Accounts service (optional sign-in that keeps saves):** `accounts/wotlane_accounts.mjs` (Node 18 or later, no packages) on
  `127.0.0.1:7791`, with Caddy sending `/api/*` to it and leaving the sign-in page out of cross-origin isolation
  (`accounts/deploy/accounts.caddy` gives it its own header block: HSTS, nosniff, and frame protection only where the service sent none;
  `sh accounts/deploy/test_caddy.sh` checks it against the site's header block in a local Caddy). The sign-in page sends its own CSP
  (Google's `gsi` URLs only, `frame-ancestors 'none'`), `X-Frame-Options: DENY`, COOP `same-origin-allow-popups` and
  `Referrer-Policy: strict-origin-when-cross-origin`. Sign-in is Google's (Sign In With Google in
  redirect mode, on the service's own page `/api/signin`; `WOTLANE_GOOGLE_CLIENT_ID` is the OAuth client id, which is public): Google posts
  an ID token to `/api/auth/google`, the service checks it (`accounts/google_token.mjs`: signature by Google's published keys, audience,
  authorized party, issuer, expiry, verified email, the `g_csrf_token` double submit, and the nonce: `/api/signin` sets a fresh one in
  `__Host-wl_nonce` (`HttpOnly; Secure; SameSite=None`, since Google's POST is cross-site) and passes it to Google as `data-nonce`; it is
  used once) and sets the session cookie `__Host-wl_account` (`HttpOnly; Secure; SameSite=Lax; Path=/`; a sibling subdomain can set
  neither cookie, and of a name sent twice the first counts). A session lasts 30 days, is renewed (cookie included) when used a day after
  its last renewal, and ends 90 days after its sign-in whatever happens; an account keeps at most 10 (a sign-in ends the oldest, and the
  session the browser sent). Each account has a random `gen` that its sessions carry: deleting the account, or signing out everywhere,
  ends every session for good, also when the same Google account signs up again. Routes: `GET /api/config` (the client id; 404 when
  sign-in is off), `GET /api/me` (email, the saves' version, size, hash and upload time, and `deleted`: the version the saves were deleted at while none came since), `GET /api/saves` (the zip, `ETag` its version),
  `PUT /api/saves` (a zip of at most 512 KB with `X-Saves-Hash` and `If-Match: "<version>"` or `If-None-Match: *`; 412 with the server's
  version when another upload came first), `DELETE /api/saves` (`If-Match: "<version>"`: the newest and previous zips go and `saves.json`
  becomes `{version, deleted: true}`, so versions keep counting and a browser that saw an older one gets 412), `POST /api/auth/logout`, `POST /api/auth/logout-everywhere` (every session of the account; the
  saves stay), `DELETE /api/me` (delete my data: account, saves and every session).
  Every request that changes something sends `X-Wotlane: 1`. Limits: 10 sign-ins a minute per address, 20 new accounts a day per address,
  30 uploads and deletions of the saves an hour per account (an IPv6 /64 counts as one address; each limit remembers at most 20000 keys), one upload body per account
  and 16 in all read at once (429, 503 with `Retry-After`), 30 s for a whole request (408), 2 GB of saves in all (then 507; the total is
  counted from disk once and kept up to date). Storage (`accounts/store.mjs`): one folder per account named by a hash
  of Google's `sub` (`account.json` with the email, `gen` and the account's session files; `saves-<version>.zip` for the newest and previous versions, written before `saves.json`
  names the newest, so a crash never leaves half a version), sessions as files named by a hash of the token; nothing on disk holds the `sub` or a token. `--dev-identity` adds `POST /api/auth/dev` (any email signs in, no Google) for local
  tests: it starts only on a loopback address with a local `--origin`, and refuses any request that came through Caddy. VM install:
  `accounts/deploy/install_vm.sh <client id>` (Debian's `nodejs`, the unit `wotlane-accounts.service`, a nightly backup timer running
  `accounts/deploy/backup.sh`, which keeps 13 days of archives, so a deleted account leaves the backups within 14, at most 3 GiB of them in all, and skips a night that could leave the disk under 2 GiB free); the Google Cloud steps are in `docs/investigacoes/2026-12-06/login-save/README.md`. Tests: `node --test accounts/*.test.mjs` (`deploy.test.mjs` covers
  the backup script and `install_vm.sh`'s client id check).

## Online
The front panel (`web/front.js`, `web/lobby.js`) speaks the lobby protocol over a WebSocket at `/lobby` (one line per text frame):
Host creates a lobby and shows its code, Join takes one, the owner sets stage, wins and modifiers and starts. A `MATCH` line becomes the
game's environment with the same mapping as `tools/net_lobby.py` `match_env`, with `WOTM_NET` the WebSocket at `/match`, and the
simulation id from `version.json` (`sim`) in `WOTM_BUILDID`.

**Invite link:** in a lobby, Copy invite link puts `<page>/?join=CODE` on the clipboard (a page that may not use the clipboard shows the link selected instead). A page opened with `?join=CODE` (`web/pageenv.js` `inviteCode`: only a valid 4-character lobby code counts, and it never reaches the game's environment) fills the code in and removes it from the address; a browser that remembers a name joins at once, any other asks for a name first. The site has no password prompt (https://playwotm.com), so the link opens the page directly.

**Open lobbies:** on the Host/Join choice the panel keeps one connection that asks `LIST` every 5 s (not while the tab is hidden, and not once the player is in a lobby or has pressed Single player) and lists each lobby as "<owner>: n/8 (<names>), waiting | in a match | full[, needs a password]" with a Join button (`lobbyRow` in `web/lobby.js`). Join is off for a lobby that is in a match, full or locked (the page can't send a password). The server's `LOBBY` line carries no map, so the list doesn't show one. A server that is out of reach hides the list.

**Keyboard and mouse in the game:** a browser takes Esc to leave fullscreen and the pointer lock, and a page cannot prevent it, so the pause (which has the options) opens on Tab and Enter (`kDefaultKb`, `docs/passos/RUNTIME.md`) and Esc only closes it. While the game runs `web/gameinput.js` stops the browser moving focus on Tab (Ctrl, Alt and Cmd with Tab are left to the browser and the system). On a computer the mouse cursor over the game hides after 2 s without movement and shows on the next move; a touch screen is left alone. A settings file from an earlier key layout (3 or 4) keeps the keys the player changed; a button still on its old default takes the current one, unless a key the player gave to another button has it, and then keeps the old keys nobody else holds (`migrateKb`, `KB_LAYOUT` 5).

**Pings:** while a lobby waits, the server pings each member's `/lobby` WebSocket every second and sends the lobby a `PINGS <code> <name:ms,...>` line with the round trips (`-` for a native member on TCP, which the server can't measure). Each member row shows the ping as a chip: green under 80 ms, yellow under 150, red from 150 (`web/lobby_status.js`). A member with a red ping gets a warning under the list ("so everyone's input will feel laggy"). `PINGS` is an extra line: a client that doesn't know it skips it, so the protocol number stays 5.

**Device health:** a second chip says how the member's browser ran its last online match, so a device that can't keep up shows before the match starts. `web/rate.js` (`RateMemory`, fed every diag window) keeps the median of the last minute of the device's own frames a second (`ownRate`: frames over the time not spent waiting for the network), its ms of work per frame and the match's Hz in localStorage (`wotlane.deviceHealth`), once a match has run 20 s past its loading seconds; a window in which the game ran no frames (loading a drop-in state, stopped) is no reading, and a rate of 0 is never shown as too slow. On joining a lobby the page sends `HEALTH <own fps> <work ms> <hz>` (numbers in range, else an ERROR), with ` sw` at the end when its browser draws WebGL in software (`gl_sw`), or `HEALTH sw` alone before it has run a match; once a second the server sends the lobby `HEALTH <code> <name:fps:work_ms:hz[:sw],...>` for the members that sent one (`-` for numbers not measured yet). A member drawing in software is red for everyone with "software graphics (hardware acceleration off)" and a warning, whatever the numbers say. The page judges the numbers against the match's rate (`deviceLevel`): green from 92% of it, red under 75%, and work per frame over 72% of the frame time is yellow, over 95% red (a 30 Hz phone is judged against 30). A red device gets a warning for everyone, which in the world (each member on its own delay from the server's clock) says the fight lags for that member only and that closing other apps and tabs or (for the player who sees the Bots toggle) picking Bots: off helps; a member who has never played online shows "device not measured yet". The numbers come from the member's own page, so they are a hint, not a check. `HEALTH` is an extra line for older clients to skip; a server from before `sw` refuses those forms with an ERROR that the page ignores.

**Brave and software drawing:** Brave is supported: with the graphics card it draws the game like Chrome (same frame rate and main-thread profile, Shields at their defaults, microsecond timers), and the page treats it like any other browser. A browser drawing WebGL in software (graphics acceleration off, or the GPU blocked) blocks its main thread in GL calls, and an online match slows to it for everyone. Whether the caveat probe catches Windows' WARP renderer in Chrome, Edge and Brave, Linux's llvmpipe or Safari is untested. Brave masks the renderer string (the diag's `gpu=Brave`), so the diag's `gl_sw` asks for a context that fails on a major performance caveat instead. `web/device_notice.js` puts a note on that player's own front panel (`#deviceNote`): "This browser is drawing the game without your graphics card ..." with how to turn acceleration on (Brave and Chrome: Settings, System, "Use graphics acceleration when available"; Edge: the same under System and performance; Firefox: Settings, General, Performance, "Use hardware acceleration when available"; then restart the browser); the lobby shows it to the others through `HEALTH ... sw` (device health above).

**Firefox tip:** a Firefox player's front panel (`#firefoxTip`, `web/firefox_tip.js`) suggests setting `javascript.options.wasm_lazy_tiering` to false in about:config and restarting Firefox, so the game's code is fully optimized as it loads instead of in the background (a slower first load); it says when that helps (the 14% it quotes is an 8-monster fight's work per frame; in 1 vs 1 and 4-monster fights the two settings measure alike), it says the setting applies to every website and how to undo it, and on Android that about:config is generally only in Firefox Beta or Nightly. "Got it" hides it for good in that browser (`localStorage`); it is never shown during a match.

**Owner controls:** while the lobby waits, the owner has Make owner and Remove on every other member's row (each asks "Sure?" once). `OWNER <name>` makes that member the owner: the server answers everyone with `MEMBERS`, and the page of the old owner drops the stage, wins and Start controls. `KICK <name>` removes a member: the server sends them `KICKED <code> <seconds>`, takes them out of the lobby (the others get `MEMBERS`) and keeps their connection open, so they land on the Host/Join choice with the reason; a `JOIN` of that lobby under the same name is refused ("you were removed from this lobby; try again in N s") for `ServerConfig::kickBanMs` (60 s); the ban is the lobby's and goes when it closes. The ban is by name and by address: the server keeps the removed member's address in memory only (never logged or sent) and refuses a join from it under any name. The address is the TCP peer's, except when that peer is this machine (the Caddy in front of the server): then it is the client address Caddy passes on, Cloudflare's `CF-Connecting-IP`, else the first `X-Forwarded-For` hop (what Caddy sets for a client that reaches it without Cloudflare); a `CF-Connecting-IP` that is present but not an address gives no address (the `X-Forwarded-For` beside it would be Cloudflare's own edge); with neither header the ban is by name alone. Addresses are compared as lower case text, so IPv6 spellings and IPv4-mapped forms count as different addresses. Members behind one shared address (a household) are banned together for the minute. The server cannot tell whether a request came through Cloudflare, and Caddy passes `CF-Connecting-IP` on unchanged, so a client that reaches Caddy without Cloudflare (the origin address with the site's Host header) can put any address in it: it can dodge its own ban, or, from inside a lobby it gets kicked from, ban an address it knows for a minute in that lobby. Closing that is a Caddy change (accept the header only from Cloudflare's ranges), not a server one. Both commands are owner only and refused once the match has started. `KICK`, `OWNER`, `HEALTH` and `KICKED` are extra lines, so the protocol number stays 5.

**Quick rematch (server):** a client that says `HELLO <protocol> <build> rejoin=1` gets `TOKEN <32 hex>` after it joins or creates a lobby. If its lobby connection drops (a page reloads after a match), it becomes a ghost for `ServerConfig::lingerMs` (120 s): its place, name, monster and token are kept, it is left out of `MEMBERS`, its name stays taken and its seat stays held (a `JOIN` counts members and ghosts against the lobby's size). An owner's ghost keeps the lobby's ownership (`MEMBERS` names no owner meanwhile); when it expires the lobby passes to the first member, as when an owner leaves. `REJOIN <code> <token>` brings the member back with the same name and monster and a new token (a token works once), after the same checks as a `JOIN` (the owner's removals, a match on, a full lobby counting members only, another build, the monster's costumes); it is refused for the lobby the connection is already in, and when the place's old connection is still open (a phone that switched networks) that connection gives the place up first. `KICK` removes a ghost too, with the same ban. `LEAVE` gives the token up. A lobby left with only ghosts takes no `JOIN` ("its players are coming back"), isn't listed, and stays open until they expire; at most `ServerConfig::maxLingering` (4) lobbies do at once, and past that a lobby whose last member drops or leaves closes as before. Clients without `rejoin=1` (the native launcher) behave as before. `TOKEN` and `REJOIN` are extra lines, so the protocol number stays 5.

**Chat:** a text box in the lobby sends `CHAT <text>` (up to 200 bytes of printable text; the server drops control characters and trims the ends, and allows 5 lines per 10 s per member, then answers "chatting too fast"). The server sends `CHAT <code> <name> <text>` to everyone in the lobby, the sender too, and only while the lobby waits (`ERROR chat is only open before the match` after the start). The page shows the last 50 lines as plain text (`textContent`) and clears them when it joins a lobby. `CHAT` is an extra line for older clients to skip, so the protocol number stays 5.

**Diagnostics:** the page reports how an online match runs to the server (`web/diag.js`, written up in `docs/ONLINE.md`,
"Diagnostics"). It sends `DIAG` lines over the lobby connection, which stays open during the match: one on joining a lobby, one every 5
s of the match and a last one when it ends (`wotmDiagFinish`, called by `wotmQuit` and Leave the match in `boot.js` before the page
reloads, with a 300 ms wait for the socket to empty; `pagehide` also sends it). The reload itself (`web/reload.js`) happens when the saves and
that report are done or the report has had 2 s (the saves get 10 s), and the deadline is checked from MessageChannel tasks, never a timer, so a
page whose timers are starved still returns to the front panel. `DiagReporter` samples every 500 ms (the ping, for its
jitter) and builds each report from the difference of two samples. Its sources only read: the game loop's presented-frame counter
(`globalThis.wotmFrames`), the match counters the game publishes (`wotmWebNetStats` in `native/wotm_web.h`, set every game frame in
`netPace`, read through the exported `wotm_web_net_stat(i)`: frame, waits, wait ms, delay, ping, the game thread's idle ms), the input
latency window (`latencySource`: `wotm_web_latency_take` then `wotm_web_latency(i)`, once per report; the page feeds the probe each
keydown time in `boot.js` and each pad button press in `touch.js` through `wotm_web_input_at`, which only stores a time), `FrameWatch`
(animation frame intervals), `LongTaskWatch` (a `PerformanceObserver` for `longtask`; Firefox has none, so those fields are left out),
and `installAudioWatch`, which reports what the audio worklet counted on the audio thread (`Module.wotmAudio`: buffers, underruns, the most frames
queued); in a browser that falls back to raylib's ScriptProcessorNode it adds an `audioprocess` listener to each one the game's audio makes
(a callback later than 1.5 buffers counts as a dropped buffer). A page whose game made neither reports no `au_` fields). Nothing here writes to the game, so determinism is untouched; the wasm change adds counters and an export, and changes
the build ids like any change under `native/` outside the drawing-only files. `LobbyClient.diag()` sends a line and stops sending
once the server answers `ERROR unknown command: DIAG`; `sendDiag()` resolves once a `LIST` sent after the line is answered, which is how the page knows the server
read it.

**Send report** (`web/report_ui.js`): the card the front panel's Send report button (shown after a match; the page keeps the last report in
`sessionStorage` under `wotlane.lastdiag`) and Settings, Online tab, open. It sends the last match's numbers, this device and a note of up
to 200 characters (`why=report`). From a lobby the player is still in it uses that connection; otherwise a short-lived one (`deliverReport`,
which gives up after 6 s) whose report the server files as a claim. The card says what is sent: the name, browser and device type, the
match numbers and the note, and no chat, files or address.

A refusal from the server (name taken, no such lobby, lobby full, lobby in a match, build differs) stays on the message line, as a plain sentence (`web/messages.js` maps every ERROR the lobby sends; a test reads them from `wotm_net_server.cpp`, and an unknown text is shown as it is). The live server runs with `--lobbies 4`: a fifth lobby creator reads "All 4 lobbies are busy. Try again soon." Leave sends `LEAVE` and returns to Host/Join without a reload (`LobbyClient.leave()`). The page's own
`LobbyClient.close()` silences `onClose`, which only reports a connection that dropped. The panel is a flex column that scrolls
(`#front` has `overflow-y: auto`, its card `margin: auto`), so a card taller than the window (8 members, a zoomed page) keeps Start
reachable. After a match (or Leave the match, which reloads the page) the page goes back to its lobby by itself (quick rematch,
`web/rematch.js`): every lobby connection says `rejoin=1`, the page keeps the `TOKEN`, the lobby code and this player's name and monster pick in the tab's `sessionStorage`
(so two tabs keep their own places; a duplicated tab copies them and takes the original's), and on load it sends `REJOIN` with them, once and only within the server's 120 s, counted
like the server's from the moment the page went away (`pagehide`). It waits for the members list to know whether it owns the lobby
again, then shows the lobby with the owner's Start button reading Rematch and the owner's controls showing the lobby's stage, wins
and modifiers. Leave, a removal by the owner and an invite link drop the token. When the rejoin is refused (the lobby is gone, the place
expired, a match is on), the panel shows the server's reason and the Host/Join choice. Without a token the panel asks the server for its
lobbies (`LIST`, over a short-lived `LobbyClient`) and offers the last lobby's code only while that lobby is listed. A lobby still in a
match is named as such; one that is gone gets no note and no prefilled code.

`wotm_server --ws-port <port> [--ws-bind <address>]` (default bind `127.0.0.1`, behind a web server that terminates HTTPS) takes these
connections: `/lobby` behaves as a TCP lobby connection, `/match` carries binary frames of one channel byte and the same datagram as
ENet, and the server measures browser round trips with WebSocket pings. Browser, Mac and Windows players can share a match. A WebSocket
is reliable and ordered, so the server sends a browser each input once (an ENet player gets what it lacks again every 16 ms): a browser
whose network stops is sent only pings, not a growing pile of repeats. A browser that comes back sends everything it queued at once; the
server reads a connection 64 KB at a time, so any burst is fine (only a lobby line over 64 KB closes the connection).
Each player has their own input delay, re-picked by the server every 500 ms from the round trips (`adviseDelay` in
`native/net/wotm_net_proto.hpp`, `docs/ONLINE.md`): half their round trip plus half the slowest other player's, at the level each round
trip stays at or under 4/5 of the last 8 s (`RttWindow` riseLevel: up to 3 high samples of 16 are left out, so a short spike costs a
wait instead of raising everyone's delay; the delay falls only for fallLevel, which leaves out one), plus 3 ms. With everyone at a
steady 20, 60 and 120 ms that is 2, 4 and 8 frames in a 1 vs 1 (60 Hz) and 1, 2 and 4 frames with 3 to 8 players (30 Hz); jitter adds
to it. A match starts at the largest player's delay, and at least 2.
A Mac or Windows build that plays the site must be built from `wip/browser`: its simulation id (a hash of `native/` less the
drawing-only files, `tools/build_id.py`) differs from `wotlane/mac`'s, and the server refuses a different build.

During a match:
- a hidden tab sends `Away` (and its return); the others' "Waiting for" message adds "(their game tab is in the background)";
- after 60 s waiting for a player the page offers Keep waiting (asks again 60 s later) or Leave the match (`web/stall.js`);
- a match that stops (refused, desync, connection lost) shows the reason with a way back to the front panel, the lobby code filled in.

- **Safari and iOS:** Safari 27 and iOS 27 have JSPI, so the same wasm runs there, on the main-thread disc and save path Firefox uses. Older Safari and iOS get a message asking to update. WebGL2 there names its renderer "Apple GPU" and gives the performance-caveat context, so the GPU drawing defaults stay on. `tools/browser_mp_test/webkit_check.mjs` checks a dist in Playwright's WebKit (a Mac view and an iPhone view, each in a persistent profile: Playwright's throwaway contexts refuse OPFS): an AI fight, GPU drawing, saves, touch controls and console errors (all but `/api/me`'s 401 when signed out, and on a local dist the deploy's manifest, the accounts service and a lobby on the page's own port, which `serve_web.py` lacks); `--world` also joins a local `wotm_server --world` alone and waits for the fight's first frame, and `--url` runs the same checks read-only on the live site. It is the release check for Safari and iOS until a real device is at hand: `--world` on the dist, then `--url https://playwotm.com/`; with a big-map mod, `node tools/browser_mp_test/bigmap_phones.mjs --mods <folder>` on a `--big` dist (phones refused a big map, or on the stream with `WOTM_BIGMAP_PHONE=1`; `docs/ONLINE.md` "Playing a big map (browser, 128 MB)"). Headless WebKit has no sound device, so sound stays on the device checklist. `tools/safari_run.py` runs the real Safari on a Mac without WebDriver (`open -a Safari` and a
collector script that posts the game's log back; a visible window, so only while nobody is at the Mac, and `--front`: a window behind
others gets no animation frames and the game presents nothing). In Safari 27.2 on an M1 Max a 1v1 AI fight runs at 60 frames a
second with the synctest's present frame at about 5 ms, as in Chrome. What only a real device shows (memory limits on an iPhone, touch feel, sound after the first tap, the ring/silent switch, frame rate) goes through the tester checklist in `docs/SAFARI_IOS_TEST.md`.
- **Firefox:** the game takes more CPU per frame than in Chrome (it keeps 60 frames per second). The save folder in memory is also synced
  when the tab is hidden and on `pagehide`, and the game's own quit waits for the writes; a tab closed right after a save can lose it.
- **Movies:** the game side skips every movie (no FFmpeg in the browser build, `PS2X_SKIP_MOVIES`); the page plays the two boot movies itself (Startup movies). The endings, the act intros, the credits and the menu's big-screen loop are skipped.
- **Loading counter:** two game tabs of the same site on one computer count each other's chunks.


## Phones, touch and gamepads
The game reads pads through raylib's web platform: `navigator.getGamepads()` in the standard layout, four slots, player n is the n-th
connected pad. Everything that feeds it lives in the page (`web/pads.js`, `web/touch.js`), so none of it changes the wasm or the build ids.

- **Pad hub (`web/pads.js`):** `installPads` replaces `navigator.getGamepads` with the hub's answer: four slots, each a pad in the standard
  layout. A real pad keeps its slot while it stays; a fifth pad is ignored. The browser's own `gamepadconnected` and `gamepaddisconnected`
  events (whose indexes are not the slots) are swallowed by a capture listener and replaced by the hub's, with the slot as the index. The hub
  also announces every pad again each second, so a game that starts listening after a pad was plugged in still hears of it. A standard-mapped pad
  passes through. Any other pad is mapped by its shape (`fallbackLayout`): buttons 0 to 5 as the face buttons and shoulders, then
  triggers, select, start and sticks; a hat on axis 9 or a hat pair on axes 6 and 7 as the d-pad; with 8 axes the triggers on axes 2 and 5
  at rest -1. Those layouts are guesses checked only with synthetic pads (`pads.test.mjs`).
- **Toast:** a connected or removed real pad shows "Controller connected: <name> (player N)" over the page, front panel included; the
  vendor and product text of the browser's name is cut (`padLabel`).
- **Several pads:** up to four pads are four slots; the game's own multiplayer screens give them to players.
- **Touch controls (`web/touch.js`):** shown while the game runs (the front panel is hidden) on a device whose primary pointer is coarse, and on
  any other device from its first touch. They feed a virtual pad named "Touch screen controls (PlayStation buttons)" that takes slot 0 while it is shown, so the
  game sees one more gamepad; the name gives the menus PlayStation button icons (the game picks the icon style by the pad's name,
  `styleOfPad` in `native/runtime/wotm_prompts.inc`), and toasts show it without the brackets. Layout (`LAYOUT`, positions in thumb units): a floating left stick anywhere on the left 46% of the screen
  (below the top row), a look zone on the right (a drag is the right stick, which turns the camera), the four face buttons as a diamond at the
  bottom right (1.35 thumb units, grab 1.15), drawn as SVG line icons so every symbol has the same weight whatever fonts the phone has, two chord buttons (SP1 is triangle and circle, SP2 is cross and square, the
  game's specials) and one for lock-on (L1 and R1), L2 and L1 at the top left and R1 and R2 (block) at the top right, Select, a gear and Start
  at the top middle. A thumb unit is 11% of the screen height times the size setting (`unitFor`), at least 38 px (`UNIT_MIN`) and at most
  what the layout has room for (the height over 6.5, the width over 13.2), and every control is at least 44 px each way (`TOUCH_MIN`,
  `rectOf`), so on a small phone the size setting only grows them as far as they fit. The voice chat buttons (TALK, MIC, VOICE; placed by
  `voiceButtonRects`) are at least 44 px wide and 32 px tall, 26 px in the one row at the top edge they fall back to on a cramped screen.
  Several fingers work at once; a press stays down at least 80 ms, so a tap shorter than the game's pad reads is still
  read. A quick tap (under 220 ms, under 12 px) on either zone is also a mouse click on the game: menu lines are picked by pointer, and in a
  fight a click is the light attack. The stick moves the menu selection, Cross chooses and Triangle goes back, as on a pad.
  Vibration (`navigator.vibrate`) answers a press and the game's own rumble. The gear opens size (0.7 to 1.2), opacity, vibration, Left handed
  and Move buttons, kept in `localStorage` (`wotlane.touch`). Left handed mirrors every control to the other side (the middle ones swap
  places) and swaps the stick and look zones; the layout is `layoutFor`, the zones `zonesFor`. Move buttons turns the controls into
  things to drag (a dashed outline, nothing is pressed): a drop puts the button's centre at the finger, whole on screen (a place that no longer fits a smaller screen or a larger size is pulled back in), saved as `place` (units
  from its anchor); Reset positions clears them, and so does switching hands. The gear itself does not move. `browser_touch_test`'s
  `touch_layout` scenario drives it.
- **Steps aside:** a key press, a mouse press or a real pad hides the controls and removes the virtual pad (a real pad would otherwise be player
  2); a touch brings them back unless a real pad is connected. While they are shown the page refuses the game's pointer lock (the mouse
  camera) and leaves any lock, which would zero every touch's coordinates.
- **Fullscreen and landscape:** the first tap on a button on a touch device asks for fullscreen on the whole page and a landscape orientation
  lock (the browser may refuse either); the gear panel has a Fullscreen button. Safari on an iPhone has no fullscreen for a page
  (`document.fullscreenEnabled` is not set), so there the button shows a tip instead (`fullscreenTip`): Share, Add to Home Screen, and open
  the game from its icon (the site's manifest opens it full screen). Opened that way, no tip is shown. In portrait the controls are replaced by "Turn your phone
  sideways to play". The screen is kept awake while the controls are up (Wake Lock, where the browser has it).
- **Phones:** the same game runs in Chrome on Android; there is no phone-specific build. Frame size is the game's 720 lines; the in-game
  VIDEO options (resolution, render scale) are the lever on a slow phone. Online, a phone's lobby `HELLO` carries `hz=30` and its matches
  run in the game's 30 Hz mode (`docs/ONLINE.md`, "30 Hz with a phone or a slow computer"): at 60 Hz a phone that computes fewer game frames plays
  everyone's match in slow motion, with broken sound. The server also recognizes a phone by its lobby WebSocket's User-Agent, so a stale
  page or a pad as the input still gets 30 Hz. In a match a phone, or a computer measured too slow for its matches (`web/rate.js`),
  also draws at 60 (no in-between frames) and at 75% render scale
  (`web/settings.js` `lightMatchDrawing`), leaving its fast cores to the game; a player who set Frame rate or Render scale keeps theirs.
  iPhones and iPads with iOS 27 run the same page; an iPhone counts as a phone here (its user agent says Mobile).
- **Tests:** `node --test web/` (`pads.test.mjs`: layouts, slots, hot-plug, events; `touch.test.mjs`: every PS2 button reachable, nothing
  overlapping or off screen on five phone-sized screens at three control sizes, settings); `node tools/browser_touch_test/run.mjs`
  (`tools/browser_touch_test/README.md`): a phone-sized Chromium with multi-touch through the DevTools protocol and a mocked Gamepad API
  against the real game, including a fight against the AI.

## Startup time
Measured from the page's navigation to the game log's `[boot] ... ready:` line, in a new browser profile (cold: nothing cached) and
again in the same profile (warm), to the title (the front panel's Single player) and to a direct fight
(`?WOTM_MATCH=3,1,1&WOTM_AIVSAI=1`), on the real network and throttled (Chrome's DevTools network emulation), counting the bytes of
each kind of request (page, mods, wasm, disc). The `[boot] disc: LSN ...` lines give each disc read's time. A load's 512 KB reads are about 19 ms apart: the stage unzip runs in
host code (`native/wotm_zip.hpp`), so the game does not decompress between reads, in the browser and natively alike.
A direct fight on stage 9 reads 22.0 MiB from 40 disc chunks before its first frame; about 7.6 MiB of what those chunks bring over the
line are sectors it never reads, which is what disc chunks smaller than 1 MiB would save.

The page's first WebGL context is part of the start: `front.js` calls `readSoftwareGl` (`web/diag.js`) as it loads, which creates one or
two WebGL2 contexts on the page's thread. On a software rasterizer (headless Chromium, SwiftShader) the first context of a new browser
session blocks that thread about 3.3 s, so the wasm is asked for only after it; on a graphics card (Chromium on Metal) it takes 6 to 17 ms
and the wasm is asked for at about 0.26 s. Firefox shows no block. `readSoftwareGl` runs first so that `pageenv.js` and `boot.js` have
its answer before the game starts.

A return visit reads its disc from the disc cache, the game workers' synchronous reads included (through the helper worker). A direct
fight on stage 11 at 10 Mbit/s downloads about 27 MiB before the stage is on screen; a second visit in the same profile reads 62 MiB from
the disc cache (`disc_hit_mb`) and 1 MiB past it (`disc_net_mb`), whether or not the browser restarted between the visits. A build
whose workers skip the helper shows about 36 MiB of `disc_net_mb` beside 27 MiB of hits on the same visit, with under 1 MiB on the line:
the browser's HTTP cache answers those reads, so `disc_net_mb` counts reads the disc cache did not serve, not downloads. A refusal to
store (`disc_refused_mb`, with `disc_free_mb`) is what makes a later visit download again.

## The loading screen and the look of the front page
While the disc streams in, `#loading` (over the canvas, under the boot movie and the streaming note) shows a card: the headline, a
native `<progress>` (indeterminate until the first network chunk), the bytes (`9 of 27 MB`), the time left, the first-visit sentence and a tip.
`LoadingProgress` (`web/loading.js`) holds the numbers: `view(now)` is what the screen draws, `text(now)` the same as one line, and
`secondsLeft()` is what remains of the expected download at the rate of the last 5 s (null under a second of samples, when the expected
size is in, and from the cache, where it says "Later visits load faster: this is already on your device"). `web/loading_screen.js` draws
a view into the card and picks the tip; `loadingTips` builds the control tips from `web/controls.js` so the keys cannot drift from the table.

The art is one inline SVG sprite at the top of `web/index.html` (`#skyline`: a city and a monster's silhouette, drawn for this page),
used by the loading screen, the front card's banner and the front page's backdrop. No picture file or game asset is involved.

Motion is opt-in: the card's rise and the front card's fade run only under `prefers-reduced-motion: no-preference`, and play once. Nothing
rotates by itself (the tip changes when the player presses Another tip), and the only looping animation is the progress bar's
indeterminate state, slowed to 10 s under reduced motion. `tools/page_check.mjs` checks the screen's parts, contrast, the 44 px button,
that no touch button covers it and the reduced-motion switch in Chrome, Brave and Firefox; `tools/page_shots.mjs` takes the screenshots.

## The match result card
A **Save result card** button (`#resultSave`, bottom middle of the stage) shows while a match has a result worth keeping: two or more
fighters in a play session and a round won. It makes a 1200x630 PNG of the winner, how the fighters stand (monster names and rounds won,
the wins target, rounds played) over the game's current frame, and hands it to the share sheet where the browser shares files, else downloads it.
The card holds no player name, address or IP: the file is named `war-of-the-monsters-result.png`, and the page's code for it makes no network
call and writes nothing to the game.

The score is read from the game's own state by `native/wotm_matchresult.hpp` (rounds won per fighter, `Shell::m_killTarget`,
`Shell::m_roundsPlayed`, the monster type) and published, from `Scene::takeSnapshot`, as cells the page reads with `Module._wotm_web_result(i)`
(the header lists them). It only reads guest RAM. It is in `PRESENTATION` of `tools/build_id.py`, so the simulation id does not change, and builds
from before it existed still share lobbies. The game keeps no damage, KO or best-combo counter, so the card has none; every number on it is
simulation state, so every client of one match reads the same score once both have reached the same frame. `web/match_result.js` has the reading, the layout data and the drawing,
`web/result_card_ui.js` the button, the frame copy (a blank WebGL buffer gives a card without a picture) and the share or download.
The fighters are the human players (`m_numMonsters`); CPU opponents are not listed, and a match with one human has no card. The game records
rounds won for players 1 and 2 only, so players 3 and 4 show 0.

## The global world on the page
**Join global world (beta)** (`#joinWorld`, below Single player) joins the server's world lobby (`WRLD`, `docs/ONLINE.md` "The
global world"). It is a beta: it shows only with `?world=1` in the address (kept in this browser; `?world=0` hides it again, `worldEnabled`
in `web/world.js`), and then only once the open-lobby list (the front panel's watcher, every 5 s) shows `WRLD`, so a server without
`--world` has no dead button. The line under it (`#worldStatus`, `web/world.js` `worldSummary`) says empty, n waiting, n fighting or full;
the button stays pressable while a fight is on, because the server's refusal (`world-busy`, `world-full`, `web/messages.js`) is the
explanation the player reads. The world is left out of the open-lobbies list.

After the join the card shows the world's city in place of a lobby code, the members, Leave and the countdown line from the server's `WORLD`
lines (`worldStatusLine`); there are no owner controls, settings, invite or chat. The monster picker greys out the species other members
play (`takenSpecies`), since the world takes each once. The match starts through the same `MATCH` line as any lobby.

**Kills and deaths** (`#kd`, top middle of the stage, `web/kd_overlay.js`) shows only in a world match: `K 3  D 1` in large type for this
player, a press opens the standings (everyone, best first, you highlighted). The page reads cells of `Module._wotm_web_result` and writes
nothing. Cells 21 (the number of fighters the game counts K/D for, up to 16, 0 when it does not), 22 to 37 (deaths per fighter) and 38 to 53 (kills per fighter) are the
fight book's counters (`docs/passos/NATIVO.md`, "The global world's rules"), published once a fight runs with the `kills` modifier; without it the counter shows rounds won (the game keeps those for players 1 and 2 only) and no deaths.

**Next city.** The card's countdown names the city of the coming fight. In the last part of a fight (`vote=1` on the `WORLD` line) the vote panel
(`#vote`, `showVote` in `web/front.js`, drawn by `web/vote_panel.js`) lists the other cities with their votes (`voteView`, `voteLine` in `web/world.js`),
the player's own pick marked. It sits at the right edge, vertically centred, clear of the middle third of the view (a column that scrolls
when the window is too short). While the touch controls show it is a three column grid with a short line and no key labels, placed from the
controls' drawn rectangles (any size, left handed, moved by hand), the counter, the TALK and MIC spots and the stick's zone (`votePlace`): it
never goes on the stick's side, since the stick starts wherever the thumb lands. The first free place, top down, in the face buttons' third;
else the same with 32 px buttons; else one slim row (22 px buttons, scrolling sideways when narrow) in the top quarter, which may cross the
middle. The touch settings panel, while open, is drawn over it. `node tools/page_check.mjs` checks all this on desktop and on phones 360 to
430 px tall held sideways, at size 1.2, left handed and with buttons moved. A press sends `VOTE` (`LobbyClient.vote`) and the keyboard goes back to the game. The game holds the mouse in a
fight, so each button also shows the key that votes for it (`voteKeys`: X, V, B, N, M, then Y, U, I, O, P, H, J, K, L, skipping any key the
player's buttons take in `settings.ini`, the defaults until that file is read and if it can't be, and voice chat's talk key, V unless the player picked another; C walks and the digits are the debug menu) and the line says Esc frees the mouse for
a click. A vote key is taken on `window` in the capture phase before the game's GLFW handler (`installVoteKeys`, like `movies.js`), so the game
never sees it as input, and a key typed into a text field (the name box, a chat line) stays that field's; a gamepad has no vote button. When the fight ends the server's
`WORLD ... rotating` line, or the match connection's refusal (`world-rotating next=<city>`, read by `boot.js` through `wotmRotationNext` in `web/log_status.js`, which also shows "Fight over: moving to <city>" in the status line and the stall panel instead of the raw refusal), makes the page keep its name and monster for a minute (`storeWorldRejoin`) and reload, once (`wotmWorldRotated`); the reloaded page joins the
world again by itself (`rejoinWorld`, a few tries while the world empties). `node tools/browser_mp_test/world_rotation.mjs --site <built web_dist>
--data <folder>` plays it with two headless muted pages: a vote, a rotation to the voted city, then a rotation with no vote.

**Who holds the match back** (`#hold`, bottom middle of the stage, `web/hold_note.js`) shows in any online match while the server's `HOLD`
line names a member (wire level 3, `docs/ONLINE.md` "Who holds the match back"): two lines, who and whether it looks like their device or
their connection. It takes no press on any device, hides when the lobby connection closes and writes nothing to
the game. `node tools/browser_mp_test/slow_note.mjs` checks a fair match, a slow device and a spiking connection.

`node tools/browser_mp_test/world_panel.mjs` checks the world's panel and counter on a local server in headless, muted pages without the game.

**Watching from the page** (`docs/ONLINE.md` "Watching a fight"). **Watch the world's fight** (`#watchWorld`, under the world button) shows
whenever the world is listed and the server's `WELCOME` says wire level 5 or more (`WIRE_WATCH`, `LobbyClient.serverWire`; an older server
has no button). The line under the buttons counts the watchers (`watching=` on the `LOBBY` line). A press sends `WATCH WRLD <name>`
(`LobbyClient.watchWorld`): the card shows the countdown with "You are watching" and a **Play instead** button (out of the world and back
in as a player with the picked monster); with a fight on, the `MATCH` line comes at once. The watchers of a lobby are listed under its
members (`#watchers`, from `MEMBERS watching=`). The match starts through `matchEnv` with `WOTM_NETWATCH=1` (and `WOTM_NETJOIN=1` for a
fight in progress); the game draws the "Watching <name>" line and takes the seat keys itself, the page's kills and deaths counter follows
the seat the watcher started on, and the vote panel stays hidden (watchers don't vote). The `watch-*` refusals have their sentences in
`web/messages.js`. A watcher moved by the rotation comes back as a watcher (`storeWorldRejoin` keeps `watch`).
`node tools/browser_mp_test/watch.mjs --site <built web_dist> --data <folder>` plays it with headless, muted pages (the bundled Chromium
and Firefox).

## The public site
The live site is https://playwotm.com/ (Cloudflare in front of Caddy on the GCP VM; the lobby and match WebSockets may use a direct hostname that skips Cloudflare, `docs/passos/DIRECT_WEBSOCKET.md`; the old https://35-185-58-174.sslip.io/ redirects to it with a 301).
Everything that serves and deploys it lives in the private coord repo (`scripts/deploy_web.sh`, `web/Caddyfile`, notes in its README).
The page carries the not-affiliated disclaimer and the rights-holder address (`legal@playwotm.com`) in its footer, a description,
OpenGraph and Twitter tags and JSON-LD (`web/index.html`, tested by `web/legal.test.mjs`). `robots.txt`, `sitemap.xml`, `llms.txt`,
`manifest.webmanifest`, the icons and `og.png` are added to the dist by the coord deploy, not by `tools/build_web.sh`.

A dist built with `--big` (big-map stages, `docs/ONLINE.md` "Big maps") has a second game in `big/` (`big/wotm.js`, `big/wotm.wasm`,
about 44 MB, 4.2 MB brotli) and `"big": {"wasm": <SHA-256>, "ram": 128}` in `version.json`. For the deploy:
- `big/` is part of the dist: it goes up with the rest under `b/<page id>/`, and the page id already covers it (`tools/page_id.sh`
  hashes every file). A dist without `big/` must not carry the `"big"` key: its pages would claim 128 MB and then refuse every
  big-map match.
- The stale-wasm guard (coord `check_dist_wasm.sh`) compares `wotm.wasm` with the live one when the build id changes. It must compare
  `big/wotm.wasm` the same way, and check that `big/wotm.wasm` hashes to `version.json`'s `big.wasm`. The page caches each wasm in the
  Cache API under that hash (`web/wasm_cache.js gameFiles`, `loadWasm`), so a mismatch would be served from a stale copy or refused.
- Turning big maps on also needs the server's `--bigmap-stages` (`tools/bigmap_stages.py` on the same mods), and its copy must be the
  128 MB build (`runtime/build_server`).

## Tests
- `node --test web/` (the page scripts, with a fake WebSocket and an in-memory file system);
- `sh tools/test_web.sh` (the native tests built with Emscripten and run under node, the browser-only sources with `-Werror`, then the
  page scripts);
- `python3 tools/test_serve_web.py`, `python3 tools/test_web_mods.py`, `python3 tools/test_web_boot_chunks.py`, `python3 tools/test_web_match_chunks.py` and `python3 tools/test_web_movies.py`;
- the WebSocket listener and transport: `sh tools/test_net.sh` (`ws_*` tests).
- online play in real browsers, 1 to 8 players against a local server or the live site: `node tools/browser_mp_test/run.mjs`
  (`tools/browser_mp_test/README.md`; its log readers: `node --test tools/browser_mp_test/test/`).
- `node tools/browser_input_test/run.mjs --browser all`: a real Chromium and Firefox on the page with no game: Tab does not move focus once the game
  runs, and the cursor over the game hides after 2 s idle and shows on a move.
- `node tools/page_check.mjs --browser chrome|brave|chromium|firefox|webkit` (the shared setup is `tools/page_env.mjs`): the front panel's accessibility and layout in a real, muted browser against a
  local `wotm_server` (no game is loaded): every rule checkbox has its own label, the first Tab stop is in the panel and the canvas is not a tab
  stop, an Enter that confirms an IME conversion does not send chat; computed text contrast of at least 4.5:1; control sizes of 44px on a
  touch phone and 24px with a mouse on the home, lobby and settings views (the Controls tab must not overflow the screen); the status bar at
  full opacity, readable and sized on desktop and touch; the touch layout panel fits a short phone and keeps its own button sizes; nothing on the panel moves after first paint, and a press shows
  at once. `--site <folder>` checks a copy of an older `web/`. Needs
  `sh tools/test_net.sh notest` first and Playwright.
- `node tools/page_shots.mjs --out <folder> --browser firefox|chrome|brave|webkit [--site <web folder>] [--label <name>]`: the same set of
  screenshots of any copy of `web/` (home, lobby with two players, settings, controls, the touch layout panel; phone and desktop), for before
  and after comparisons.
- `node tools/browser_diag_test/run.mjs`: a real Chromium against a local `wotm_server --diag-dir` (no game is loaded): the join,
  periodic and last reports and a Send report from the front page reach the server's files, with no chat text and no user agent string in
  them. Needs `sh tools/test_net.sh notest` first and Playwright (see `tools/browser_mp_test/README.md`).
- `node tools/browser_lobby_test/run.mjs --browser all`: three players in a real Chromium, a real Firefox and the installed Brave
  (skipped where it is not installed) against a local `wotm_server` (no game is loaded): the ping and device health chips, a fourth player
  drawing in software (their notice, the others' red chip and warning), Remove with its ban, and Make owner. Needs `sh tools/test_net.sh notest`
  first and Playwright.
