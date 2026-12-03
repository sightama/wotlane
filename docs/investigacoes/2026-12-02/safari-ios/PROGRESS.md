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

## Second session (paused again at the Claude budget limit)

- Asyncify wasm brotli q11: 3,844,513 bytes (JSPI 3,844,824).
- WebKit 27.2 with a probe in the JSPI build's `wotm.js`: the main thread reads the disc exactly 4 times in a boot to a fight, all of `/data/SCUS_971.97` (the ELF, 7.4 MB, read by `PS2Runtime::loadELF` through `std::ifstream`). Every other disc read is on the game thread. So Asyncify has to unwind only this chain: `main`, `loadELF`, libc++ `basic_istream::read`, `basic_filebuf::xsgetn`, `fread`, `__stdio_read`, the WASMFS read, `RangeFile::read`. The chain has indirect calls (streambuf virtual `xsgetn`, `FILE::read`, WASMFS `DataFile::read`), so each function holding one must be in `ASYNCIFY_ADD` or `ASYNCIFY_ONLY`.
- `-sASYNCIFY_ADD=*fread*,readAtOffset*` with indirect calls ignored: works but instruments 210 functions, among them game thread hot paths (`wotm_sync::frame`, `sceCdRead`, `sceMcRead`). Not acceptable for frame time. Wasm 41,915,488 bytes.
- `-sASYNCIFY_ONLY=main,PS2Runtime::run*,PS2Runtime::loadELF*,*basic_istream*read*,*basic_filebuf*xsgetn*,*basic_filebuf*underflow*,fread,__stdio_read,__wasi_fd_read,__wasi_fd_pread,*RangeFile*read*,wotmWeb*` (wasm 41,849,449 bytes): the linker reports `__wasi_fd_read` and `__wasi_fd_pread` do not exist (inlined or renamed), and in headless WebKit the page dies at boot with `Unreachable code should not be executed` and `call_indirect to a signature that does not match`. So a function on the chain holding the WASMFS virtual call is still missing. This is the open item.
- A discovery link was started to print the real names: `-sASYNCIFY_IGNORE_INDIRECT -sASYNCIFY_ADVISE -sASYNCIFY_ADD=*wasmfs*,*readv*,*syscall*,*fd_read*,*pread*,*stdio_read*,*DataFile*,*OpenFile*,*sgetn*,*istream*read*,fread,*fread*` (the advice prints "X is in the add-list" for every name that matches). It was killed at the pause before it finished, so `runtime/build_web` may hold a half-written link: run `ninja -C runtime/build_web wotm` under `heavy-run` again (it relinks).
- Other options if the names stay elusive: read the ELF through the synchronous XHR path on the main thread in an Asyncify build (`web_range_sync` already exists; needs a change in `native/wotm_webdisc.cpp`, which is not in `PRESENTATION` of `tools/build_id.py` and would fork the simulation id for every build: that file only does page IO and could be added to the list).
- The simulation id includes `tools/runtime_patch/` (`tree_digest`), so this branch's patch change forks the id from the id of `web_dist_jspi` (built before the change). Final A/B has to rebuild both wasm variants from one commit and compare their `version.json` sims.
- The async link options are now placed last on the link line, so `-sINITIAL_MEMORY=...` in `WOTM_ASYNCIFY_OPTIONS` overrides the 512 MB (for the phone memory test; works for the JSPI variant too if the option is made available there).
- Harness smoke: `async_ab.mjs --mode cost` in Chrome with the first Asyncify build (indirect calls ignored): 11 reports, present frame 4.54 ms median, 0 mismatches.

### Third session (paused at the Claude budget limit, resume after 14:00 ET)

- Discovery link result: the WASMFS read path has no function named `*fd_read*`, `*readv*`, `*pread*` in the module (all inlined), and the names matched were `__stdio_read`, `fread`, libc++ `basic_istream::read`, `basic_filebuf::xsgetn`/`underflow`, `basic_streambuf::xsgetn`, plus many `wasmfs::` ones. The whitelist from the second session already had the libc and libc++ ones, and the page still died at boot in WebKit, so guessing the chain by name costs a 15 minute link per try and was dropped.
- New route, no relink: the minimal Asyncify wasm (`runtime/web_dist_async_ign/wotm.wasm`: only `main`, `PS2Runtime::run()`, `RangeFile::read` instrumented) with the main thread's range read patched in `wotm.js` to a synchronous XHR (`tools/web_dist_variant.sh --sync-main-reads`, function in `tools/web_main_range_sync.js`). The ELF is read once at boot (4 range reads), so a synchronous read there costs a short freeze of the loading page and nothing in the game loop. First try used `responseType = 'arraybuffer'`, which WebKit refuses for window sync XHR ("responseType cannot be changed for synchronous HTTP(S) requests made from the window context"); the text-mode reader (`overrideMimeType('text/plain; charset=x-user-defined')`) replaced it.
- `runtime/web_dist_async/` is that variant. The WebKit boot of it was queued and then killed before it ran (another worker's pkill); rerun:
  `heavy-run -- node <scratchpad>/webkit_boot.mjs $PWD/runtime/web_dist_async "WOTM_MATCH=3,1,1&WOTM_AIVSAI=1" 45` (the script is a throwaway; `tools/browser_mp_test/async_ab.mjs --mode cost --browser webkit --site runtime/web_dist_async --label async` does the same with the cost report and is the one to use).
- If the synchronous read works in WebKit and Firefox: A/B runs (item 3 below). If it does not: the source fix is `wotm_webdisc.cpp` using `web_range_sync` on the main thread in an Asyncify build, which needs `native/wotm_webdisc.cpp` added to `PRESENTATION` in `tools/build_id.py` so the simulation id stays the same.

### Fourth session (paused at the Claude budget limit, resume after 19:00 ET)

Variants in `runtime/`: `web_dist_jspi` (stock), `web_dist_async` (Asyncify, indirect calls ignored, main-thread ELF read by synchronous XHR). Same page files, wasm 41,842,367 bytes (JSPI 41,845,355). Measured with `tools/async_ab_run.sh` (headless, interleaved A B A B, 2 rounds of 2 minutes, synctest "present frame" = the game thread's ms per live frame, 1v1 `3,1,1`; the Mac load average was 8 to 23 during the runs, other workers' jobs). Results are in `runtime/async_ab/ab_results.txt` (kept out of the repo).

| browser | JSPI ms per frame (round 1, round 2) | Asyncify ms per frame (round 1, round 2) | synctest mismatches |
|---|---|---|---|
| Chrome (real, headless) | 4.69, 4.54 | 4.49, 4.74 | 0 |
| Playwright WebKit 27.2 (headless) | 4.99, 5.00 | 5.20, 5.01 | 0 |
| Firefox | 7.69, 7.18 | 7.47, 7.39 | 0 |

State hashes (`WOTM_STATEHASH`, 1800 frames, 1v1 AI fight, same seed): JSPI and Asyncify are identical frame by frame in Chrome and in Firefox. In WebKit the hash file could not be read: WebKit's OPFS is unavailable in headless Playwright ("reading the saved files failed: UnknownError"), so `/save` stays in memory and `state.hash` never reaches OPFS (0 records after 10 minutes). WebKit's check is the synctest (0 mismatches, 22 reports per run in both builds).

Wasm memory at the end of a 2 minute synctest run (512 MB initial): 614 MB in WebKit and 731 to 733 MB in Firefox, the same for both builds (synctest keeps snapshot slots, so these are upper bounds for plain play). The Firefox cost piece finished before the pause took effect.

Both A/B drivers were stopped at the pause (so no new heavy jobs queue): the pieces still to run are, with `tools/async_ab_run.sh` under `heavy-run`: `cost chrome|webkit|firefox` with the 8-monster match `3,1,2,4,5,7,8,9,1`, `hash chrome` with the 8-monster match. Memory experiment (`runtime/async_ab/mem_results.txt`): the 256 MB initial-memory Asyncify link finished and `runtime/web_dist_async_mem256` exists; its Chrome runs were queued at the pause. Still to do there: the 128 MB link, Chrome runs of both with 1v1 and 8 monsters (`async_ab.mjs --mode hash` now prints the memory too and is plain play), and a JSPI relink of the current tree to check its wasm is byte identical to `web_dist_jspi` (sha256 `d1ebdc48...`) and print `python3 tools/build_id.py --build build_web` (the current tree's sim id is `wl-210252947bb3bb37`; `web_dist_jspi` was built before the patch change and carries `wl-78abd33bd6c34263`: the id hashes `tools/runtime_patch/`, so both variants built from this commit share one id).

Stopped again at the Claude budget limit (resume after 19:00 ET): the chain that ran the 8-monster A/B pieces, the memory experiment and the JSPI relink had just started and was killed before anything of it finished; the same pieces listed above are still to run, in this order: `cost chrome|firefox|webkit` with `3,1,2,4,5,7,8,9,1`, `hash chrome` with the same match, then the 128 MB (and the finished 256 MB) Asyncify variants against JSPI with `async_ab_run.sh hash chrome <match> runtime/web_dist_jspi runtime/web_dist_async_mem<MB> - 1800` for both matches, then the JSPI relink check. After that: README.md (recommendation: see "Draft recommendation" below) and the docs PR.

Draft recommendation: the stock JSPI build already runs on Safari 27 (JSPI shipped in 27.0), so the first step is letting Safari 27 and newer through `web/support.js` (done on this branch with a test) after one real Safari run and one iPhone run, not an Asyncify build. Asyncify works (same state hashes, same frame cost, same size) but only serves Safari and iOS 26 and older, needs either a patched `wotm.js` or a change in `native/wotm_webdisc.cpp` (plus listing it in `PRESENTATION`), and means a second 42 MB wasm in the deploy. Unverified and to say so in the README: real Safari, a real iPhone or iPad (memory kills, OPFS saves, touch), and the 1 ms timer precision the Safari 27.0 feature post mentions for isolated contexts.

Real Safari: `safaridriver --enable` needs an admin password (not available), so WebDriver is out. `tools/safari_run.py` opens the page with `open -a Safari` and collects the game's log through a script in the page; it refuses to open a window unless the Mac has had no keyboard or mouse input for 2 minutes. Not run: Lane was back at the Mac. Parked until the coordinator says he is away.

## Next

1. Brotli size of the Asyncify wasm; reconfigure to JSPI/Asyncify as needed.
2. Tuned Asyncify link: `ASYNCIFY_ADD` for the disc read path (profiling-funcs link to find names), then Firefox and WebKit runs of it.
3. `async_ab.mjs --mode cost` for JSPI and Asyncify in Chrome and Firefox, 1v1 (`3,1,1`) and 8 monsters (`3,1,2,4,5,7,8,9,1`), each under `heavy-run --exclusive`, a few minutes per piece.
4. `async_ab.mjs --mode hash` for both builds, compare with `async_ab_compare.mjs` (the same sim id is expected: `native/` is untouched).
5. Initial memory: try `-sINITIAL_MEMORY` 256 MB and 128 MB (the guest RAM is 64 MiB plus hash and rollback state) and check the fight still starts and grows.
6. Real Safari through safaridriver: ask Lane (visible window, needs `safaridriver --enable` with a password).
7. Write README.md with the recommendation, open the docs PR and push the spike branch.
