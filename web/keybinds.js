// ABOUTME: Keyboard remapping for the Controls card: browser key events to the game's key names, the KB_<BUTTON> lines of settings.ini,
// ABOUTME: conflicts between buttons and presets. The names and the layout number are the native ones (native/wotm_settings.hpp).
import { setIni, parseIni } from './settings.js';

// kKbLayout: the game applies the KB_ lines of a file only when it says this layout
export const KB_LAYOUT = 5;
// the most keys one button takes (kbPair)
export const MAX_KEYS = 2;

// KeyboardEvent.code (the key's place on the keyboard, not the letter it types) -> the native key name (kKeyNames). F1 to F12 are not
// here: the runtime keeps them (debug menu, free camera, screenshots, fullscreen). Escape cancels the capture
const KEY_NAMES = {
  Space: 'SPACE', Quote: 'APOSTROPHE', Comma: 'COMMA', Minus: 'MINUS', Period: 'PERIOD', Slash: 'SLASH',
  Semicolon: 'SEMICOLON', Equal: 'EQUAL', BracketLeft: 'LBRACKET', Backslash: 'BACKSLASH', BracketRight: 'RBRACKET', Backquote: 'GRAVE',
  Enter: 'ENTER', Tab: 'TAB', Backspace: 'BACKSPACE', Insert: 'INSERT', Delete: 'DELETE',
  ArrowRight: 'RIGHT', ArrowLeft: 'LEFT', ArrowDown: 'DOWN', ArrowUp: 'UP', PageUp: 'PGUP', PageDown: 'PGDN', Home: 'HOME', End: 'END',
  CapsLock: 'CAPSLOCK', NumpadDecimal: 'KPDECIMAL', NumpadDivide: 'KPDIVIDE', NumpadMultiply: 'KPMULTIPLY', NumpadSubtract: 'KPMINUS',
  NumpadAdd: 'KPPLUS', NumpadEnter: 'KPENTER',
  ShiftLeft: 'LSHIFT', ControlLeft: 'LCTRL', AltLeft: 'LALT', ShiftRight: 'RSHIFT', ControlRight: 'RCTRL', AltRight: 'RALT',
};
for (let c = 65; c <= 90; c++) KEY_NAMES['Key' + String.fromCharCode(c)] = String.fromCharCode(c);
for (let d = 0; d <= 9; d++) {
  KEY_NAMES['Digit' + d] = String(d);
  KEY_NAMES['Numpad' + d] = 'KP' + d;
}

// native name -> KeyboardEvent.code, for the names a keyboard has
const CODE_OF = Object.fromEntries(Object.entries(KEY_NAMES).map(([code, name]) => [name, code]));

export const keyNameOfCode = (code) => KEY_NAMES[code] ?? null;
export const codeOfKeyName = (name) => CODE_OF[name] ?? null;
export const allKeyNames = () => Object.values(KEY_NAMES);

// MouseEvent.button (0 left, 1 middle, 2 right, 3 back, 4 forward) -> native name
export const MOUSE_NAMES = ['MOUSE_LEFT', 'MOUSE_MIDDLE', 'MOUSE_RIGHT', 'MOUSE_SIDE', 'MOUSE_EXTRA'];
export const mouseNameOfButton = (button) => MOUSE_NAMES[button] ?? null;
export const wheelNameOfDelta = (deltaY) => (deltaY < 0 ? 'WHEEL_UP' : deltaY > 0 ? 'WHEEL_DOWN' : null);

// What a key reads as on this keyboard: a letter or sign from the Keyboard Map API (`layoutMap`, navigator.keyboard.getLayoutMap(),
// so an AZERTY player sees their own letters), else `baseLabel`'s words ("Left Shift")
export function labelOfKey(name, layoutMap, baseLabel) {
  const typed = layoutMap?.get?.(CODE_OF[name]);
  if (typed && /^\S$/u.test(typed)) return typed.toUpperCase();
  return baseLabel(name);
}

const VALID_NAMES = new Set([...allKeyNames(), ...MOUSE_NAMES, 'WHEEL_UP', 'WHEEL_DOWN', 'ESC']);

// a KB_ line's value as the game's parseKb reads it: the text before the first comma is one key name, the rest (a comma, a space and a
// third key included) the other; a name it does not know is nothing
function parseKeyList(value) {
  const comma = value.indexOf(',');
  const a = VALID_NAMES.has(comma < 0 ? value : value.slice(0, comma)) ? (comma < 0 ? value : value.slice(0, comma)) : null;
  const b = comma >= 0 && VALID_NAMES.has(value.slice(comma + 1)) ? value.slice(comma + 1) : null;
  return [a, b !== a ? b : null].filter(Boolean);
}

// The keys of layout 4 where they differ from today's defaults (native kLayout4DefaultKb): a settings file of layout 3 or 4 was written
// with them. The strafe binds have no key today, so they are not rows of the card, but a migrated file still needs their lines
export const LAYOUT_4_KEYS = {
  CIRCLE: ['E', 'F'], SELECT: ['G', 'LCTRL'], STRAFE_LEFT: ['Z'], STRAFE_RIGHT: ['C'], TARGET_NEXT: ['T', 'WHEEL_DOWN'],
  TARGET_PREV: ['R', 'WHEEL_UP'], TRIANGLE_CIRCLE: ['1'], CROSS_SQUARE: ['2'], WALK: ['LALT'],
};

// the native binds that are on no row and never had a default key (pad buttons the actions above drive); a key a player gave one of them
// in the game's panel is still taken, so the page reads and writes them too
const KEYLESS_BINDS = ['L1', 'R1', 'L2', 'R2', 'L1_R1', 'L3', 'R3'];

// today's default keys of every native bind: the rows of `controls`, the binds that only had keys in layout 4 and the keyless ones
function defaultBinds(controls) {
  const binds = new Map([...KEYLESS_BINDS, ...Object.keys(LAYOUT_4_KEYS)].map((b) => [b, []]));
  for (const c of controls.filter((x) => x.bind)) binds.set(c.bind, [...c.keys]);
  return binds;
}

const sameKeys = (a, b) => a.length === b.length && a.every((k) => b.includes(k));

// A layout 4 file's keys (`binds`) read as the game's migrateKb reads them: a bind the player changed keeps its keys; one still on its
// layout 4 default takes today's default without the keys a changed bind holds, and one left with no key keeps the layout 4 keys no
// other bind holds
function migrateLayout4(binds, defaults) {
  const old = (b) => LAYOUT_4_KEYS[b] ?? defaults.get(b);
  const kept = new Set([...binds].filter(([b, keys]) => !sameKeys(keys, old(b))).map(([b]) => b));
  const next = new Map(binds);
  const heldBy = (b, onlyKept) => new Set([...next].filter(([o]) => o !== b && (!onlyKept || kept.has(o))).flatMap(([, keys]) => keys));
  for (const b of binds.keys()) if (!kept.has(b)) next.set(b, defaults.get(b).filter((k) => !heldBy(b, true).has(k)));
  for (const b of binds.keys()) {
    if (!kept.has(b) && !next.get(b).length && defaults.get(b).length) next.set(b, old(b).filter((k) => !heldBy(b, false).has(k)));
  }
  return next;
}

// The keys of every bind the page writes (the rows of `controls` and the binds that had keys in layout 4) as a Map of native bind name ->
// key names, from settings.ini text, read as the game reads them: the defaults without KB_ lines; a file of layout 3 or 4 moved on to
// today's defaults where the player kept the old ones (layout 3 first moves its two defaults to layout 4's); any other layout is ignored
export function readBinds(text, controls) {
  const file = parseIni(text);
  const layout = parseInt(file.get('KB_LAYOUT') ?? '0', 10);
  const defaults = defaultBinds(controls);
  const line = (b) => file.get('KB_' + b);
  if (layout === KB_LAYOUT) return new Map([...defaults].map(([b, keys]) => [b, line(b) === undefined ? keys : parseKeyList(line(b))]));
  if (layout !== 3 && layout !== 4) return defaults;
  const binds = new Map([...defaults].map(([b, keys]) => [b, line(b) === undefined ? [...(LAYOUT_4_KEYS[b] ?? keys)] : parseKeyList(line(b))]));
  if (layout === 3) {
    if (binds.get('START')?.join() === 'ENTER,ESC') binds.set('START', [...defaults.get('START')]);
    if (binds.get('TARGET_NEXT')?.join() === 'TAB,WHEEL_DOWN') binds.set('TARGET_NEXT', [...LAYOUT_4_KEYS.TARGET_NEXT]);
  }
  return migrateLayout4(binds, defaults);
}

// `text` with the keys of every bind in `binds` written as KB_ lines (and the layout line the game needs to read them); other lines stay
export function writeBinds(text, binds) {
  let next = setIni(text, 'KB_LAYOUT', String(KB_LAYOUT));
  for (const [bind, keys] of binds) next = setIni(next, 'KB_' + bind, keys.join(','));
  return next;
}

// `key` on `bind` in place `slot` (0 or 1; a slot past the last key adds one). A button that had the key swaps it for the key this slot
// held, or loses it when the slot was empty; those buttons are returned as
// `swapped`: [{ bind, gets }] so the card can say so. Returns { binds, swapped }
export function assignKey(binds, bind, slot, key) {
  const given = binds.get(bind)[slot] ?? null;
  const next = new Map([...binds].map(([b, keys]) => [b, [...keys]]));
  const swapped = [];
  let handedOut = false;
  for (const [other, keys] of next) {
    if (other === bind || !keys.includes(key)) continue;
    const gets = !handedOut && given && !keys.includes(given) ? given : null;
    handedOut ||= gets !== null;
    next.set(other, gets ? keys.map((k) => (k === key ? gets : k)) : keys.filter((k) => k !== key));
    swapped.push({ bind: other, gets });
  }
  const rest = binds.get(bind).filter((k, i) => i !== slot && k !== key);   // this button's other key, unless it is `key` itself
  next.set(bind, (slot === 0 ? [key, ...rest] : [...rest, key]).slice(0, MAX_KEYS));
  return { binds: next, swapped };
}

// the key in place `slot` of `bind` taken away
export function clearKey(binds, bind, slot) {
  const next = new Map(binds);
  next.set(bind, binds.get(bind).filter((_, i) => i !== slot));
  return next;
}

// Presets: what changes from the game's defaults (the rows' own keys). Movement and the menu's D-pad swap places in Arrows
export const PRESETS = [
  { id: 'wasd', label: 'WASD and mouse (default)', keys: {} },
  { id: 'arrows', label: 'Arrow keys move', keys: {
    STICK_UP: ['UP'], STICK_LEFT: ['LEFT'], STICK_DOWN: ['DOWN'], STICK_RIGHT: ['RIGHT'],
    UP: ['W'], LEFT: ['A'], DOWN: ['S'], RIGHT: ['D'],
  } },
];

// the binds of `controls` with the preset's keys over the defaults
export function presetBinds(controls, preset) {
  return new Map([...defaultBinds(controls)].map(([b, keys]) => [b, [...(preset.keys[b] ?? keys)]]));
}

// What a bind is called in the card's notices: its row's words, else its action's (`actions`: controls.js ACTIONS), else its pad name
export function bindName(bind, controls, actions) {
  return controls.find((c) => c.bind === bind)?.does ?? actions[bind] ?? bind.replace('_', ' + ');
}
