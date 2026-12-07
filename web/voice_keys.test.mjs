// ABOUTME: Tests for web/voice_keys.js: the push-to-talk key a player picks (refused when the game or the browser uses it), its label, the
// ABOUTME: controller's talk button, and where the touch talk button sits beside the touch controls. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';
import {
  DEFAULT_TALK_CODE, GAME_PAD_BUTTONS, PAD_BUTTON_NAMES, TOUCH_PAD_ID, gameKeys, isTalkKey, isTalkRelease, padButtonLabel, talkKeyClash, menuSpot, micSpot, padTalkHeld, parsePadButton, parseTalkCode, spotRect,
  talkKeyLabel, talkKeyProblem, talkSpot,
} from './voice_keys.js';
import { readBinds } from './keybinds.js';

const require = createRequire(import.meta.url);
const { CONTROLS, keyLabel } = require('./controls.js');
globalThis.keyLabel = keyLabel;   // the page loads controls.js as a script: its words are a global there
const { LAYOUT, SCALE_RANGE, layoutFor, rectOf, unitFor } = require('./touch.js');
const { STD, VIRTUAL_ID } = require('./pads.js');

const defaults = gameKeys(CONTROLS, readBinds('', CONTROLS));

test('the talk key is V unless this browser kept another; a kept key the browser owns falls back to V', () => {
  assert.equal(DEFAULT_TALK_CODE, 'KeyV');
  assert.equal(parseTalkCode(null), 'KeyV');
  assert.equal(parseTalkCode('Backquote'), 'Backquote');
  assert.equal(parseTalkCode('KeyB'), 'KeyB');
  for (const bad of ['', 'Escape', 'F5', 'MetaLeft', 'ControlLeft', 'not a code!', 'x'.repeat(40)]) assert.equal(parseTalkCode(bad), 'KeyV', bad);
});

test('a talk key the game uses by default is refused, and the refusal says what it does in the game', () => {
  assert.equal(talkKeyProblem('KeyV', defaults), '');
  assert.equal(talkKeyProblem('KeyB', defaults), '');
  assert.equal(talkKeyProblem('Backquote', defaults), '');
  assert.match(talkKeyProblem('KeyW', defaults), /^W is Move forward in the game\. Pick another key\.$/);
  assert.match(talkKeyProblem('Space', defaults), /^Space is Jump/);
  assert.match(talkKeyProblem('KeyE', defaults), /^E is Grab/);
  assert.match(talkKeyProblem('ShiftLeft', defaults), /^Left Shift is Block/);
  assert.match(talkKeyProblem('ArrowUp', defaults), /^Up arrow is Menu up/);
  // every default key of every row is refused
  for (const c of CONTROLS.filter((x) => x.bind)) {
    for (const k of c.keys.filter((n) => !n.startsWith('MOUSE') && !n.startsWith('WHEEL'))) assert.notEqual(talkKeyProblem(codeOf(k), defaults), '', k);
  }
});

test('a key the player moved a game button to is refused too, and the default it left is still refused', () => {
  const binds = readBinds('KB_LAYOUT=' + readKbLayout() + '\nKB_CROSS=B\n', CONTROLS);
  const taken = gameKeys(CONTROLS, binds);
  assert.match(talkKeyProblem('KeyB', taken), /^B is Jump/);
  assert.match(talkKeyProblem('Space', taken), /^Space is Jump/);
});

test('keys the browser or the system owns are refused', () => {
  for (const code of ['Escape', 'F1', 'F5', 'F11', 'F12', 'MetaLeft', 'MetaRight', 'ControlRight', 'AltRight', 'OSLeft', 'ContextMenu', 'CapsLock',
    'NumLock', 'PrintScreen', 'Tab', 'Backspace', 'BrowserBack', 'AudioVolumeUp', 'MediaPlayPause', 'Fn']) {
    assert.match(talkKeyProblem(code, new Map()), /belongs to the browser|Pick another key/, code);
  }
});

test('isTalkKey: the chosen key, not while typing in a field, not with a modifier', () => {
  const field = { tagName: 'INPUT' };
  assert.equal(isTalkKey({ code: 'KeyV', target: { tagName: 'CANVAS' } }), true);
  assert.equal(isTalkKey({ code: 'KeyV', target: field }), false);
  assert.equal(isTalkKey({ code: 'KeyV', target: { tagName: 'TEXTAREA' } }), false);
  assert.equal(isTalkKey({ code: 'KeyV', target: { tagName: 'DIV', isContentEditable: true } }), false);
  assert.equal(isTalkKey({ code: 'KeyV', ctrlKey: true, target: {} }), false);
  assert.equal(isTalkKey({ code: 'KeyV', metaKey: true, target: {} }), false);
  assert.equal(isTalkKey({ code: 'KeyB', target: {} }), false);
  assert.equal(isTalkKey({ code: 'KeyB', target: {} }, 'KeyB'), true);
  assert.equal(isTalkKey({ code: 'KeyV', target: {} }, 'KeyB'), false);
});

test('the talk key\'s release always lets go: with a modifier held, in a text field, anywhere', () => {
  assert.equal(isTalkRelease({ code: 'KeyV', target: {} }), true);
  assert.equal(isTalkRelease({ code: 'KeyV', ctrlKey: true, metaKey: true, altKey: true, target: { tagName: 'INPUT' } }), true);
  assert.equal(isTalkRelease({ code: 'KeyV', target: { isContentEditable: true } }), true);
  assert.equal(isTalkRelease({ code: 'KeyB', target: {} }, 'KeyB'), true);
  assert.equal(isTalkRelease({ code: 'KeyV', target: {} }, 'KeyB'), false);
});

test('a game key picked in the Controls card that is the talk key is refused, with where to change the talk key', () => {
  assert.equal(talkKeyClash('B', 'KeyV'), '');
  assert.equal(talkKeyClash('V', 'KeyV'), 'V is your voice chat talk key. Pick another key, or change the talk key in Settings, Voice.');
  assert.match(talkKeyClash('B', 'KeyB'), /^B is your voice chat talk key/);
  assert.equal(talkKeyClash('MOUSE_LEFT', 'KeyV'), '');
});

test('a refused talk key names a game action by its words, also for a bind that has no row (ACTIONS)', () => {
  const taken = gameKeys(CONTROLS, new Map([['L2', ['K']]]), { L2: 'Camera' });
  assert.match(talkKeyProblem('KeyK', taken), /^K is Camera in the game/);
  const bare = gameKeys(CONTROLS, new Map([['NO_ROW', ['K']]]), {});
  assert.match(talkKeyProblem('KeyK', bare), /^K is NO_ROW in the game/);
});

test('a talk key reads as the letter this keyboard prints, else in words', () => {
  assert.equal(talkKeyLabel('KeyV'), 'V');
  assert.equal(talkKeyLabel('Digit7'), '7');
  assert.equal(talkKeyLabel('Backquote'), 'Backquote');
  assert.equal(talkKeyLabel('ShiftLeft'), 'Left Shift');
  assert.equal(talkKeyLabel('ShiftRight'), 'Shift Right');
  assert.equal(talkKeyLabel('IntlBackslash'), 'Intl Backslash');
  assert.equal(talkKeyLabel('KeyV', new Map([['KeyV', 'v']])), 'V');
  assert.equal(talkKeyLabel('KeyQ', new Map([['KeyQ', 'a']])), 'A');   // AZERTY
  assert.equal(talkKeyLabel('Backquote', new Map([['Backquote', '`']])), '`');
});

test('the controller talk button is none by default; a kept one is a standard button number', () => {
  assert.equal(parsePadButton(null), null);
  assert.equal(parsePadButton(''), null);
  assert.equal(parsePadButton('16'), 16);
  assert.equal(parsePadButton('0'), 0);
  for (const bad of ['17', '-1', 'x', '1.5']) assert.equal(parsePadButton(bad), null, bad);
  assert.equal(PAD_BUTTON_NAMES.length, 17);
  assert.equal(padButtonLabel(STD.TRIANGLE), 'Y (Triangle)');
  assert.equal(padButtonLabel(STD.HOME), 'Guide (PS button)');
  assert.equal(padButtonLabel(null), 'None');
});

// native pad button names (kPadButtonNames) -> the standard Gamepad API button
const STD_OF_NATIVE = {
  DPAD_UP: STD.UP, DPAD_RIGHT: STD.RIGHT, DPAD_DOWN: STD.DOWN, DPAD_LEFT: STD.LEFT, FACE_UP: STD.TRIANGLE, FACE_RIGHT: STD.CIRCLE,
  FACE_DOWN: STD.CROSS, FACE_LEFT: STD.SQUARE, L1: STD.L1, L2: STD.L2, R1: STD.R1, R2: STD.R2, BACK: STD.SELECT, GUIDE: STD.HOME,
  START: STD.START, L3: STD.L3, R3: STD.R3,
};

test('the only controller button the game leaves free is the Guide (PS) button, and its label says so', () => {
  const hpp = readFileSync(new URL('../native/wotm_settings.hpp', import.meta.url), 'utf8');
  const names = [...hpp.match(/kPadButtonNames\[18\] = \{([^}]*)\}/)[1].matchAll(/"([A-Z0-9_]*)"/g)].map((m) => m[1]);
  const used = new Set(hpp.match(/kDefaultPad\[kBinds\] = \{([^}]*)\}/)[1].split(',').map(Number).filter(Boolean).map((i) => STD_OF_NATIVE[names[i]]));
  const free = PAD_BUTTON_NAMES.map((_, i) => i).filter((i) => !used.has(i));
  assert.deepEqual(free, [STD.HOME]);
  assert.deepEqual(GAME_PAD_BUTTONS, used);
  assert.equal(padButtonLabel(STD.CROSS, used), 'A (Cross), also a game button');
  assert.equal(padButtonLabel(STD.HOME, used), 'Guide (PS button)');
});

const pad = (id, pressed) => ({ id, buttons: Array.from({ length: 17 }, (_, i) => ({ pressed: pressed.includes(i) })) });

test('the controller talk button is held while any real controller holds it; the touch screen pad never talks', () => {
  assert.equal(padTalkHeld([pad('Xbox', [STD.HOME])], STD.HOME), true);
  assert.equal(padTalkHeld([null, pad('Xbox', [STD.HOME])], STD.HOME), true);
  assert.equal(padTalkHeld([pad('Xbox', [STD.CROSS])], STD.HOME), false);
  assert.equal(TOUCH_PAD_ID, VIRTUAL_ID);
  assert.equal(padTalkHeld([pad(VIRTUAL_ID, [STD.CROSS])], STD.CROSS), false);
  assert.equal(padTalkHeld([pad('Xbox', [STD.HOME])], null), false);
  assert.equal(padTalkHeld(undefined, STD.HOME), false);
  assert.equal(padTalkHeld([{ id: 'short', buttons: [] }], STD.HOME), false);
});

const overlaps = (a, b) => a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;

test('the touch talk, mic and voice menu buttons cover no touch control or each other and stay on screen: phones 360 to 430 tall in landscape, every size, either hand', () => {
  for (const vh of [360, 375, 390, 412, 430]) {
    for (const vw of [640, 667, 740, 780, 844, 915, 932]) {
      for (const scale of [SCALE_RANGE.min, 1, SCALE_RANGE.max]) {
        for (const mirror of [false, true]) {
          const u = unitFor(vh, scale);
          const where = `${vw}x${vh} scale ${scale}${mirror ? ' mirrored' : ''}`;
          const spots = [talkSpot(mirror), micSpot(mirror), menuSpot(mirror)].map((s) => rectOf(s, vw, vh, u));
          for (const [a, b] of [[0, 1], [0, 2], [1, 2]]) assert.ok(!overlaps(spots[a], spots[b]), `${where}: spots ${a} and ${b}`);
          for (const spot of spots) {
            assert.ok(spot.left >= 0 && spot.top >= 0 && spot.right <= vw && spot.bottom <= vh, where);
            for (const item of layoutFor({ mirror, place: {} })) assert.ok(!overlaps(spot, rectOf(item, vw, vh, u)), `${where}: ${item.id}`);
            if (scale >= 1) assert.ok(spot.right - spot.left >= 44 && spot.bottom - spot.top >= 32, `${where}: big enough to press`);
          }
        }
      }
    }
  }
  assert.ok(LAYOUT.length > 10);
});

test('spotRect places a spot in pixels exactly as the touch controls place theirs (touch.js rectOf)', () => {
  for (const mirror of [false, true]) {
    for (const spot of [talkSpot(mirror), micSpot(mirror)]) {
      const r = rectOf(spot, 800, 380, 41.8);
      const want = { left: r.left, top: r.top, width: r.right - r.left, height: r.bottom - r.top };
      for (const [k, v] of Object.entries(spotRect(spot, 800, 41.8))) assert.ok(Math.abs(v - want[k]) < 1e-9, k);
    }
  }
});

const codeOf = (name) => Object.entries({ SPACE: 'Space', LSHIFT: 'ShiftLeft', LCTRL: 'ControlLeft', LALT: 'AltLeft', TAB: 'Tab', ENTER: 'Enter',
  UP: 'ArrowUp', DOWN: 'ArrowDown', LEFT: 'ArrowLeft', RIGHT: 'ArrowRight' }).find(([n]) => n === name)?.[1]
  ?? (/^[A-Z]$/.test(name) ? 'Key' + name : /^\d$/.test(name) ? 'Digit' + name : name);
const readKbLayout = () => /KB_LAYOUT = (\d+)/.exec(readFileSync(new URL('./keybinds.js', import.meta.url), 'utf8'))[1];
