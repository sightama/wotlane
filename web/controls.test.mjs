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
  assert.deepEqual(controlRows().find((r) => r[0] === 'Grab'), ['Grab', 'E, F']);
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

test('the face buttons do the same thing on the keyboard and the gamepad', () => {
  const { PAD_CONTROLS } = createRequire(import.meta.url)('./controls.js');
  for (const bind of ['CROSS', 'CIRCLE', 'SQUARE', 'TRIANGLE', 'SELECT']) {
    assert.equal(PAD_CONTROLS.find((c) => c.binds?.includes(bind)).does, CONTROLS.find((c) => c.bind === bind).does, bind);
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
  assert.deepEqual(rows.find((r) => r[0].startsWith('Special attack 1')), [rows.find((r) => r[0].startsWith('Special attack 1'))[0], 'Y + B', 'Triangle + Circle']);
  assert.ok(rows.every((r) => r.length === 3 && r.every((t) => t.length)));
});
