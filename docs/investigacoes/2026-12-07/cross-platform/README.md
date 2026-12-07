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
| webkit-iphone, live | yes, 5.3 s after the tap (cold) | suspended, also after a second tap (which may not have landed: item 4) | 14 shown, Cross presses the pad | 59.9, game 60 | `Failed writing data to the file system` |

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
4. **iPhone sound may stay off** (every iPhone player, if it holds; unconfirmed). On the live site the game's AudioContexts were still
   `suspended` 3 s after the Single player tap; on the local copy they ran, even with the wasm held back 6 s. The game resumes them on
   `pointerdown`, `keydown` and `touchend` on the document (miniaudio also on `touchend` and `click`), so a later tap should start the
   sound; the probe's second tap went to `#screen`, which the touch overlay covers, so Playwright may have refused it. A repro with real
   taps on the touch controls against the live site is queued.
5. **WebKit OPFS write error on the live iPhone run** (iPhone players, effect unknown). `Failed writing data to the file system` is
   WebKit's own message, raised as an unhandled rejection by a page write to the private file system; it did not show on the local copy.
   Cause not found yet.
6. **Firefox throws `undefined`** (Firefox players; console only, nothing seen on screen). An uncaught `throw undefined` (or a
   rejection with no reason) from `wotm.js`, 1 to 3 per run, more with touch. Cause not found yet.
7. **Phone front panel:** held sideways, only Name, Monster and Single player fit; Join global world and Host need a scroll. Minor.

## What this pass cannot see

- Real Safari on a Mac and real iOS (Playwright's WebKit is close but not Safari: memory limits, the silent switch, Home Screen apps;
  `docs/SAFARI_IOS_TEST.md` is the tester checklist), real Android phones (CPU, thermal), Edge itself (same engine as Chrome), Windows
  and Linux (no machine here; the page has no OS-specific code besides the device note's acceleration hints), and real gamepads
  (`browser_touch_test`'s `gamepads` scenario mocks the API).
- Frame rates here are a Mac M1 Max in headless browsers; a phone's are lower.
