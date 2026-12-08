# Safari and iPhone: JSPI is enough, Asyncify measured and parked

Limitation 4.1 (no Safari, no iPhone) asked whether to ship an Asyncify build for Safari or wait. This spike built the Asyncify variant,
compared it with the JSPI build in Chrome, Firefox and WebKit, and checked what Safari 27 brings. The spike branch is
`sightama/wotlane-safari-spike` (tools, a CMake switch, the progress notes); nothing from it needs merging.

## Answer

**Wait, do not ship an Asyncify build.** Safari 27.0 ships JSPI, and iOS 27 runs on the same iPhones as iOS 26 (iPhone 11 and later), so the
stock JSPI wasm is the Safari and iPhone build. That is what PR #306 merged (Safari 27 and iOS 27 pass `web/support.js`, an iPhone tester
checklist, `tools/safari_run.py`). Asyncify works, but it would only serve Safari 26 and older and iOS 26 and older, and it costs more than
it looks:

- A second 42 MB wasm to build, cache, version and deploy next to the first (brotli 3.84 MB either way).
- A fix for the main-thread ELF read, which Asyncify cannot unwind (see "How the Asyncify build was made").
- Either a patched `wotm.js` or a change in `native/wotm_webdisc.cpp`, which `tools/build_id.py` counts as simulation code (it is not in
  `PRESENTATION`), so it would fork the simulation id for every build unless that file is added to the list first.
- The CMake switch itself changes `tools/runtime_patch/`, which the simulation id hashes too.

The measurements below say the performance and determinism worry is not the reason to say no: the Asyncify build is as fast and gives the
same state hashes. The reason is that nobody on a supported Apple device needs it.

## What Safari 27 and iOS 27 give (sources)

- JSPI: "Safari 27.0 adds support for WebAssembly JavaScript Promise Integration (JSPI)"
  ([WebKit features for Safari 27.0](https://webkit.org/blog/18325/webkit-features-for-safari-27-0/), 2026-09-17). The MDN compatibility data
  change cites the Safari 27 release notes (WebAssembly, new features) and the WebKit commit that enabled it by default on 2026-02-12, and
  mirrors Safari on iOS to 27 ([mdn/browser-compat-data#30552](https://github.com/mdn/browser-compat-data/pull/30552)). The iOS entry is
  inferred by that PR, not tested on a phone there.
- Shared memory and threads: Safari 15.2 added COOP and COEP, so a page that sends both can use `SharedArrayBuffer` and Wasm threads, on
  macOS and on iOS and iPadOS 15.2
  ([New WebKit features in Safari 15.2](https://webkit.org/blog/12140/new-webkit-features-in-safari-15-2/)). The site already sends both.
- iOS 27 devices: the same list as iOS 26, iPhone 11 and later; no iPhone was dropped (MacRumors, 2026-09-09, as found by search, not opened
  here). Earlier leaks that said four models would go were wrong.
- Headless Playwright WebKit 27.2 on this Mac reports `WebAssembly.Suspending`, `WebAssembly.promising`, shared memory up to 2 GiB and
  cross-origin isolation with the site's headers. The stock JSPI build boots and runs a fight in it.
- A real Safari 27.2 (M1 Max) runs a 1v1 AI fight at 60 frames a second with the synctest's present frame at about 5 ms, as in Chrome
  (`docs/passos/WEB.md`, measured for PR #306). This spike could not drive real Safari: `safaridriver --enable` needs an administrator
  password, and `safaridriver` has no headless mode.

## How the Asyncify build was made

`-sASYNCIFY` instead of `-sJSPI`, same sources, same page. The game's frame loop waits on `requestAnimationFrame` in `wotmWebPresent`
(`EM_ASYNC_JS`), so Asyncify has to unwind the main thread's stack from `main` through `PS2Runtime::run()`.

- `-sASYNCIFY_IGNORE_INDIRECT` keeps the instrumentation to three functions: `main`, `PS2Runtime::run()` and
  `RangeFile::read` (`-sASYNCIFY_ADVISE` lists them). The raw wasm is 41,842,367 bytes against 41,845,355 for JSPI; brotli (q11) 3,844,513
  against 3,844,824 bytes.
- Without that flag, adding `fread` to `ASYNCIFY_ADD` instruments 210 functions, among them game thread hot paths (`wotm_sync::frame`,
  `sceCdRead`). Not usable.
- Where Asyncify breaks: in Firefox and WebKit the main thread reads the disc through `RangeFile::read` (`mainThreadFiles`). Measured in
  WebKit: exactly four main-thread range reads in a boot to a fight, all of `SCUS_971.97` (the ELF, 7.4 MB, read by `PS2Runtime::loadELF`
  through `std::ifstream`). That read passes through indirect calls (libc++ streambuf, `FILE::read`, the WASMFS virtual `read`), which
  Asyncify with indirect calls ignored cannot unwind: the page died at boot with "Unreachable code should not be executed". A whitelist
  of the names I could find (`ASYNCIFY_ONLY`) did not fix it, and each guess is a 10 to 15 minute link.
- What works: the main thread's range read becomes a synchronous XHR in the Asyncify build (`tools/web_dist_variant.sh --sync-main-reads`
  patches `wotm.js`). A window's synchronous XHR cannot set `responseType`, so the bytes come as text
  (`overrideMimeType('text/plain; charset=x-user-defined')`). The ELF read blocks the loading page for a moment and nothing in the game
  loop. The proper version is the same switch in `wotm_webdisc.cpp` (see the answer for what that costs).
- `-fwasm-exceptions` with `-sASYNCIFY` links with a warning ("parts of the program that mix ASYNCIFY and exceptions will not compile");
  `main` has a try block around the whole game and unwinding through it worked in Chrome, Firefox and WebKit.
- Build time: the JSPI build from scratch took 94 s here. The Asyncify relink of the same objects took 3 min 33 s of CPU (7 min 30 s on
  the clock while waiting for a slot on a busy Mac); the JSPI relink was not timed separately.

## Measurements

Headless, muted, `tools/async_ab_run.sh` (A, B, A, B, two minutes each, `WOTM_SYNCTEST=1`, fixed step, seed 7, AI vs AI direct fight).
"ms per frame" is the synctest's present frame: the game thread's cost of one live frame. The Mac was shared with other workers' jobs (load
average 8 to 140 during the runs), so only the pairs are comparable, not the absolute figures.

| browser | match | JSPI ms per frame | Asyncify ms per frame | synctest mismatches |
|---|---|---|---|---|
| Chrome | 1v1 | 4.69, 4.54 | 4.49, 4.74 | 0 |
| Chrome | 8 monsters | 8.72, 9.00, 9.10, 8.71 | 8.61, 8.74, 9.00, 8.88 | 0 |
| Firefox | 1v1 | 7.69, 7.18 | 7.47, 7.39 | 0 |
| Playwright WebKit 27.2 | 1v1 | 4.99, 5.00 | 5.20, 5.01 | 0 |

The 8 monster WebKit and Firefox pieces were not run.

State hashes (`WOTM_STATEHASH`, every frame, 1,800 frames, seed 7, AI vs AI): JSPI and Asyncify are identical frame by frame in Chrome (1v1
and 8 monsters) and Firefox (1v1). So an Asyncify client and a JSPI client would stay in lockstep. WebKit's hash could not be read: its OPFS
does not work in headless Playwright ("reading the saved files failed: UnknownError"), so `/save` stays in memory and the hash file never
reaches OPFS; the synctest (0 mismatches over 22 reports per run) is the only determinism check there. The simulation id was not compared
between builds: the simulation id hashes `tools/runtime_patch/`, which the CMake switch changes, so a build from this branch has a new id
(`wl-210252947bb3bb37`) against the JSPI baseline's (`wl-78abd33bd6c34263`); two variants linked from one commit share an id because it hashes
inputs only (not checked by a second link).

## Memory on phones

The build asks for 512 MB at start (`-sINITIAL_MEMORY=512MB`, growth up to 2 GB, 8 pool threads). Linking the same objects with
`-sINITIAL_MEMORY=256MB` (an Asyncify link, but the setting does not depend on it) and playing a plain fight (no synctest, 1,800 frames
of AI vs AI) in Chrome:

| initial memory | match | wasm memory at the end | state hashes against the 512 MB JSPI build | ms per frame (1v1 synctest) |
|---|---|---|---|---|
| 512 MB (JSPI) | 1v1 and 8 monsters | 512 MB (never grew) | reference | 4.54 to 4.69 |
| 256 MB | 1v1 | 442.5 MB | identical, 1,800 frames | 4.65 |
| 256 MB | 8 monsters | 442.5 MB | identical, 1,800 frames | not run |

So the game's real use in a fight is about 440 MB (the memory grew from 256 MB to 442.5 MB in both matches; that is the size of the
memory at the end, not the bytes in use), and starting at 256 MB changes nothing in the simulation. What a phone gains is the up-front reservation (256 MB instead of
512 MB), not a lower peak: the guest RAM is 64 MiB and the 8 MB stacks of up to 9 threads, the stage, textures and sound sit on top of it.
Whether an iPhone that fails to reserve 512 MB would start with 256 MB, and whether shared memory growth on iOS works under pressure, needs
a device; the desktop WebKit 27.2 reserves shared memories of 256 MB to 2 GiB without trouble (a 4 GiB request fails). A 128 MB link was
attempted and did not build here (a stale generated VU0 file from another branch's build in the same runtime folder); it was not retried
because the peak does not depend on the starting size.

## Not verified

- A real iPhone or iPad: memory kills, OPFS saves in Safari (headless WebKit could not use OPFS), touch, sound after the first tap, heat.
  `docs/SAFARI_IOS_TEST.md` is the checklist for that.
- The Safari 27.0 feature post also lists "not providing sub-millisecond timestamp precision in cross-origin isolated contexts"; the present
  phase aims at 0.5 ms and the latency probes use microsecond timers (`docs/passos/WEB.md`, Brave). I did not test what Safari gives.
- Older WebKit bug reports (221530, 256023, 255103, 269777, 300782) describe iOS killing tabs that ask for large or shared WebAssembly
  memory with no fixed limit. I read their titles in a search, not the bugs, so treat them as pointers.

## Reproduce

On the spike branch, with a built `web_dist` and the ISO linked in `runtime/web_data`:

```
sh tools/async_ab_run.sh cost chrome 3,1,1 <jspi dist> <asyncify dist> 2 2   # alternate A and B, two rounds of two minutes
sh tools/async_ab_run.sh hash chrome 3,1,1 <jspi dist> <asyncify dist> - 1800   # state hashes of both, compared
sh tools/web_dist_variant.sh --sync-main-reads <jspi dist> <new dist> <folder with the Asyncify wotm.js and wotm.wasm>
cmake -DWOTM_WEB_ASYNC=ASYNCIFY "-DWOTM_ASYNCIFY_OPTIONS=-sASYNCIFY_IGNORE_INDIRECT;-sASYNCIFY_ADVISE" runtime/build_web
```

Browsers: `--browser chrome|chromium|firefox|webkit`, all headless and muted. The files are `tools/browser_mp_test/async_ab.mjs`,
`async_ab_compare.mjs`, `tools/async_ab_run.sh`, `tools/web_dist_variant.sh` and the `WOTM_WEB_ASYNC` switch in
`tools/runtime_patch/wotm-runtime.patch`, all on the spike branch only.
