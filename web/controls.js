// ABOUTME: The game's default keyboard and gamepad layouts as data for the Controls help: what each key or button does, in plain words.
// ABOUTME: Taken from the native mapping (native/wotm_settings.hpp kDefaultKb, kDefaultPad); web/controls.test.mjs fails when they drift apart.
'use strict';

// one row per action the keyboard drives: the native bind name (null for the mouse turning the camera), what it does, the keys by
// their native names (wotm_settings.hpp kKeyNames)
const CONTROLS = [
  { bind: 'STICK_UP', does: 'Move forward', keys: ['W'] },
  { bind: 'STICK_LEFT', does: 'Move left', keys: ['A'] },
  { bind: 'STICK_DOWN', does: 'Move back', keys: ['S'] },
  { bind: 'STICK_RIGHT', does: 'Move right', keys: ['D'] },
  { bind: 'WALK', does: 'Walk slowly (hold)', keys: ['LALT'] },
  { bind: null, does: 'Turn the camera (click the game first)', keys: ['MOUSE'] },
  { bind: 'SQUARE', does: 'Light attack', keys: ['MOUSE_LEFT'] },
  { bind: 'TRIANGLE', does: 'Heavy attack (in menus: back)', keys: ['MOUSE_RIGHT'] },
  { bind: 'CROSS', does: 'Jump (in menus: choose)', keys: ['SPACE'] },
  { bind: 'CIRCLE', does: 'Grab', keys: ['E', 'F'] },
  { bind: 'BLOCK', does: 'Block (hold)', keys: ['LSHIFT'] },
  { bind: 'LOCK', does: 'Lock on to an enemy', keys: ['Q', 'MOUSE_MIDDLE'] },
  { bind: 'TARGET_NEXT', does: 'Next target', keys: ['T', 'WHEEL_DOWN'] },
  { bind: 'TARGET_PREV', does: 'Previous target', keys: ['R', 'WHEEL_UP'] },
  { bind: 'STRAFE_LEFT', does: 'Strafe left (locked on)', keys: ['Z'] },
  { bind: 'STRAFE_RIGHT', does: 'Strafe right (locked on)', keys: ['C'] },
  { bind: 'TRIANGLE_CIRCLE', does: 'Special attack 1', keys: ['1'] },
  { bind: 'CROSS_SQUARE', does: 'Special attack 2', keys: ['2'] },
  { bind: 'SELECT', does: 'Taunt', keys: ['G', 'LCTRL'] },
  { bind: 'START', does: 'Pause and options (Esc closes it; in menus Esc goes back)', keys: ['TAB', 'ENTER'] },
  { bind: 'UP', does: 'Menu up', keys: ['UP'] },
  { bind: 'DOWN', does: 'Menu down', keys: ['DOWN'] },
  { bind: 'LEFT', does: 'Menu left', keys: ['LEFT'] },
  { bind: 'RIGHT', does: 'Menu right', keys: ['RIGHT'] },
];

const KEY_LABELS = {
  ESC: 'Esc', ENTER: 'Enter', TAB: 'Tab', SPACE: 'Space', LSHIFT: 'Left Shift', LCTRL: 'Left Ctrl', LALT: 'Left Alt',
  UP: 'Up arrow', DOWN: 'Down arrow', LEFT: 'Left arrow', RIGHT: 'Right arrow',
  MOUSE: 'Mouse', MOUSE_LEFT: 'Left mouse button', MOUSE_RIGHT: 'Right mouse button', MOUSE_MIDDLE: 'Middle mouse button',
  WHEEL_UP: 'Mouse wheel up', WHEEL_DOWN: 'Mouse wheel down',
};

const keyLabel = (name) => KEY_LABELS[name] ?? name;

// the rows of the card: [what it does, "Key, Key"]
const controlRows = () => CONTROLS.map((c) => [c.does, c.keys.map(keyLabel).join(', ')]);

// The gamepad's default map (native kDefaultPad, the same for every player) for the Controller tab: `binds` are single PS2 buttons and
// `buttons` their places on the pad (kPadButtonNames) in the same order; `chord` is a pair pressed together; `names`, when given, is what
// the row shows as [Xbox, PlayStation] instead of the buttons' names. What each PS2 button does is the game's (control type A) with the
// default options
const PAD_CONTROLS = [
  { names: ['Left stick', 'Left stick'], does: 'Move' },
  { names: ['Right stick', 'Right stick'], does: 'Turn the camera' },
  { binds: ['UP', 'DOWN', 'LEFT', 'RIGHT'], buttons: ['DPAD_UP', 'DPAD_DOWN', 'DPAD_LEFT', 'DPAD_RIGHT'], names: ['D-pad', 'D-pad'], does: 'Move (in menus: pick)' },
  { binds: ['L3'], buttons: ['L3'], does: 'Run: hold and push forward (offline)' },
  { binds: ['SQUARE'], buttons: ['FACE_LEFT'], does: 'Light attack' },
  { binds: ['TRIANGLE'], buttons: ['FACE_UP'], does: 'Heavy attack (in menus: back)' },
  { binds: ['CROSS'], buttons: ['FACE_DOWN'], does: 'Jump (in menus: choose)' },
  { binds: ['CIRCLE'], buttons: ['FACE_RIGHT'], does: 'Grab' },
  { binds: ['R2'], buttons: ['R2'], does: 'Block (hold)' },
  { chord: 'L1_R1', buttons: ['L1', 'R1'], does: 'Lock on to an enemy' },
  { binds: ['L1'], buttons: ['L1'], does: 'Strafe left (locked on)' },
  { binds: ['R1'], buttons: ['R1'], does: 'Strafe right (locked on)' },
  { chord: 'TRIANGLE_CIRCLE', buttons: ['FACE_UP', 'FACE_RIGHT'], does: 'Special attack 1' },
  { chord: 'CROSS_SQUARE', buttons: ['FACE_DOWN', 'FACE_LEFT'], does: 'Special attack 2' },
  { binds: ['SELECT'], buttons: ['BACK'], does: 'Taunt' },
  { binds: ['START'], buttons: ['START'], does: 'Pause and options' },
];
// pad binds the game maps that the tab does not explain: what L2 and R3 do in a fight is not written down yet
const PAD_UNLISTED = ['L2', 'R3'];

// a place on the pad as [Xbox name, PlayStation name]
const PAD_LABELS = {
  FACE_DOWN: ['A', 'Cross'], FACE_RIGHT: ['B', 'Circle'], FACE_LEFT: ['X', 'Square'], FACE_UP: ['Y', 'Triangle'],
  L1: ['LB', 'L1'], R1: ['RB', 'R1'], L2: ['LT', 'L2'], R2: ['RT', 'R2'], L3: ['Left stick click', 'L3'], R3: ['Right stick click', 'R3'],
  BACK: ['View', 'Share or Create'], START: ['Menu', 'Options'],
};

// the rows of the Controller tab: [what it does, Xbox buttons, PlayStation buttons]
const padRows = () => PAD_CONTROLS.map((c) => {
  if (c.names) return [c.does, ...c.names];
  return [c.does, ...[0, 1].map((side) => c.buttons.map((b) => PAD_LABELS[b][side]).join(' + '))];
});

if (typeof module !== 'undefined' && module.exports) module.exports = { CONTROLS, keyLabel, controlRows, PAD_CONTROLS, PAD_UNLISTED, padRows };
else Object.assign(globalThis, { CONTROLS, keyLabel, controlRows, PAD_CONTROLS, padRows });
