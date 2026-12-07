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

// The touch talk button, placed as a web/touch.js LAYOUT item: under the left shoulder buttons, right of LOCK, clear of every control on
// a phone held sideways; on the right for a left handed player (touch.js mirrors the rest)
export function talkSpot(mirror) {
  return { anchor: mirror ? 'tr' : 'tl', x: 4.1, y: 2.3, w: 1.5, h: 1.0 };
}

// the touch button that mutes the microphone, under the talk button
export function micSpot(mirror) {
  return { anchor: mirror ? 'tr' : 'tl', x: 4.1, y: 3.5, w: 1.5, h: 0.9 };
}

// a spot's place in pixels on a screen `vw` by `vh` with the touch controls' unit `u`: left, top, width and height, at least 44 px each way
// and kept on screen, as the touch controls place theirs (touch.js rectOf, TOUCH_MIN)
export function spotRect(spot, vw, vh, u) {
  const w = Math.max(44, spot.w * u), h = Math.max(44, spot.h * u);
  const at = (c, size, screen) => Math.min(screen - size / 2, Math.max(size / 2, c));
  const cx = at(spot.anchor === 'tl' ? spot.x * u : vw - spot.x * u, w, vw), cy = at(spot.y * u, h, vh);
  return { left: cx - w / 2, top: cy - h / 2, width: w, height: h };
}
