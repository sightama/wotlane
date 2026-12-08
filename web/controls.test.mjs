// ABOUTME: Tests for web/controls.js: the Controls help lists exactly the keys and gamepad buttons the native layer maps by default (read
// ABOUTME: from native/wotm_settings.hpp), so a key or button added or changed there fails here. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';

const { CONTROLS, keyLabel, controlRows } = createRequire(import.meta.url)('./controls.js');
const settings = readFileSync(new URL('../native/wotm_settings.hpp', import.meta.url), 'utf8');

// raylib key code -> the native key name (kKeyNames)
const keyNames = new Map([...settings.matchAll(/\{(\d+), "([A-Z0-9_]+)"\}/g)].map((m) => [Number(m[1]), m[2]]));
// the PS2 bind names, in the order of the Bind enum
const bindNames = [...settings.match(/kBindNames\[kBinds\] = \{([^}]*)\}/)[1].matchAll(/"([A-Z0-9_]+)"/g)].map((m) => m[1]);
// the default keys of each bind: kbPair(a, b) or 0, in the same order
const defaults = (() => {
  const body = settings.match(/kDefaultKb\[kBinds\] = \{([^;]*)\};/)[1].replace(/\/\/[^\n]*/g, '');
  return [...body.matchAll(/kbPair\((\d+)(?:,\s*(\d+))?\)|(?<![\w(])0(?![\w)])/g)].map((m) => (m[1] ? [m[1], m[2]].filter(Boolean).map(Number) : []));
})();

test('the native bind names and default keys line up', () => {
  assert.equal(defaults.length, bindNames.length);
  assert.ok(bindNames.length >= 30);
});

test('every PS2 button the keyboard drives by default has a row with exactly its keys', () => {
  for (const [i, name] of bindNames.entries()) {
    const native = defaults[i].map((code) => keyNames.get(code) ?? (code === 1000 ? 'MOUSE_LEFT' : `code ${code}`));
    const row = CONTROLS.find((c) => c.bind === name);
    if (!native.length) {
      assert.equal(row, undefined, `${name} has no default key but is listed`);
      continue;
    }
    assert.ok(row, `${name} (${native.join(', ')}) is missing from the Controls card`);
    assert.deepEqual([...row.keys].sort(), [...native].sort(), `${name}`);
  }
});

test('each bind is listed once and every row says what it does', () => {
  const binds = CONTROLS.map((c) => c.bind).filter(Boolean);
  assert.equal(new Set(binds).size, binds.length);
  for (const c of CONTROLS) assert.ok(c.does.length > 3 && c.keys.length, JSON.stringify(c));
});

test('keys read as words and rows are [what it does, keys]', () => {
  assert.equal(keyLabel('SPACE'), 'Space');
  assert.equal(keyLabel('W'), 'W');
  assert.equal(keyLabel('MOUSE_MIDDLE'), 'Middle mouse button');
  assert.deepEqual(controlRows().find((r) => r[0] === 'Jump (in menus: choose)'), ['Jump (in menus: choose)', 'Space']);
  assert.deepEqual(controlRows().find((r) => r[0] === 'Grab'), ['Grab', 'E']);
});

// the default gamepad button of each bind (kDefaultPad, raylib GamepadButton by place) and the PS2 button bits of each bind (kBindMask)
const padDefaults = settings.match(/kDefaultPad\[kBinds\] = \{([^}]*)\}/)[1].split(',').map((s) => Number(s.trim()));
const padNames = [...settings.match(/kPadButtonNames\[18\] = \{([^}]*)\}/)[1].matchAll(/"([A-Z0-9_]*)"/g)].map((m) => m[1]);
const masks = settings.match(/kBindMask\[kBinds\] = \{([^}]*)\}/)[1].split(',').map((s) => Number(s.trim()));
const padOf = (bind) => padNames[padDefaults[bindNames.indexOf(bind)]];
// the single PS2 buttons whose bits make up a chord bind (TRIANGLE_CIRCLE: TRIANGLE and CIRCLE)
const partsOf = (bind) => {
  const m = masks[bindNames.indexOf(bind)];
  return bindNames.filter((b, i) => padDefaults[i] && masks[i] && (m & masks[i]) === masks[i] && masks[i] !== m);
};

test('every gamepad button the game maps by default has a Controller row on its place on the pad', () => {
  const { PAD_CONTROLS, PAD_UNLISTED } = createRequire(import.meta.url)('./controls.js');
  assert.equal(padDefaults.length, bindNames.length);
  for (const [i, name] of bindNames.entries()) {
    if (!padDefaults[i] || PAD_UNLISTED.includes(name)) continue;
    const row = PAD_CONTROLS.find((c) => c.binds?.includes(name));
    assert.ok(row, `${name} (${padNames[padDefaults[i]]}) is missing from the Controller rows`);
    assert.equal(row.buttons[row.binds.indexOf(name)], padNames[padDefaults[i]], name);
  }
});

test('the Controller rows of button pairs press the places of the pair\'s buttons', () => {
  const { PAD_CONTROLS } = createRequire(import.meta.url)('./controls.js');
  const chords = PAD_CONTROLS.filter((c) => c.chord);
  assert.deepEqual(chords.map((c) => c.chord).sort(), ['CROSS_SQUARE', 'L1_R1', 'TRIANGLE_CIRCLE']);
  for (const row of chords) assert.deepEqual([...row.buttons].sort(), partsOf(row.chord).map(padOf).sort(), row.chord);
});

// What the keyboard-only binds press on the PS2 pad with Lock-on Off (wotm_pad.inc keyboard(): `act |= toggle ? <on> : <off>`): the
// game action each of those PS2 buttons does on a controller
const padInc = readFileSync(new URL('../native/runtime/wotm_pad.inc', import.meta.url), 'utf8');
const ENUM_TO_BIND = { BLock: 'LOCK', BBlock: 'BLOCK', BStrafeL: 'STRAFE_LEFT', BStrafeR: 'STRAFE_RIGHT' };
const keyboardOnly = [...padInc.matchAll(/if \(down\(st::(B\w+)\)\) act \|= toggle \? [^:]+ : ([^;]+);/g)]
  .map((m) => [ENUM_TO_BIND[m[1]], [...m[2].matchAll(/k(L1|R1|L2|R2)/g)].map((k) => k[1]).sort()]);

test('a controller row does the action of the PS2 buttons it presses', () => {
  const { ACTIONS, PAD_CONTROLS } = createRequire(import.meta.url)('./controls.js');
  assert.deepEqual(keyboardOnly.map(([bind]) => bind).sort(), ['BLOCK', 'LOCK', 'STRAFE_LEFT', 'STRAFE_RIGHT']);
  for (const row of PAD_CONTROLS) {
    assert.ok(ACTIONS[row.action], `${row.action} has words`);
    const pressed = (row.chord ? partsOf(row.chord) : row.binds ?? []).slice().sort();
    const byKeyboard = keyboardOnly.find(([, buttons]) => buttons.join() === pressed.join());
    if (byKeyboard) assert.equal(row.action, byKeyboard[0], `${pressed.join('+')} does what the keyboard's ${byKeyboard[0]} does`);
    else if (row.chord) assert.equal(row.action, row.chord);
    else if (row.binds?.length === 1 && ['CROSS', 'CIRCLE', 'SQUARE', 'TRIANGLE', 'SELECT', 'START', 'L2'].includes(row.binds[0])) assert.equal(row.action, row.binds[0]);
  }
  assert.deepEqual(PAD_CONTROLS.filter((c) => c.binds?.length === 1).map((c) => [c.binds[0], c.action]).filter(([b]) => ['R2', 'L1', 'R1', 'L3'].includes(b)),
    [['L3', 'RUN'], ['R2', 'BLOCK'], ['L1', 'STRAFE_LEFT'], ['R1', 'STRAFE_RIGHT']]);
});

test('the keyboard rows say the same words as the action they press', () => {
  const { ACTIONS } = createRequire(import.meta.url)('./controls.js');
  for (const c of CONTROLS.filter((r) => ACTIONS[r.bind])) assert.ok(c.does.startsWith(ACTIONS[c.bind]), `${c.bind}: ${c.does}`);
});

test('every place on the pad has its Xbox and PlayStation name', () => {
  const { padRows, PAD_CONTROLS } = createRequire(import.meta.url)('./controls.js');
  const names = {
    FACE_DOWN: ['A', 'Cross'], FACE_RIGHT: ['B', 'Circle'], FACE_LEFT: ['X', 'Square'], FACE_UP: ['Y', 'Triangle'],
    L1: ['LB', 'L1'], R1: ['RB', 'R1'], L2: ['LT', 'L2'], R2: ['RT', 'R2'], L3: ['Left stick click', 'L3'],
    BACK: ['View', 'Share or Create'], START: ['Menu', 'Options'],
  };
  const rows = padRows();
  for (const [i, row] of PAD_CONTROLS.entries()) {
    if (row.names) continue;
    assert.deepEqual(rows[i].slice(1), [0, 1].map((side) => row.buttons.map((b) => names[b][side]).join(' + ')), row.action);
  }
});

test('the binds the Controller tab leaves out are pad binds the game maps', () => {
  const { PAD_UNLISTED } = createRequire(import.meta.url)('./controls.js');
  for (const name of PAD_UNLISTED) assert.ok(padDefaults[bindNames.indexOf(name)], name);
});

test('Controller rows read as [what it does, Xbox buttons, PlayStation buttons]', () => {
  const { padRows } = createRequire(import.meta.url)('./controls.js');
  const rows = padRows();
  assert.deepEqual(rows.find((r) => r[0] === 'Jump (in menus: choose)'), ['Jump (in menus: choose)', 'A', 'Cross']);
  assert.deepEqual(rows.find((r) => r[0] === 'Block (hold)'), ['Block (hold)', 'RT', 'R2']);
  assert.deepEqual(rows.find((r) => r[0] === 'Special attack 1'), ['Special attack 1', 'Y + B', 'Triangle + Circle']);
  assert.ok(rows.every((r) => r.length === 3 && r.every((t) => t.length)));
});

test('each touch button says the words of the controller buttons it presses', () => {
  const { ACTIONS, PAD_CONTROLS } = createRequire(import.meta.url)('./controls.js');
  const { LAYOUT } = createRequire(import.meta.url)('./touch.js');
  const { STD } = createRequire(import.meta.url)('./pads.js');
  const place = { CROSS: 'FACE_DOWN', CIRCLE: 'FACE_RIGHT', SQUARE: 'FACE_LEFT', TRIANGLE: 'FACE_UP', SELECT: 'BACK', START: 'START', L1: 'L1', R1: 'R1', L2: 'L2', R2: 'R2' };
  const stdName = Object.fromEntries(Object.entries(STD).map(([n, i]) => [i, n]));
  for (const b of LAYOUT.filter((x) => x.press.length)) {
    const buttons = b.press.map((i) => place[stdName[i]]).sort().join();
    const row = PAD_CONTROLS.find((c) => c.buttons && [...c.buttons].sort().join() === buttons);
    assert.ok(row, `${b.id} presses ${buttons}, a controller row`);
    assert.ok(b.does.startsWith(ACTIONS[row.action]), `${b.id}: "${b.does}" should start with "${ACTIONS[row.action]}"`);
  }
});

test('no default key is one the browser keeps for itself (Ctrl, Alt, Super, Esc, F1 to F12)', () => {
  for (const c of CONTROLS) for (const k of c.keys) assert.doesNotMatch(k, /^(L|R)?(CTRL|ALT|SUPER)$|^ESC$|^F\d+$/, `${c.does}: ${k}`);
});

test('the strafe row names the keys that move left and right', () => {
  const strafe = CONTROLS.find((c) => /^Strafe/.test(c.does));
  const keysOf = (bind) => CONTROLS.find((c) => c.bind === bind).keys;
  assert.deepEqual(strafe.keys, [...keysOf('STICK_LEFT'), ...keysOf('STICK_RIGHT')]);
});

test('the Voice rows show this browser\'s talk key and controller button, and name the buttons the page shows', () => {
  const { voiceRows } = createRequire(import.meta.url)('./controls.js');
  const html = readFileSync(new URL('./index.html', import.meta.url), 'utf8');
  const d = voiceRows();
  assert.deepEqual(d.keys[0], ['Talk in voice chat (hold)', 'V']);
  assert.deepEqual(d.pad[0], ['Talk in voice chat (hold)', 'None (pick one in Settings, Voice)']);
  const mine = voiceRows({ key: 'B', pad: 'Guide (PS button)' });
  assert.deepEqual(mine.keys[0], ['Talk in voice chat (hold)', 'B']);
  assert.deepEqual(mine.pad[0], ['Talk in voice chat (hold)', 'Guide (PS button)']);
  for (const group of ['keys', 'pad', 'touch']) {
    for (const [does, how] of d[group]) assert.ok(does.length > 3 && how.length > 0, `${group}: ${does}`);
  }
  assert.match(d.touch[0][1], /TALK/);
  assert.match(html, /<button id="voiceTalk"[^>]*>TALK<\/button>/);
  assert.match(d.touch[1][1], /MIC/);
  assert.match(html, /<button id="voiceMic"[^>]*>/);
  assert.deepEqual(d.keys.find((r) => /menu/.test(r[0])), ['Voice chat menu: on or off, push to talk or open mic, mute, hide', 'Voice button at the bottom left of the game (Esc frees the mouse to click it)']);
  assert.deepEqual(d.touch.find((r) => /menu/.test(r[0])), ['Voice chat menu: on or off, push to talk or open mic, mute, hide', 'VOICE button under MIC']);
  assert.deepEqual(d.touch[0], ['Talk in voice chat (hold)', 'TALK button beside the stick\'s half of the screen (never on it)']);
  assert.match(html, /<button id="voiceMenu"[^>]*>Voice<\/button>/);
});
