// ABOUTME: Voice chat's push to talk inputs, without the DOM: the key a player picks (refused when the game or the browser uses it) and its
// ABOUTME: label, the controller's talk button, and where the touch talk button sits beside the touch controls (web/touch.js LAYOUT).
import { keyNameOfCode } from './keybinds.js';

// a KeyboardEvent.code: the key's place, so the same key talks on any keyboard layout. V is in no default bind of the game
export const DEFAULT_TALK_CODE = 'KeyV';

// keys the browser or the system acts on (Esc leaves fullscreen and frees the mouse, F5 reloads, Ctrl/Alt/Cmd make shortcuts and
// isTalkKey ignores a key held with them, Caps Lock and Num Lock toggle and send no reliable release)
const BROWSER_KEYS = /^(Escape|F\d+|Fn|FnLock|Meta|OS|Control|Alt|ContextMenu|CapsLock|NumLock|ScrollLock|PrintScreen|Pause|Tab|Backspace|Browser|Audio|Media|Launch|Power|Sleep|WakeUp|Eject|Lang|Kana|Convert|NonConvert)/;

const TEXT_FIELDS = ['INPUT', 'TEXTAREA', 'SELECT'];

// the kept talk key, or V when none was kept or the kept one is no key a player can pick
export function parseTalkCode(value) {
  return typeof value === 'string' && /^[A-Za-z][A-Za-z0-9]{0,23}$/.test(value) && !BROWSER_KEYS.test(value) ? value : DEFAULT_TALK_CODE;
}

// the push-to-talk key (`code`), unless the player is typing in a field or holds a modifier (a shortcut)
export function isTalkKey(e, code = DEFAULT_TALK_CODE) {
  if (e.code !== code || e.ctrlKey || e.metaKey || e.altKey) return false;
  const t = e.target ?? {};
  return !(t.isContentEditable || TEXT_FIELDS.includes(t.tagName));
}

// the release of the push-to-talk key, whatever else is held or focused: a press may start on the game, a release must always let go
export function isTalkRelease(e, code = DEFAULT_TALK_CODE) {
  return e.code === code;
}

// why a game key (`name`, the game's key name) picked in the Controls card cannot be taken: it is the talk key (`talkCode`); '' when it can
export function talkKeyClash(name, talkCode) {
  if (keyNameOfCode(talkCode) !== name) return '';
  return `${talkKeyLabel(talkCode)} is your voice chat talk key. Pick another key, or change the talk key in Settings, Voice.`;
}

// What a key reads as: the letter or sign this keyboard prints (`layoutMap`, navigator.keyboard.getLayoutMap()), else the Controls card's
// words for the game's name of the key (web/controls.js keyLabel), else the key's place in words ("Shift Right")
export function talkKeyLabel(code, layoutMap) {
  const typed = layoutMap?.get?.(code);
  if (typed && /^\S$/u.test(typed)) return typed.toUpperCase();
  const name = keyNameOfCode(code);
  const words = name ? (globalThis.keyLabel?.(name) ?? name) : null;
  if (words && (words !== name || name.length === 1)) return words;
  return code.replace(/^(Key|Digit)(?=.$)/, '').replace(/([a-z])([A-Z0-9])/g, '$1 $2');
}

// every key the game takes, as a Map of the game's key name -> what it does: the default keys of every row of `controls` (web/controls.js
// CONTROLS) and the keys the player gave its buttons (`binds`, keybinds.js readBinds); a bind with no row says what it does by `actions`
// (web/controls.js ACTIONS), else by its name
export function gameKeys(controls, binds, actions = globalThis.ACTIONS) {
  const taken = new Map();
  for (const c of controls) for (const k of c.keys) taken.set(k, c.does);
  for (const [bind, keys] of binds ?? []) for (const k of keys) taken.set(k, controls.find((c) => c.bind === bind)?.does ?? actions?.[bind] ?? bind);
  return taken;
}

// why `code` cannot be the talk key ('' when it can): the game uses it (`taken`, gameKeys) or the browser does
export function talkKeyProblem(code, taken, layoutMap) {
  const label = talkKeyLabel(code, layoutMap);
  if (BROWSER_KEYS.test(code)) return `${label} belongs to the browser. Pick another key.`;
  const does = taken.get(keyNameOfCode(code));
  return does ? `${label} is ${does} in the game. Pick another key.` : '';
}

// The standard Gamepad API buttons (web/pads.js STD) by number, as [Xbox (PlayStation)]
export const PAD_BUTTON_NAMES = [
  'A (Cross)', 'B (Circle)', 'X (Square)', 'Y (Triangle)', 'LB (L1)', 'RB (R1)', 'LT (L2)', 'RT (R2)', 'View (Share)', 'Menu (Options)',
  'Left stick click (L3)', 'Right stick click (R3)', 'D-pad up', 'D-pad down', 'D-pad left', 'D-pad right', 'Guide (PS button)',
];
// the buttons the game's default pad map uses (native kDefaultPad): every one but the Guide button
export const GAME_PAD_BUTTONS = new Set(PAD_BUTTON_NAMES.map((_, i) => i).filter((i) => i !== 16));

// the kept controller talk button (a standard button number), or null for none
export function parsePadButton(value) {
  const n = typeof value === 'string' && /^\d{1,2}$/.test(value) ? Number(value) : NaN;
  return n >= 0 && n < PAD_BUTTON_NAMES.length ? n : null;
}

// a talk button's name; one in `used` (GAME_PAD_BUTTONS) says it also does its game action
export function padButtonLabel(button, used = new Set()) {
  if (button === null) return 'None';
  return PAD_BUTTON_NAMES[button] + (used.has(button) ? ', also a game button' : '');
}

// the touch controls' own pad (web/pads.js VIRTUAL_ID): its buttons are the game's, never the talk button
export const TOUCH_PAD_ID = 'Touch screen controls (PlayStation buttons)';

// whether a real controller holds `button` down (`pads`: navigator.getGamepads())
export function padTalkHeld(pads, button) {
  if (button === null) return false;
  return [...(pads ?? [])].some((p) => p && p.id !== TOUCH_PAD_ID && p.buttons?.[button]?.pressed);
}

const GAP = 4;   // pixels kept between a voice button and anything else
// a button's size in the touch controls' unit, kept between what a thumb presses (44 by 32 pixels) and what the screen spares
const SIZES = { talk: [1.5, 1.0], mic: [1.5, 0.9], menu: [1.5, 0.9] };
const SMALLEST = [44, 32];   // pixels: the smallest a thumb still presses well, tried before the row
const ROW = { w: 52, h: 26 };   // a button of the one row at the top edge, the last resort
const clearOf = (r, taken) => !taken.some((t) => r.left < t.right + GAP && t.left < r.right + GAP && r.top < t.bottom + GAP && t.top < r.bottom + GAP);

// the first place for a w x h box in `side`, by columns from its `edge` ('right' or 'left') inward, each column top down to `maxTop`,
// clear of `taken`
function firstFree(vh, side, edge, taken, w, h, maxTop = vh) {
  for (let x = 0; side.left + GAP + x + w <= side.right - GAP; x += 4) {
    const left = edge === 'right' ? side.right - GAP - x - w : side.left + GAP + x;
    for (let top = GAP; top + h <= vh - GAP && top <= maxTop; top += 2) {
      const r = { left, top, right: left + w, bottom: top + h };
      if (clearOf(r, taken)) return r;
    }
  }
  return null;
}

const faceThird = (vw, mirror) => (mirror ? { left: 0, right: vw / 3 } : { left: vw * 2 / 3, right: vw });

// The room the world vote's grid takes (web/vote_panel.js votePlace: a third of the width less its 8px margins, `h` tall, 96px or 72px
// for its 32px form, 8px in from the face side's edge, the first free place from the top), so the voice buttons can leave it free: a
// rectangle, or null where it has none
export function voteRoom(vw, vh, taken, mirror, h = 96) {
  const w = vw / 3 - 16, left = mirror ? 8 : vw - 8 - w;
  for (let top = GAP; top + h <= vh - GAP; top += 2) {
    const r = { left, top, right: left + w, bottom: top + h };
    if (clearOf(r, taken)) return r;
  }
  return null;
}

// The room the vote's slim row takes where no grid fits (web/vote_panel.js votePlace: at its narrowest exactly 200 pixels wide, about 30
// tall, in the top quarter, the face side first): a rectangle, or null
export function voteStripRoom(vw, vh, taken, mirror) {
  const w = 200, h = 30;
  for (let x = 0; x <= vw - 16 - w; x += 8) {
    const left = mirror ? 8 + x : vw - 8 - w - x;
    for (let top = GAP; top + h <= vh - GAP && top <= vh / 4; top += 2) {
      const r = { left, top, right: left + w, bottom: top + h };
      if (clearOf(r, taken)) return r;
    }
  }
  return null;
}

// the rooms the vote may take, in the order it tries them: its grid, its 32px grid, its slim row (for voiceButtonRects' `keep`)
export function voteRooms(vw, vh, taken, mirror) {
  return [voteRoom(vw, vh, taken, mirror, 96), voteRoom(vw, vh, taken, mirror, 72), voteStripRoom(vw, vh, taken, mirror)].filter(Boolean);
}

// Where the touch TALK, MIC and VOICE buttons go on a screen `vw` x `vh` with the touch controls' unit `u`: rectangles in pixels, or null
// for one with no room. Only in the face buttons' third of the screen (`mirror`: a left handed player's, on the left), from its outer edge
// inward: never the middle third (the view) nor the stick's side (it floats under the thumb). `taken`: what they must leave clear (the
// touch controls as drawn, the stick's zone and resting circle, the counter); `keep`: rooms to leave free where the buttons fit elsewhere,
// tried one at a time in order (voteRoom's). One stack TALK, MIC, VOICE where it fits, else each in the first free place, then the same smaller; where the controls leave
// no room, one row of small buttons at the top edge
export function voiceButtonRects({ vw, vh, u, taken, mirror, keep = [] }) {
  for (const room of keep) {
    const kept = placeVoice(vw, vh, u, [...taken, room], mirror, false);
    if (Object.values(kept).every(Boolean)) return kept;
  }
  return placeVoice(vw, vh, u, taken, mirror, true);
}

// voiceButtonRects, with the row at the top edge only when `row`
function placeVoice(vw, vh, u, taken, mirror, row) {
  const side = faceThird(vw, mirror), edge = mirror ? 'left' : 'right';
  // each button's [width, height] in pixels: at the controls' unit (kept between 36 and 52 pixels), at 36, then the smallest
  const scaled = (su) => Object.values(SIZES).map(([w, h]) => [w * su, h * su]);
  for (const sizes of [scaled(Math.min(Math.max(u, 36), 52)), scaled(36), Object.keys(SIZES).map(() => SMALLEST)]) {
    const w = sizes[0][0];
    const hs = sizes.map(([, h]) => h);
    const stack = firstFree(vh, side, edge, taken, w, hs.reduce((x, y) => x + y) + 2 * GAP);
    if (stack) {
      let top = stack.top;
      return Object.fromEntries(Object.keys(SIZES).map((k, i) => {
        const r = { left: stack.left, top, right: stack.right, bottom: top + hs[i] };
        top = r.bottom + GAP;
        return [k, r];
      }));
    }
    const placed = {}, more = [...taken];
    for (const [i, k] of Object.keys(SIZES).entries()) {
      placed[k] = firstFree(vh, side, edge, more, ...sizes[i]);
      if (placed[k]) more.push(placed[k]);
    }
    if (Object.values(placed).every(Boolean)) return placed;
  }
  const keys = Object.keys(SIZES);
  if (!row) return Object.fromEntries(keys.map((k) => [k, null]));
  const strip = firstFree(vh, side, edge, taken, keys.length * ROW.w + (keys.length - 1) * GAP, ROW.h, vh / 4 - ROW.h);
  if (!strip) return Object.fromEntries(keys.map((k) => [k, null]));
  // TALK nearest the outer edge, where the thumb rests
  return Object.fromEntries(keys.map((k, i) => {
    const left = edge === 'right' ? strip.right - (i + 1) * ROW.w - i * GAP : strip.left + i * (ROW.w + GAP);
    return [k, { left, top: strip.top, right: left + ROW.w, bottom: strip.bottom }];
  }));
}
