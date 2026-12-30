// ABOUTME: Sets up the Emscripten module for the browser version: the ELF and disc paths inside the streamed /disc, the runtime's
// ABOUTME: environment, the page log and status line, and the focus the keyboard needs. Loaded before wotm.js.
'use strict';

(function () {
  const t0 = performance.now();
  const logEl = document.getElementById('log');
  const statusEl = document.getElementById('status');
  const canvas = document.getElementById('canvas');
  wotmGuardPointerLock(canvas);
  const lines = [];
  window.wotmLog = lines;
  window.wotmOut = (text) => out(text);   // a timestamped line in the log, for the page's modules (front.js)

  let bootStatus = null;

  function tabStorage() {
    try { return sessionStorage; } catch { return null; }
  }

  function out(text) {
    const line = ((performance.now() - t0) / 1000).toFixed(2) + 's ' + text;
    lines.push(line);
    logEl.textContent += line + '\n';
    // a disc read that failed for good, or a match refused for a setup that differs (log_status.js)
    const status = window.wotmLogStatus(text);
    const next = bootStatus ? bootStatus.onLog(text, status) : status;
    if (next)
      statusEl.textContent = next;
  }

  document.getElementById('logToggle').addEventListener('click', () => logEl.classList.toggle('open'));
  // the canvas and its bar go fullscreen together (Esc leaves); the canvas keeps the game's shape
  document.getElementById('fullscreen').addEventListener('click', () => {
    document.getElementById('stage').requestFullscreen?.().catch(() => {});
    canvas.focus();
  });
  canvas.addEventListener('click', () => canvas.focus());

  // the runtime's environment: the disc comes from /disc and saves go to /save (wotm_webfs.cpp); movies are skipped (no FFmpeg in
  // the browser). Browser lens flares default off in native/wotm_fx.hpp and opt in via ?WOTM_GPUFLARE=1 (pageenv.js)
  const env = {
    PS2X_CD_IMAGE: '/disc/game.iso',
    PS2X_SKIP_MOVIES: '1',
    PS2X_SKIP_CMOVIE: '1',
    PS2X_SCENE: '1',   // the native renderer draws the game (as runtime/run_live.sh sets it)
    WOTM_SAVEDIR: '/save',
  };
  const params = new URLSearchParams(location.search);
  const fixed = { ...env };   // pageEnv() keeps these over anything from the address or an online match

  // the loading screen over the game while the disc streams in (data_retry.js reports each chunk from the worker that fetches it)
  function showLoading(expectedBytes, initial) {
    const loadingEl = document.getElementById('loading');
    const progress = new LoadingProgress(expectedBytes, { initial });
    const screen = wotmLoadingScreen(loadingEl);
    const channel = new BroadcastChannel('wotlane-disc');
    channel.onmessage = (e) => {
      if (typeof e.data === 'number') progress.add(e.data, performance.now());
      else if (e.data?.hit) progress.addCacheHit(e.data.hit, performance.now());
    };
    screen.render(progress.view(performance.now()));
    loadingEl.hidden = false;
    let finished = false;
    const finish = () => {
      if (finished) return;
      finished = true;
      progress.finish();
      const hadFocus = loadingEl.contains(document.activeElement);
      loadingEl.hidden = true;
      if (hadFocus) canvas.focus();   // the Another tip button went away: the keyboard goes back to the game
      clearInterval(timer);
      showStreaming(channel);
    };
    const timer = setInterval(() => {
      const view = progress.view(performance.now());
      if (view) return void screen.render(view);
      finish();
    }, 250);
    return finish;
  }

  // after boot, a stage or monster not cached yet makes the game wait on its download, on a black screen (issue #112): a small note
  // says data is loading while a burst of network chunks goes on (cache hits don't count: nobody waits for them)
  function showStreaming(channel) {
    const noteEl = document.getElementById('streaming');
    const activity = new StreamActivity();
    channel.onmessage = (e) => { if (typeof e.data === 'number') activity.add(e.data, performance.now()); };
    setInterval(() => {
      const text = activity.text(performance.now());
      noteEl.hidden = !text;
      if (text) noteEl.textContent = text;
    }, 250);
  }

  // the game quit from its own menu (wotm_webfs.cpp wotmWebQuit): back to the front panel
  // after the save folder's last changes reach the browser's storage (a save folder in memory: wotm_websave.cpp)
  window.wotmQuit = () => {
    syncSaves();
    // the report gets 2 s (it waits on timers); the saves get 10 s, since a reload with a write pending loses it
    window.wotmReloadWhenDone(Promise.all([globalThis.wotmSaveQueue, window.wotmWithin(finishDiag(), 2000)]), { ms: 10000 });
  };

  // an online match's last diagnostics report goes out before the page reloads (web/front.js sets wotmDiagFinish for a match)
  function finishDiag() {
    try { return Promise.resolve(window.wotmDiagFinish?.()); } catch { return Promise.resolve(); }
  }

  // writes what changed in a save folder kept in memory to the browser's storage now (a no-op on the OPFS backend)
  function syncSaves() {
    try { window.Module?._wotm_web_save_sync?.(); } catch (e) { out('[web] saving failed: ' + e.message); }
  }

  // the game hears when the tab is hidden: an online match keeps running and tells the others why it may lag (wotm_webfs.cpp)
  function tellHidden() {
    window.Module._wotm_web_set_hidden?.(document.hidden ? 1 : 0);
    if (document.hidden) syncSaves();   // a hidden tab gets no animation frames, which is where the game's saves are synced
  }

  // the result card (web/result_card_ui.js): the Save button shows while the match has a result; the score is what the game publishes
  // (native/wotm_matchresult.hpp), read and never written. The card is drawn here from it and the game's current frame
  function watchResultCard() {
    const ui = window.wotmResultUi;
    const button = document.getElementById('resultSave');
    const cell = (i) => window.Module?._wotm_web_result?.(i);
    const makeCanvas = () => document.createElement('canvas');
    const download = (blob, name) => {
      const a = Object.assign(document.createElement('a'), { href: URL.createObjectURL(blob), download: name });
      a.click();
      setTimeout(() => URL.revokeObjectURL(a.href), 10000);
    };
    ui.watchResult({ button, cell, setTimer: setInterval, clearTimer: clearInterval });
    button.addEventListener('click', async () => {
      button.disabled = true;
      try {
        const outcome = await ui.saveCard({
          cell, makeCanvas, draw: window.wotmResult.drawCard,
          capture: () => ui.captureFrame(canvas, { raf: requestAnimationFrame, makeCanvas }),
          deliver: (blob) => ui.deliverPng(blob, { nav: navigator, makeFile: (data, name) => new File([data], name, { type: 'image/png' }), download }),
        });
        if (outcome === 'none') out('[web] result card: nothing to save (no result, or the image could not be made)');
      } catch (e) {
        out('[web] result card failed: ' + e.message);
      } finally {
        button.disabled = false;
        canvas.focus();
      }
    });
  }

  // the global world's kills and deaths counter (web/kd_overlay.js): "K 3  D 1" over the game, the standings behind a tap. It reads the
  // cells the game publishes and writes nothing, so every client shows what the game state says
  function watchKills(names, you) {
    window.wotmKd.mountKd({
      doc: document, names, you,
      cell: (i) => window.Module?._wotm_web_result?.(i),
      setTimer: setInterval, clearTimer: clearInterval,
      focus: () => canvas.focus(),
    });
  }

  // after a long wait for another player, the page offers to keep waiting or leave the match (back to the front panel)
  function watchStalls() {
    const prompt = new StallPrompt(60000);
    const el = document.getElementById('stall');
    const waitMs = () => window.Module._wotm_web_net_stall_ms?.() ?? 0;
    document.getElementById('keepWaiting').addEventListener('click', () => {
      prompt.keepWaiting(waitMs());
      el.hidden = true;
      canvas.focus();
    });
    document.getElementById('leaveMatch').addEventListener('click', () => window.wotmReloadWhenDone(finishDiag()));
    setInterval(() => {
      const wait = waitMs();
      const show = prompt.show(wait);
      if (show && el.hidden) {
        const text = window.Module.UTF8ToString(window.Module._wotm_web_net_stall_text());
        const stopped = prompt.stopped(wait);   // refused, desync or connection lost: only the way back is left
        const moving = window.wotmRotationNext(text);   // a world fight that the rotation ended: the page moves on by itself (front.js)
        if (moving) window.wotmWorldRotated?.(moving, window.wotmRotationJoiner?.(text) ?? null);
        // front.js: a page left on an older build of the same simulation (its mods refused) moves to the site's newer one, if any
        if (!moving && stopped) window.wotmWorldNewerPage?.(text);
        const behind = !moving && stopped ? window.wotmWorldFellBehind?.(text) ?? null : null;   // front.js: a world fight rejoins by itself
        document.getElementById('stallText').textContent = moving ? window.wotmLogStatus(text) : behind ?? (stopped ? `The match stopped: ${text}.` : text + '.');
        document.getElementById('stallNote').hidden = stopped;
        document.getElementById('keepWaiting').hidden = stopped;
        document.getElementById('leaveMatch').textContent = stopped ? 'Back to the front page' : 'Leave the match';
      }
      el.hidden = !show;
    }, 500);
  }

  // the display's refresh rate, measured while the front panel is idle and cached in sessionStorage: above 60 Hz single player draws
  // in-between frames (WOTM_DISPLAY_HZ, native/runtime/wotm_window.inc). A hidden tab gets no animation frames, so after 2 s the rate is
  // unknown and the game draws at 60. Online matches disable frame interpolation, so they cancel and skip this measurement rather than
  // letting a busy boot poison the tab's cached refresh rate.
  let skipRefresh = false;
  const cachedHz = window.wotmReadCachedRefresh?.(tabStorage()) || 0;
  const displayRate = cachedHz
    ? (env.WOTM_DISPLAY_HZ = String(cachedHz), out(`[web] display ${cachedHz} Hz (cached)`), Promise.resolve())
    : Promise.race([
        wotmMeasureRefresh(60, { cancelled: () => skipRefresh }),
        new Promise((resolve) => setTimeout(() => resolve({ hz: 0, raw: 0 }), 2000)),
      ]).then((r) => {
        if (skipRefresh || !r.hz) return;
        env.WOTM_DISPLAY_HZ = String(r.hz);
        window.wotmWriteCachedRefresh?.(tabStorage(), r.hz);
        out(`[web] display ${r.raw.toFixed(1)} Hz, read as ${r.hz}`);
      });

  // also from the page's load: the game's wasm. A copy kept under its content hash (web/wasm_cache.js) is used by the game's own load
  // (wotmStart, below), so a deploy that left the wasm alone downloads nothing; without one the wasm comes down into the browser's
  // HTTP cache, from which wotm.js's own request is served. The game starts once this is done; a failure only means wotm.js
  // downloads it
  // A big-map match (wotmStart) aborts this prefetch and warms the 128 MB build instead (big/, version.json "big"), so a page downloads
  // one wasm for its match; each build's cached copy keeps the other's (wasm_cache.js loadWasm `keep`)
  // Each prefetch resolves its own { response, sha } (wasm_cache.js warmCopy): the game's load takes the one of its build
  let pageVersion = null;
  const noCopy = { response: null, sha: '' };
  const wasmPrefetch = new AbortController();
  const versionRead = fetch('version.json', { cache: 'no-cache' }).then((r) => r.json()).then((v) => (pageVersion = v)).catch(() => null);
  const warmWasm = (dir, sha, keep, signal) => {
    const storage = navigator.storage;
    return window.wotmWasmCache.warmCopy({
      caches: window.caches, fetch: (url, init) => fetch(url, init), dir, sha, subtle: window.crypto?.subtle,
      estimate: storage?.estimate ? () => storage.estimate() : null, keep, signal,
    });
  };
  const wasmWarm = (async () => {
    const v = await versionRead;
    try {
      if (!v) throw new Error('no version.json');
      const warm = await warmWasm('', v.wasm, [v.big?.wasm], wasmPrefetch.signal);
      if (warm.response) out('[web] wasm from the cache');
      return warm;
    } catch (e) {
      if (!wasmPrefetch.signal.aborted) await fetch('wotm.wasm', { signal: wasmPrefetch.signal }).then((r) => r.arrayBuffer()).catch(() => {});
      return noCopy;
    }
  })();

  // from the page's load on, while the player is on the front panel: the disc chunks every boot reads (boot_chunks.json, from
  // tools/web_boot_chunks.py) come down in parallel into the disc cache (disc_cache.js), whose other versions are dropped first.
  // The game starts once this is done; a failure only means the game reads those chunks itself
  const discWarm = (async () => {
    const dc = window.wotmDiscCache;
    if (!dc) return;
    try {
      const files = ['SCUS_971.97', 'game.iso'];
      const heads = await Promise.all(files.map((f) => fetch('/data/' + f, { method: 'HEAD' })));
      if (window.caches) await dc.evictOld(window.caches, Object.fromEntries(files.map((f, i) => [f, heads[i].headers.get('etag')])));
      const list = await (await fetch('boot_chunks.json')).json();
      await Promise.all(files.map((f) => dc.prefetch(fetch, '/data/' + f, list[f] || [])));
    } catch (e) {
      out('[web] disc prefetch skipped: ' + e.message);
    }
  })();
  // the 128 MB build's wasm (big/), warmed once: for a big-map match (wotmStart), or earlier when the front panel's list says the world
  // plays a big-map city (front.js calls wotmWarmBigMap: the server says so only to a page that can play one), after the 64 MB prefetch
  // has settled, so a page that joins it later downloads no wasm then; a match that is no big map stops it (wotmStart)
  const bigWarm = window.wotmWasmCache.onceWarm((signal) => versionRead.then(async (v) => {
    const files = window.wotmWasmCache.gameFiles(v, true);
    if (!files) return noCopy;
    const warm = await warmWasm(files.dir, files.sha, [v.wasm], signal).catch(() => noCopy);
    if (warm.response) out('[web] wasm from the cache (the 128 MB build)');
    else if (warm.sha) out("[web] the 128 MB build's wasm came down");
    return warm;
  }));
  window.wotmWarmBigMap = () => { wasmWarm.finally(bigWarm.warm); };

  // then the rest of the game, in the background (web/game_prefetch.js)
  Promise.all([discWarm, wasmWarm]).then(() => window.wotmGamePrefetch?.start(out));

  // the built-in mods' manifest and, when this browser does not have them yet, their files (null: none served, or unreadable)
  async function modBytes(path) {
    const f = await fetch('mods/' + path.split('/').map(encodeURIComponent).join('/'));
    if (!f.ok) throw new Error(`mods/${path}: HTTP ${f.status}`);
    return new Uint8Array(await f.arrayBuffer());
  }
  const builtinMods = (async () => {
    try {
      const r = await fetch('mods/manifest.json', { cache: 'no-store' });
      if (!r.ok) return null;
      const manifest = await r.json();
      // the textures stay out: an online match takes them after its first frame, a game alone at its start (syncMods)
      const bytes = await wotmDownloadBuiltinMods(await navigator.storage.getDirectory(), manifest, modBytes, { defer: true });
      return { manifest, bytes };
    } catch (e) {
      out('[mods] built-in mods not downloaded ahead: ' + e.message);
      return null;
    }
  })();

  // loads the game once (front.js calls it for single player, or with a lobby's match environment); `build` is version.json's
  // simulation id (sim), which the server compares with the lobby's
  let started = false;
  window.wotmStart = function (matchEnv, build, { otherNames = [], world = false, names = [], you = 0 } = {}) {
    // a big-map stage (MATCH bigmap=1): the page's 128 MB build from big/ when it has one (tools/build_web.sh --big, wasm_cache.js gameFiles)
    const bigMap = matchEnv?.WOTM_BIGMAP === '1';
    if (started) return;
    started = true;
    wotmInstallGameInput({ win: window, canvas, running: () => started });   // Tab is the game's; the idle mouse cursor hides
    wotmInstallMouseHint({ win: window, canvas });   // how the mouse capture works, when it changes (web/mouse_hint.js)
    // held for as long as this tab lives: another tab's Settings and Saves see that a game is running (web/gamelock.js)
    navigator.locks?.request('wotlane-game', { mode: 'shared' }, () => new Promise(() => {}));
    Object.assign(env, pageEnv(params, fixed, matchEnv, build, { softwareGl: window.wotmSoftwareGl }));   // measured by front.js at init
    const isOnline = !!(matchEnv || env.WOTM_NET);
    if (isOnline) skipRefresh = true;
    bootStatus = new BootStatus({ online: isOnline, otherNames });
    statusEl.textContent = bootStatus.text;
    window.Module = {
      canvas,
      arguments: ['/disc/SCUS_971.97'],
      print: out,
      printErr: out,
      setStatus: (text) => {
        const next = bootStatus.setEmscriptenStatus(text);
        if (next) statusEl.textContent = next;
      },
      preRun: [() => Object.assign(window.Module.ENV, env)],
      onAbort: (what) => { statusEl.textContent = bootStatus.onAbort(what); logEl.classList.add('open'); },
      onRuntimeInitialized: () => {
        tellHidden();
        // the game's code is down and running: from here its disc reads are what the background prefetch makes way for
        window.wotmGamePrefetch?.release();
        watchResultCard();
        if (world) watchKills(names, you);
      },
    };
    const finishLoading = showLoading(isOnline ? 57 << 20 : 27 << 20, bootStatus.text);   // a first visit's download to a fight, or to the title
    // a match's stage and monsters: what the lobby has not fetched yet comes down while the game boots (web/match_prefetch.js)
    const match = matchEnv && window.wotmMatchPrefetch?.matchOfEnv(matchEnv.WOTM_MATCH);
    // an online match's bandwidth is the match's: the whole-game prefetch ends here; otherwise it waits while the game's wasm comes down
    if (isOnline) window.wotmGamePrefetch?.stop();
    else {
      window.wotmGamePrefetch?.start(out, { gameStarted: true });   // a touch device that waited for a first game
      window.wotmGamePrefetch?.hold();
    }
    // the load's prefetch is what the load reads: without the stage's music (read once the stage is on screen, beside the page: the
    // range disc, discFiles) and with a 3-fighter fight's sound banks (match_prefetch.js)
    if (match) window.wotmMatchPrefetch.warmer.want(match.stage, match.members, 0, { music: false });
    if (isOnline) {
      // once frame 1 is reached, the fight is on screen: stop match prefetch, clear the loading overlay, and mark Running
      const loaded = setInterval(() => {
        const frame = window.Module?._wotm_web_net_stat?.(0) ?? 0;
        if (!(frame > 0)) return;
        const next = bootStatus.onFrame(frame);
        if (next) statusEl.textContent = next;
        finishLoading();
        if (match) window.wotmMatchPrefetch.warmer.stop();
        clearInterval(loaded);
        deliverTextures();
      }, 200);
    }
    document.addEventListener('visibilitychange', tellHidden);
    // a key going down is the input latency probe's press time (wotm_web_input_at, native/wotm_webfs.cpp; pads report theirs in
    // touch.js); a key held down repeats its keydown, which is no new press
    window.addEventListener('keydown', (e) => {
      if (!e.repeat) window.Module?._wotm_web_input_at?.(performance.timeOrigin + e.timeStamp);
    }, true);
    window.addEventListener('pagehide', syncSaves);
    if (isOnline) watchStalls();
    // the game reads its mods at start, so the repo's built-in mods are in place first
    // an account sync running in this browser (web/account_ui.js holds `wotlane-saves`) finishes before the game reads its saves
    const savesFree = navigator.locks ? navigator.locks.request('wotlane-saves', () => {}) : Promise.resolve();
    // a big-map match: the 64 MB prefetch stops and the 128 MB wasm comes down (or from the cache) instead
    let warmed = wasmWarm;
    if (bigMap) {
      wasmPrefetch.abort();
      wasmWarm.then(window.wotmWasmCache.releaseCopy);   // the 64 MB build's module and copy, which this match does not use
      warmed = bigWarm.warm();
    } else bigWarm.cancel();   // the list's early warm of the 128 MB build, for a match that does not need it (and its module)
    let warm = noCopy;
    const ready = [syncMods(isOnline), savesFree.then(discFiles), discWarm, warmed.then((w) => { warm = w; })];
    if (!isOnline) ready.push(displayRate);
    Promise.all(ready).finally(() => {
      // this build's prefetch has settled: a copy kept under the wasm's hash is what the game compiles (set here, not with the module,
      // which exists before the lookup is done)
      const files = window.wotmWasmCache.gameFiles(pageVersion, bigMap);
      if (!files) {   // never the 64 MB game on a big map: it would refuse the stage anyway, after a long load
        out("[web] big-map stage: this page has no 128 MB build (or could not read its version.json): the game does not start");
        window.Module.onAbort('this stage is a big map, which needs the 128 MB game; reload the page');
        return;
      }
      if (files.dir) out(`[web] big-map stage: the ${pageVersion.big.ram} MB build (${files.dir})`);
      if (warm.response || warm.module) {   // the module compiled while the page downloaded, else the cached copy
        window.Module.instantiateWasm = window.wotmWasmCache.wasmHook({
          response: warm.response, module: warm.module, fetchWasm: () => fetch(files.dir + 'wotm.wasm'), log: (m) => out('[web] ' + m),
          evict: () => window.wotmWasmCache.dropWasm({ caches: window.caches, sha: warm.sha }),
          onAbort: (message) => window.Module.onAbort(message),
        });
      }
      const script = document.createElement('script');
      script.src = files.dir + 'wotm.js';   // the glue finds its wasm and its threads' script beside it
      document.body.appendChild(script);
    });
    canvas.focus();
  };

  // the game reads the disc in ranges itself (native/wotm_webdisc.cpp), its reads beside the page's thread: a stream the sound engine
  // loads never holds the page, which needs each disc file's size first. Where a worker's OPFS calls stall while the main thread waits
  // (support.js mainThreadFiles: not Chromium), it keeps its save folder in memory too (native/wotm_websave.cpp)
  async function discFiles() {
    if (window.wotmMainThreadFiles()) env.WOTM_SAVE_MEMORY = '1';
    try {
      const sizes = await Promise.all(['SCUS_971.97', 'game.iso'].map(async (name) => {
        const r = await fetch('/data/' + name, { method: 'HEAD' });
        if (!r.ok) throw new Error(`/data/${name}: HTTP ${r.status}`);
        let size = window.wotmFileSize(r.headers.get('content-length'), null);
        if (size === null) {   // a server that sends no length on HEAD: one byte's range carries the total
          const p = await fetch('/data/' + name, { headers: { Range: 'bytes=0-0' } });
          size = window.wotmFileSize(null, p.headers.get('content-range'));
        }
        if (size === null) throw new Error(`/data/${name}: no size`);
        return `${name}:${size}`;
      }));
      env.WOTM_DISC_SIZES = sizes.join(',');   // copied into the game's environment when it loads (preRun)
    } catch (e) {
      out('[web] could not read the disc sizes: ' + e.message);
    }
  }

  // mirrors the built-in mods served with the page into the browser's mods folder (web/builtin_mods.js); a failure is logged and
  // the game starts anyway (with whatever mods are there). Their files come down while the visitor is on the front panel
  // (builtinMods, started with the page): at the game's start only the copy is left. An online match (`defer`) starts without the
  // PNG textures, which only change the picture: deliverTextures hands them to the game once the fight is on screen
  let modsManifest = null;
  async function syncMods(defer) {
    try {
      let got = await builtinMods;
      if (!got) {   // the early download failed: the manifest again, and the files as the copy needs them
        const r = await fetch('mods/manifest.json', { cache: 'no-store' });
        if (!r.ok) return;
        got = { manifest: await r.json(), bytes: new Map() };
      }
      modsManifest = got.manifest;
      const copied = await wotmSyncBuiltinMods(await navigator.storage.getDirectory(), got.manifest,
        async (path) => got.bytes.get(path) ?? modBytes(path), { defer });
      if (copied) out(`[mods] built-in mods updated (${copied} files)`);
    } catch (e) {
      out('[mods] built-in mods not updated: ' + e.message);
    }
  }
  // the built-in mods' textures an online match started without, fetched now and written by the game itself (native/wotm_webfs.cpp
  // wotm_web_mod_file_begin): drawn from the next stage on. One that fails is fetched again on the next visit
  async function deliverTextures() {
    const m = window.Module;
    if (!modsManifest || !m?._wotm_web_mod_file_begin) return;
    const give = (path, bytes) => {
      const name = new TextEncoder().encode(path);
      const at = m._wotm_web_mod_file_begin(name.length, bytes.length);
      const heap = new Uint8Array(m.HEAPF32.buffer);   // the exported view of the game's memory, as it is after the buffer grew it
      heap.set(name, at);
      heap.set(bytes, at + name.length);
      return m._wotm_web_mod_file_end() === 1;
    };
    try {
      const took = await wotmDeliverTextures(await navigator.storage.getDirectory(), modsManifest, modBytes, give);
      if (took) out(`[mods] ${took} built-in texture(s) arrived, shown from the next stage`);
    } catch (e) {
      out('[mods] built-in textures not delivered: ' + e.message);
    }
  }
  // a test link with a direct match skips the front panel
  window.wotmDirect = params.has('WOTM_MATCH');
})();
