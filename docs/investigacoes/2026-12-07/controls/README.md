# Keyboard layout: what similar PC games use, and a proposal

Lane (2026-12-07): our PC keys feel odd; look at the default keyboard layouts of similar games and propose what to change. This is a
proposal only: no key changes until Lane picks. The current defaults are `kDefaultKb` in `native/wotm_settings.hpp` (layout 4) and the
rows of `web/controls.js`.

## What similar games ship

| Game | Move | Camera | Light | Heavy / special | Jump | Block / guard | Dodge | Lock on | Other |
|---|---|---|---|---|---|---|---|---|---|
| Elden Ring (3D action) | WASD | mouse | left mouse | Shift + left mouse (strong) | F | right mouse | Space | Q or middle mouse | E interact |
| Sifu (3D brawler) | WASD | mouse | left mouse | right mouse | | Space (guard, sources disagree) | Shift | | |
| GigaBash (kaiju brawler, the closest genre match) | WASD | | | I (heavy), O (special) | Space | Left Shift | Right Shift (dash) | | 1 to 4 taunts |
| MultiVersus (platform fighter) | WASD | | J or left mouse | K or right mouse (special) | Space | | | | U, I neutral attack and special |
| Brawlhalla (platform fighter) | WASD (or arrows) | | left mouse | right mouse (signature) | Space | | Shift | | middle mouse throw |
| Rivals of Aether (platform fighter) | arrows | | X | C special, D strong | Z | | S | | F taunt |

Sources: Elden Ring on [Shacknews](https://shacknews.com/article/128968/elden-ring-controls-and-pc-keybindings) and
[That Video Game Blog](https://thatvideogameblog.com/elden-ring-keyboard-mouse/); Sifu on [Gamenguides](https://www.gamenguides.com/sifu-pc-keyboard-and-gamepad-controls)
and [brgeeks](https://brgeeks.com/sifu-controls-settings-keyboard-controller); GigaBash on
[Gamenguides](https://www.gamenguides.com/gigabash-controls-and-shortcuts-guide); MultiVersus on
[Shacknews](https://shacknews.com/article/131507/controls-pc-keybindings-multiversus); Brawlhalla on
[Steam community](https://steamcommunity.com/app/291550/discussions/0/1495615865205362165) and
[Magic Game World](https://www.magicgameworld.com/?p=13967); Rivals of Aether on [Magic Game World](https://www.magicgameworld.com/?p=16972).
All are third-party guides or player posts, not the publishers' own pages; each game's own Controls menu is the final word. No War of
the Monsters PC fan layout turned up: the game only shipped on PS2, and PCSX2 players map the pad themselves.

The common ground: WASD moves, the mouse turns the camera, left mouse is the light attack, right mouse the heavy (or guard in the Souls
style), Space jumps, Shift blocks or dodges, Q or middle mouse locks on, E interacts or grabs, number keys are for taunts. Keyboard-only
fighters put attacks under the right hand on J, K, L, U, I, O.

## Where ours is odd

- **Left Ctrl taunts.** Holding Ctrl while pressing W to walk forward is Ctrl+W, which closes the browser tab. Chrome only lets a page
  catch it in fullscreen with the Keyboard Lock API, and the page does not use that. Ctrl+D (bookmark) and Ctrl+S (save page) sit
  under the same fingers.
- **Left Alt walks.** Alt with D, E or F opens the address bar or the browser menu in Chrome and Edge on Windows, and those are the move
  and grab keys. A lone Alt tap shows Firefox's menu bar on Windows.
- **Z and C strafe.** Locked on, A and D already go sideways (the game turns left and right into strafing while locked, see
  `WOTM_LOCKTOGGLE` in `docs/passos/NATIVO.md`), so two keys are spent on something the movement keys can do. Check this by hand
  before relying on it.
- **Specials on 1 and 2.** The left hand leaves WASD to reach them, mid-fight. Other games keep abilities next to WASD (Q, E, R, F).
- **Two keys for many actions** (E and F grab, T and R next and previous target, Tab and Enter pause). Not wrong, but it uses up the
  keys around WASD that the specials should have.
- **Shift held to block.** Pressing Shift five times quickly opens the Windows Sticky Keys prompt. Most games still use Shift, so this is
  a note, not a reason to move block.

Things that already match the genre and should stay: WASD, mouse camera, left mouse light, right mouse heavy, Space jump, Shift block,
Q or middle mouse lock-on, the wheel for targets, Tab pause (the page already keeps Tab from moving focus, `web/gameinput.js`), Esc out
of the pause.

## Recommended layout: mouse brawler

| Action | Today | Proposed | Why |
|---|---|---|---|
| Move | W A S D | W A S D | Standard. |
| Turn the camera | mouse | mouse | Standard. |
| Light attack | left mouse | left mouse | Standard (Sifu, Brawlhalla, MultiVersus). |
| Heavy attack | right mouse | right mouse | Standard. |
| Jump | Space | Space | Standard. |
| Block (hold) | Left Shift | Left Shift | Matches GigaBash and most brawlers. |
| Grab | E, F | E | E is the genre's interact key. Frees F. |
| Special attack 1 | 1 | R | Next to WASD, no hand move. |
| Special attack 2 | 2 | F | Next to WASD. |
| Lock on | Q, middle mouse | Q, middle mouse | Matches Elden Ring. |
| Next / previous target | T, wheel down / R, wheel up | wheel down / wheel up | R goes to a special; the wheel is enough. |
| Strafe left / right (locked on) | Z / C | A / D (no own key) | Locked on, A and D already strafe (to be checked by hand). |
| Walk slowly (hold) | Left Alt | C | Alt clashes with browser shortcuts. |
| Taunt | G, Left Ctrl | G | Ctrl+W closes the tab. |
| Pause and options | Tab, Enter | Tab, Enter | Already fine. |
| Menu up / down / left / right | arrows | arrows | Already fine. |

Cost: a new `kDefaultKb` (bump `kKbLayout` to 5 with a `migrateKb` step for players still on layout 4 defaults), the rows of
`web/controls.js`, the key tips in `web/loading.js`, and the keyboard preset list in `web/keybinds.js`. No game code changes.

## Alternative: keyboard only (no mouse)

For laptops without a mouse and players from 2D fighters (MultiVersus, Rivals of Aether, GigaBash put attacks under the right hand).

| Action | Today | Alternative | Why |
|---|---|---|---|
| Move | W A S D | W A S D | Left hand stays home. |
| Light attack | left mouse | J | MultiVersus attack key. |
| Heavy attack | right mouse | K | MultiVersus special key. |
| Grab | E, F | L | Third finger of the right hand. |
| Jump | Space | Space | Left thumb. |
| Block (hold) | Left Shift | Left Shift | Left little finger, as in GigaBash. |
| Special attack 1 | 1 | U | Above J and K. |
| Special attack 2 | 2 | I | Above K and L (GigaBash heavy is I). |
| Lock on | Q, middle mouse | O | Right hand, beside I. |
| Next / previous target | T / R, wheel | P / Y | Right hand row above. |
| Turn the camera | mouse | arrows | Needs a new keyboard camera bind in the native layer: today the arrows are the D-pad. |
| Menu directions | arrows | W A S D in menus, arrows still work | The game's menus read the D-pad; needs the same new bind work. |
| Taunt | G, Left Ctrl | H | Right hand. |
| Walk slowly (hold) | Left Alt | C | Away from browser shortcuts. |
| Pause | Tab, Enter | Tab, Enter | Unchanged. |

Cost: everything the recommended layout costs, plus a keyboard camera (four binds that drive the right stick) in
`native/wotm_settings.hpp` and `wotm_pad.inc`. It fits better as a second preset in Settings, Controls ("Keyboard only") than as the
default.

## Conflicts and keyboard layouts

- **Positions, not letters.** The page maps keys by `KeyboardEvent.code` (`web/keybinds.js`), so the keys sit in the same place on any
  layout: on AZERTY, "W A S D" is Z Q S D and "Q" is A. Number keys work on AZERTY without Shift for the same reason. The Settings
  table shows the letters of the player's own keyboard where the browser has the Keyboard Map API (Chrome, Edge); the front page help
  shows US names. A follow-up could reuse `labelOfKey` there.
- **Browser shortcuts to avoid as defaults:** Ctrl with W, T, N, D, S, R, F, L; Alt with D, E, F (Chrome on Windows); Cmd anything on a
  Mac; F5 (reload), F11 (fullscreen), F12 (devtools). Esc leaves fullscreen and the pointer lock, so it stays a "back" key only.
- **Space** scrolls a page when the game does not have focus; the game canvas takes it once clicked, as today.
- **Left Shift** five times: Windows Sticky Keys prompt (above).

## Lane's pick and the strafe check

Lane picked the recommended layout (layout 5 in `kDefaultKb`). Before dropping Z and C, a run checked that A and D strafe while locked
on: the native build in a direct training match (`WOTM_MATCH=1,2,3`, idle dummy, `WOTM_POSLOG=30`, hidden and muted), the pad script
holding L1 and R1 (the game's lock-on, held) while pushing right for 4 s (the script has no stick, so right on the d-pad, which the
game reads from the same direction bytes as the stick, `wotm_overrides.cpp`). Locked, the monster circled the dummy: its distance stayed at
710 to 730 units while its bearing from the dummy went from 115 to 179 degrees. Without the lock, the same push moved it 683 to 817
units away along a line. So A and D strafe around a locked target. In the game's own buttons lock-on is held (L1 and R1 together,
`wotm_pad.inc`), so a keyboard player holds Q (or the middle button) and presses A or D. What goes away with Z and C is strafing without
a lock (L1 or R1 alone); those binds keep no key and can still be given one in Settings, Controls.

Files written with layout 4 keep every key the player changed; a button still on its layout 4 default moves to the layout 5 one, unless a
key the player gave another button has it, and then keeps its old keys nobody else holds (`migrateKb`).

## Open questions found on the way

- R3 on a controller: one investigation calls it the climb button (`docs/investigacoes/2026-12-04/grow-cap/README.md`); nobody has
  checked it in a fight, so the front page's Controller tab leaves it out (`PAD_UNLISTED` in `web/controls.js`). L2 is the original
  game's camera button (`docs/passos/NATIVO.md`, `WOTM_LOCKTOGGLE`).
- The keyboard has no default key for L2, R2 alone, L3 or R3. If R3 really is climb, keyboard players cannot climb with the defaults.
