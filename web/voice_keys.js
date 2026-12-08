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
export const TOUCH_PAD_ID = 'Touch screen controls';

// whether a real controller holds `button` down (`pads`: navigator.getGamepads())
export function padTalkHeld(pads, button) {
  if (button === null) return false;
  return [...(pads ?? [])].some((p) => p && p.id !== TOUCH_PAD_ID && p.buttons?.[button]?.pressed);
}

const GAP = 4;   // pixels kept between a voice button and anything else
// a button's size in the touch controls' unit, kept between what a thumb presses (44 by 32 pixels) and what the screen spares
const SIZES = { talk: [1.5, 1.0], mic: [1.5, 0.9], menu: [1.5, 0.9] };
const clearOf = (r, taken) => !taken.some((t) => r.left < t.right + GAP && t.left < r.right + GAP && r.top < t.bottom + GAP && t.top < r.bottom + GAP);

// the first place for a w x h box in `side`, by columns from its edge next to the stick (each column top down), clear of `taken`
function firstFree(vh, side, nearRight, taken, w, h) {
  for (let x = 0; side.left + GAP + x + w <= side.right - GAP; x += 4) {
    const left = nearRight ? side.right - GAP - x - w : side.left + GAP + x;
    for (let top = GAP; top + h <= vh - GAP; top += 2) {
      const r = { left, top, right: left + w, bottom: top + h };
      if (clearOf(r, taken)) return r;
    }
  }
  return null;
}

// Where the touch TALK, MIC and VOICE buttons go on a screen `vw` x `vh` with the touch controls' unit `u`: rectangles in pixels, or null
// for one with no room. `taken`: what they must leave clear (the touch controls as drawn, the stick's zone and resting circle, the
// counter); `side`: the x range off the stick side (nothing goes where the stick floats under the thumb). One stack TALK, MIC, VOICE
// where it fits, else each in the first free place; at a smaller size when the controls' own size leaves no room
export function voiceButtonRects({ vw, vh, u, taken, side }) {
  const nearRight = side.left <= 0 && side.right < vw;   // a left handed player: the stick is on the right of this side
  for (const su of [Math.min(Math.max(u, 36), 52), 36]) {
    const [w] = SIZES.talk;
    const hs = Object.values(SIZES).map(([, h]) => h * su);
    const stack = firstFree(vh, side, nearRight, taken, w * su, hs.reduce((x, y) => x + y) + 2 * GAP);
    if (stack) {
      let top = stack.top;
      return Object.fromEntries(Object.keys(SIZES).map((k, i) => {
        const r = { left: stack.left, top, right: stack.right, bottom: top + hs[i] };
        top = r.bottom + GAP;
        return [k, r];
      }));
    }
    const placed = {}, more = [...taken];
    for (const [k, [bw, bh]] of Object.entries(SIZES)) {
      placed[k] = firstFree(vh, side, nearRight, more, bw * su, bh * su);
      if (placed[k]) more.push(placed[k]);
    }
    if (Object.values(placed).every(Boolean) || su === 36) return placed;
  }
  return null;
}
