# Safari and iOS spike: where the work stands

Interim note, paused on request (usage budget). Replaced by README.md when the spike is done.

## Setup in this worktree

- `runtime/` was cloned from `wotlane-browser` (recomp, disc, PS2Recomp reset to the base commit and both patches applied from this branch, discroot, `web_data` links to the ISO). `.wotm_recomp_dir` is not written, the default `<repo>/runtime` is used.
- `runtime/web_dist_jspi/`: the JSPI build of this branch (sim `wl-78abd33bd6c34263`), with the page files from `web/` as of the support.js change.
- `runtime/web_dist_async_ign/`: same page, wasm relinked with `-sASYNCIFY -sASYNCIFY_IGNORE_INDIRECT -sASYNCIFY_ADVISE` (made by `tools/web_dist_variant.sh`).
- `runtime/build_web` is currently configured `WOTM_WEB_ASYNC=ASYNCIFY` with those options. Switch back with `cmake -DWOTM_WEB_ASYNC=JSPI -DWOTM_ASYNCIFY_OPTIONS= runtime/build_web`, then relink with `ninja -C runtime/build_web wotm` under `heavy-run`. Source the emsdk first (`. ~/emsdk/emsdk_env.sh`).
- Logs: `runtime/logs/` (`build_web_jspi.log`, `link_ign.log`, `chrome_async_ign.log`), runs: `runtime/async_ab/`.

## Measured so far

| item | JSPI | Asyncify (indirect calls ignored) |
|---|---|---|
| wasm raw bytes | 41,845,355 | 41,842,367 |
| wasm brotli q11 bytes | 3,844,824 | not measured yet |
| first full build | 94 s | link only: 7 min 30 s wall, 3 min 33 s CPU (waiting for a heavy slot included in the wall figure) |
| Chrome headless, synctest 1 frame back, 1v1, "present frame" avg ms (median of reports) | not measured yet | 4.54 (11 reports, 0 mismatches) |

Instrumented functions with `ASYNCIFY_IGNORE_INDIRECT`: only `main`, `PS2Runtime::run()` (the render loop, which calls `wotmWebPresent`) and `RangeFile::read` (the main-thread disc read). `-fwasm-exceptions` with `-sASYNCIFY` links with a warning ("parts of the program that mix ASYNCIFY and exceptions will not compile"); no function on the three paths needed it.

Open problem on the Asyncify build: `RangeFile::read` is reached through WASMFS virtual calls (indirect), so with indirect calls ignored the main-thread disc read path is not unwindable. Chrome never takes that path (`mainThreadFiles` is false there). Firefox and WebKit do. It needs `ASYNCIFY_ADD` entries for the WASMFS callers (names are not in the final wasm: use a `--profiling-funcs` link to read them) or a different route for those reads.

## Safari findings so far

- Safari 27.0 (WebKit blog, 2026-09-17) adds JSPI; this Mac has Safari 27.2 and Playwright's WebKit 27.2 reports `WebAssembly.Suspending` and `promising`, shared memory up to 2 GiB and cross-origin isolation with the site's headers.
- The stock JSPI build boots and runs an AI vs AI fight in headless Playwright WebKit 27.2 once `web/support.js` lets Safari through (this branch). 2,131 frames presented in 45 s while loading; the game log shows textures loaded and the fight running. Not yet measured: game thread cost in WebKit, state hashes, OPFS saves. One warning in WebKit: reading the saved files failed with an UnknownError (the saves would not be kept).
- iOS 27 supports the same iPhones as iOS 26 (iPhone 11 and later), so an Asyncify build only helps people still on iOS 26 or earlier.
- `safaridriver` has no headless mode and is not enabled on this Mac (`defaults read com.apple.Safari AllowRemoteAutomation` is unset): running real Safari needs a visible window, so the question for Lane stays open. Playwright WebKit is the headless stand-in.

## Next

1. Brotli size of the Asyncify wasm; reconfigure to JSPI/Asyncify as needed.
2. Tuned Asyncify link: `ASYNCIFY_ADD` for the disc read path (profiling-funcs link to find names), then Firefox and WebKit runs of it.
3. `async_ab.mjs --mode cost` for JSPI and Asyncify in Chrome and Firefox, 1v1 (`3,1,1`) and 8 monsters (`3,1,2,4,5,7,8,9,1`), each under `heavy-run --exclusive`, a few minutes per piece.
4. `async_ab.mjs --mode hash` for both builds, compare with `async_ab_compare.mjs` (the same sim id is expected: `native/` is untouched).
5. Initial memory: try `-sINITIAL_MEMORY` 256 MB and 128 MB (the guest RAM is 64 MiB plus hash and rollback state) and check the fight still starts and grows.
6. Real Safari through safaridriver: ask Lane (visible window, needs `safaridriver --enable` with a password).
7. Write README.md with the recommendation, open the docs PR and push the spike branch.
