# Cross-platform audit of playwotm.com

Lane's goal (2026-12-07): the site works well on Windows, Mac and Linux; in Chrome, Firefox, Safari and Edge; on Android and iPhone; with
keyboard, controller and touch. This note is the first pass: what works, what breaks, and the cause of each break, ranked by how many
players it reaches.

## How it was measured

`node tools/browser_mp_test/xplat_matrix.mjs` (new; `--help`) runs each engine Playwright has, as the devices players use, headless and
muted, each in a new persistent profile:

| combo | engine | stands for |
|---|---|---|
| chromium-desktop | Chromium, 1280x720 | Chrome, Edge and Brave on Windows, Mac and Linux |
| firefox-desktop | Firefox, 1280x720 | Firefox on a computer |
| webkit-desktop | WebKit, 1280x720 | Safari on a Mac |
| chromium-pixel | Chromium as a Pixel 9 Pro XL held sideways (touch, mobile) | Chrome on Android |
| firefox-pixel | Firefox, the Pixel's size, touch, Firefox for Android's user agent | Firefox on Android |
| webkit-iphone | WebKit as an iPhone 15 held sideways (touch, mobile) | every iPhone browser (all WebKit) |

Per combo: the front panel (load time, the support check, horizontal overflow, the world button, the gamepad API, the Saves tab's
sign-in), Single player pressed with a real click or tap (time to the first presented frame, the game's AudioContexts after the press and
after one more tap), the touch controls on phones (shown, on screen, size, a touch on Cross presses the virtual pad), then an AI vs AI
fight on the warm profile (time to the first frame, presented fps, game fps from the `[native] frame N` lines, animation frames).

Builds: the live site and a local copy of the same build (`version.json` page `wl-cf6136a5f0f59a12`, build `wl-b672d6da63d2a737`,
base `origin/wip/browser` at `ef8eb799`), served by `tools/serve_web.py`. The live site got front-panel runs, one iPhone game run and
one world join; the fights ran on the local copy. Chromium's frame rate is from its new headless mode on the graphics card
(`channel: 'chromium'`, ANGLE on Metal); the default headless shell draws WebGL in software (swiftshader) and runs a fight at 3 to 6 fps,
which is the test browser, not the page.

## Matrix

Live front panel (cold profile; "ready" is Single player enabled, "world" is the Join global world button shown):

| combo | ready | world | support check | overflow | gamepad API | sign-in (Saves tab) |
|---|---|---|---|---|---|---|
| chromium-desktop | 2.8 s | 5.3 s | passes | none | yes | Sign in shown |
| firefox-desktop | 2.7 s | 7.6 s | passes | none | yes | Sign in shown |
| webkit-desktop | 4.3 s | 6.9 s | passes | none | yes | Sign in shown |
| chromium-pixel | 4.1 s | 6.2 s | passes | none | yes | Sign in shown |
| firefox-pixel | 2.7 s | 4.5 s | passes | none | yes | Sign in shown |
| webkit-iphone | 3.1 s | 5.6 s | passes | none | yes | Sign in shown |

Game (local copy, except the live iPhone row):

| combo | title screen | sound after the press | touch controls | fight fps (presented / rAF) | page errors |
|---|---|---|---|---|---|
| chromium-desktop | yes | running | - | 60 / 60 | none |
| firefox-desktop | yes | running | - | 77 to 120 / same (headless, no vsync: interpolated frames) | `uncaught exception: undefined` from `wotm.js`, 1 to 3 per run |
| webkit-desktop | yes | running | - | 59.7 / 59.7 | none |
| chromium-pixel | yes | running | 14 shown, Cross presses the pad | 60 / 60 | none |
| firefox-pixel | yes | running | 14 shown, Cross presses the pad | 74 / 74 | `uncaught exception: undefined` from `wotm.js`, 3 per run |
| webkit-iphone | yes | running | 14 shown, Cross presses the pad | 59.2 / 59.2 | none |
| webkit-iphone, live | yes, 5.3 s after the tap (cold) | suspended: held while the startup movies play, and taps did not skip them (item 4) | 14 shown, Cross presses the pad | 59.9, game 60 | `Failed writing data to the file system` |

What works everywhere it was tried: the support check, the front panel without horizontal scrolling, Single player to the title screen
and the menus, a fight at the display's rate, the touch overlay and its virtual pad, the Gamepad API, the world button and the Saves
tab's Sign in.

## What breaks, ranked by how many players it reaches

1. **Touch players see Xbox button prompts** (every phone and tablet player). The menus' legend says "(A) SELECT" while the touch
   buttons show PlayStation symbols. Cause: the touch controls feed a virtual pad named `Touch screen controls` (`web/pads.js`
   `VIRTUAL_ID`); the game's automatic icon style picks PlayStation, Nintendo or Xbox from the pad's name (`styleOfPad` in
   `native/runtime/wotm_prompts.inc`), and a name with none of its words falls to Xbox.
2. **Online buttons look dead without a name** (every first-time online player; worst on phones). Join global world, Host and Join with
   an empty name only write "Type a name first" into `#frontMsg` (`web/front.js` `joinWorld`, `hostOrJoin`), which sits below the lobby
   list: off-screen on a phone held sideways, and far from the button on a computer. The name box is not focused or marked.
3. **Touch buttons under 44 px on phones** (every phone player). `unitFor` (`web/touch.js`) makes a unit of 11% of the screen height,
   at least 38 px; an iPhone 15 held sideways is 343 px tall, so the unit is 38 px: L1, L2, R1, R2 are 38 px tall, SP1 and SP2 36 px,
   SEL, START and the gear 28 px. Apple and Google ask for 44 to 48 px targets. On the Pixel (396 px tall) the top middle row is 33 px.
4. **On a phone a tap does not skip the startup movies** (every phone player, every Single player start). The live site plays two
   startup movies (`intro_m`, about 20 s, and `int_main`, about 85 s). While they play, `installAudioHold` (`web/movies.js`) keeps the
   game's AudioContexts suspended on purpose, and the movie hint says "a tap skips". On a touch screen the touch controls are already
   up (`#touchpad`, z-index 5, later in the page than `#movie`, also 5), so the tap lands on the stick or look zone (`DIV.tp-zone`) and
   the movie keeps playing: the phone player sits through about 107 s of movies before the game's sound starts. This is why the probe
   saw `suspended` on the live site and `running` locally: the local data folder had no movies, so nothing was held. With the live
   movies served locally (WebKit as an iPhone 15) the contexts stay suspended for the whole 107 s and turn `running` the moment the
   last movie ends, with no tap needed; a tap 9 s in hit `.tp-zone` and changed nothing. Fix: the touch controls hide while a movie shows.
   What a real iPhone does when the hold ends outside a tap (WebKit headless resumes then) is for the tester checklist.
5. **WebKit file system write error** (iPhone players, effect unknown; intermittent). `Failed writing data to the file system`
   (WebKit's own message) came as an unhandled rejection once, in 1 of 2 live iPhone runs and 0 of 5 local WebKit runs, during the
   front panel and Single player (between the front page's two `/api/me` replies). The game kept running at 60 fps and logged no
   `[web] saving ... failed`. Every writer to the private file system catches its own errors: the game's saves (`web_save_put` in the
   glue, which logs that line), `settings.js` `editSettings` (only on a change in Settings), `builtin_mods.js` (`syncMods` in `boot.js`
   catches), `saves.js` and `creations.js` behind their callers, and the disc and wasm caches (`disc_cache.js` `store`, `wasm_cache.js`).
   So the rejection is either WebKit reporting a second time a failed write that the code did handle (the writable stream's own
   promise), or a path not traced here. Not reproduced on demand; next step is a run with WebKit's rejection stack on a real iPhone.
6. **Firefox throws `undefined`** (Firefox players; console only, nothing seen on screen). `uncaught exception: undefined` from
   `wotm.js`, 1 to 3 per run, also without touch. Wrapping every event listener, animation frame and timer on the page found none
   throwing it, so it does not come from a main-thread callback. `wotm.js` is also the script of the game's threads (Emscripten
   pthread workers), whose message handler rethrows what a thread throws (`catch(ex){... throw ex}`); a thread ending that way is the
   likely source, not yet proven.
7. **Phone front panel:** held sideways, only Name, Monster and Single player fit; Join global world and Host need a scroll. Minor.

## Fixes

Each in its own pull request to `wip/browser`, test first: item 1 #394 (the touch pad's name), item 2 #384 (the name box), item 3 #395
(44 px touch targets, TALK and MIC included), item 4 #408 (the touch controls hide while a movie shows), item 7 #386 (two columns on a phone
held sideways). Items 5 and 6 are open.

## What this pass cannot see

- Real Safari on a Mac and real iOS (Playwright's WebKit is close but not Safari: memory limits, the silent switch, Home Screen apps;
  `docs/SAFARI_IOS_TEST.md` is the tester checklist), real Android phones (CPU, thermal), Edge itself (same engine as Chrome), Windows
  and Linux (no machine here; the page has no OS-specific code besides the device note's acceleration hints), and real gamepads
  (`browser_touch_test`'s `gamepads` scenario mocks the API).
- Frame rates here are a Mac M1 Max in headless browsers; a phone's are lower.
