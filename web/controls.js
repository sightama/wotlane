// ABOUTME: The game's default keyboard and gamepad layouts as data for the Controls help: what each key or button does, in plain words.
// ABOUTME: Taken from the native mapping (native/wotm_settings.hpp kDefaultKb, kDefaultPad); web/controls.test.mjs fails when they drift apart.
'use strict';

// What each game action does, in plain words: one text for the keyboard, the controller and the touch buttons. The keys are the native
// bind names (wotm_settings.hpp kBindNames) where the action has one, with the game's default options (control type A, Lock-on Off)
const ACTIONS = {
  MOVE: 'Move', CAMERA: 'Turn the camera', MENU: 'Move (in menus: pick)', RUN: 'Run: hold and push forward (offline)',
  SQUARE: 'Light attack', TRIANGLE: 'Heavy attack (in menus: back)', CROSS: 'Jump (in menus: choose)', CIRCLE: 'Grab',
  BLOCK: 'Block (hold)', LOCK: 'Lock on to an enemy (hold)', STRAFE_LEFT: 'Strafe left', STRAFE_RIGHT: 'Strafe right',
  TRIANGLE_CIRCLE: 'Special attack 1', CROSS_SQUARE: 'Special attack 2', SELECT: 'Taunt', START: 'Pause and options',
  L2: 'Camera (the original game\'s button)',
};

// one row per action the keyboard drives: the native bind name (null for the mouse turning the camera), what it does, the keys by
// their native names (wotm_settings.hpp kKeyNames)
const CONTROLS = [
  { bind: 'STICK_UP', does: 'Move forward', keys: ['W'] },
  { bind: 'STICK_LEFT', does: 'Move left', keys: ['A'] },
  { bind: 'STICK_DOWN', does: 'Move back', keys: ['S'] },
  { bind: 'STICK_RIGHT', does: 'Move right', keys: ['D'] },
  { bind: 'WALK', does: 'Walk slowly (hold)', keys: ['C'] },
  { bind: null, does: `${ACTIONS.CAMERA} (click the game first)`, keys: ['MOUSE'] },
  { bind: 'SQUARE', does: ACTIONS.SQUARE, keys: ['MOUSE_LEFT'] },
  { bind: 'TRIANGLE', does: ACTIONS.TRIANGLE, keys: ['MOUSE_RIGHT'] },
  { bind: 'CROSS', does: ACTIONS.CROSS, keys: ['SPACE'] },
  { bind: 'CIRCLE', does: ACTIONS.CIRCLE, keys: ['E'] },
  { bind: 'BLOCK', does: ACTIONS.BLOCK, keys: ['LSHIFT'] },
  { bind: 'LOCK', does: ACTIONS.LOCK, keys: ['Q', 'MOUSE_MIDDLE'] },
  { bind: 'TARGET_NEXT', does: 'Next target', keys: ['WHEEL_DOWN'] },
  { bind: 'TARGET_PREV', does: 'Previous target', keys: ['WHEEL_UP'] },
  { bind: null, does: 'Strafe around the enemy (while locked on)', keys: ['A', 'D'] },
  { bind: 'TRIANGLE_CIRCLE', does: ACTIONS.TRIANGLE_CIRCLE, keys: ['R'] },
  { bind: 'CROSS_SQUARE', does: ACTIONS.CROSS_SQUARE, keys: ['F'] },
  { bind: 'SELECT', does: ACTIONS.SELECT, keys: ['G'] },
  { bind: 'START', does: `${ACTIONS.START} (Esc closes it; in menus Esc goes back)`, keys: ['TAB', 'ENTER'] },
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
// the row shows as [Xbox, PlayStation] instead of the buttons' names; `action` is what it does (ACTIONS)
const PAD_CONTROLS = [
  { names: ['Left stick', 'Left stick'], action: 'MOVE' },
  { names: ['Right stick', 'Right stick'], action: 'CAMERA' },
  { binds: ['UP', 'DOWN', 'LEFT', 'RIGHT'], buttons: ['DPAD_UP', 'DPAD_DOWN', 'DPAD_LEFT', 'DPAD_RIGHT'], names: ['D-pad', 'D-pad'], action: 'MENU' },
  { binds: ['L3'], buttons: ['L3'], action: 'RUN' },
  { binds: ['SQUARE'], buttons: ['FACE_LEFT'], action: 'SQUARE' },
  { binds: ['TRIANGLE'], buttons: ['FACE_UP'], action: 'TRIANGLE' },
  { binds: ['CROSS'], buttons: ['FACE_DOWN'], action: 'CROSS' },
  { binds: ['CIRCLE'], buttons: ['FACE_RIGHT'], action: 'CIRCLE' },
  { binds: ['R2'], buttons: ['R2'], action: 'BLOCK' },
  { chord: 'L1_R1', buttons: ['L1', 'R1'], action: 'LOCK' },
  { binds: ['L1'], buttons: ['L1'], action: 'STRAFE_LEFT' },
  { binds: ['R1'], buttons: ['R1'], action: 'STRAFE_RIGHT' },
  { chord: 'TRIANGLE_CIRCLE', buttons: ['FACE_UP', 'FACE_RIGHT'], action: 'TRIANGLE_CIRCLE' },
  { chord: 'CROSS_SQUARE', buttons: ['FACE_DOWN', 'FACE_LEFT'], action: 'CROSS_SQUARE' },
  { binds: ['L2'], buttons: ['L2'], action: 'L2' },
  { binds: ['SELECT'], buttons: ['BACK'], action: 'SELECT' },
  { binds: ['START'], buttons: ['START'], action: 'START' },
];
// pad binds the game maps that the tab does not explain: R3 may be the climb button (docs/investigacoes/2026-12-04/grow-cap), unchecked
const PAD_UNLISTED = ['R3'];

// a place on the pad as [Xbox name, PlayStation name]
const PAD_LABELS = {
  FACE_DOWN: ['A', 'Cross'], FACE_RIGHT: ['B', 'Circle'], FACE_LEFT: ['X', 'Square'], FACE_UP: ['Y', 'Triangle'],
  L1: ['LB', 'L1'], R1: ['RB', 'R1'], L2: ['LT', 'L2'], R2: ['RT', 'R2'], L3: ['Left stick click', 'L3'], R3: ['Right stick click', 'R3'],
  BACK: ['View', 'Share or Create'], START: ['Menu', 'Options'],
};

// the rows of the Controller tab: [what it does, Xbox buttons, PlayStation buttons]
const padRows = () => PAD_CONTROLS.map((c) => {
  if (c.names) return [ACTIONS[c.action], ...c.names];
  return [ACTIONS[c.action], ...[0, 1].map((side) => c.buttons.map((b) => PAD_LABELS[b][side]).join(' + '))];
});

// Voice chat's controls for each way to play, with this browser's talk key and controller button as words (web/voice_ui.js): rows of
// [what it does, how]. TALK and MIC are the touch buttons the page shows while voice chat is on
const voiceRows = ({ key = 'V', pad = 'None (pick one in Settings, Voice)' } = {}) => ({
  keys: [
    ['Talk in voice chat (hold)', key],
    ['Mute or unmute your microphone', 'Mic button at the bottom left of the game (Esc frees the mouse to click it)'],
    ['Push to talk or open mic (always on)', 'Settings, Voice, or the voice line in the lobby'],
    ['Voice chat menu: on or off, push to talk or open mic, mute, hide', 'Voice button at the bottom left of the game (Esc frees the mouse to click it)'],
  ],
  pad: [['Talk in voice chat (hold)', pad]],
  touch: [
    ['Talk in voice chat (hold)', 'TALK button beside the stick\'s half of the screen (never on it)'], ['Mute or unmute your microphone', 'MIC button under TALK'],
    ['Voice chat menu: on or off, push to talk or open mic, mute, hide', 'VOICE button under MIC'],
  ],
});

if (typeof module !== 'undefined' && module.exports) module.exports = { ACTIONS, CONTROLS, keyLabel, controlRows, PAD_CONTROLS, PAD_UNLISTED, padRows, voiceRows };
else Object.assign(globalThis, { ACTIONS, CONTROLS, keyLabel, controlRows, PAD_CONTROLS, padRows, voiceRows });
