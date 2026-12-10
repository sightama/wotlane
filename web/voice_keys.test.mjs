// ABOUTME: Tests for web/voice_keys.js: the push-to-talk key a player picks (refused when the game or the browser uses it), its label, the
// ABOUTME: controller's talk button, and where the touch talk button sits beside the touch controls. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';
import {
  DEFAULT_TALK_CODE, GAME_PAD_BUTTONS, PAD_BUTTON_NAMES, TOUCH_PAD_ID, gameKeys, isTalkKey, isTalkRelease, padButtonLabel, talkKeyClash, voiceButtonRects, voteRoom, voteRooms, voteStripRoom, padTalkHeld, parsePadButton, parseTalkCode,
  talkKeyLabel, talkKeyProblem,
} from './voice_keys.js';
import { readBinds } from './keybinds.js';

const require = createRequire(import.meta.url);
const { CONTROLS, keyLabel } = require('./controls.js');
globalThis.keyLabel = keyLabel;   // the page loads controls.js as a script: its words are a global there
const { LAYOUT, layoutFor, rectOf, unitFor, zonesFor } = require('./touch.js');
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

// the rectangles the voice buttons must leave free on a phone held sideways, from touch.js itself: every control, the stick's zone (the
// stick floats where the thumb lands) and its resting circle (centred 2.6 units in from its corner, STICK_RADIUS 1.5 units)
function reserved(vw, vh, u, mirror) {
  const controls = layoutFor({ mirror, place: {} }).map((i) => rectOf(i, vw, vh, u));
  const z = zonesFor(mirror, vw, vh).stick;
  const cx = mirror ? vw - 2.6 * u : 2.6 * u, cy = vh - 2.6 * u, r = 1.5 * u;
  return [...controls, { left: z.left, top: z.top, right: z.left + z.width, bottom: z.top + z.height },
    { left: cx - r, top: cy - r, right: cx + r, bottom: cy + r }];
}

test('the touch TALK, MIC and VOICE buttons stay in the face buttons\' third (never the middle third or the stick side), clear of every control and each other, on screen: 568x320 to 932x430, sizes 1.0 to 1.4, either hand', () => {
  for (const [vw, vh] of [[568, 320], [640, 360], [667, 375], [740, 360], [780, 360], [844, 390], [915, 412], [932, 430]]) {
    for (const scale of [1, 1.2, 1.4]) {
      for (const mirror of [false, true]) {
        const u = unitFor(vh, scale, vw);
        const where = `${vw}x${vh} size ${scale}${mirror ? ' left handed' : ''}`;
        const taken = reserved(vw, vh, u, mirror);
        const placed = voiceButtonRects({ vw, vh, u, taken, mirror });
        const rects = ['talk', 'mic', 'menu'].map((k) => placed[k]);
        const row = rects.every((r) => r && r.bottom <= vh / 4);   // the cramped fallback: one row at the top edge
        for (const [i, r] of rects.entries()) {
          assert.ok(r, `${where}: button ${i} placed`);
          assert.ok(r.left >= 0 && r.top >= 0 && r.right <= vw && r.bottom <= vh, `${where}: button ${i} on screen`);
          assert.ok(mirror ? r.right <= vw / 3 : r.left >= vw * 2 / 3, `${where}: button ${i} in the face buttons' third: ${JSON.stringify(r)}`);
          for (const t of taken) assert.ok(!overlaps(r, t), `${where}: button ${i} over ${JSON.stringify(t)}`);
          assert.ok(r.right - r.left >= 44 && r.bottom - r.top >= (row ? 24 : 32), `${where}: button ${i} big enough to press`);
        }
        for (const [p, q] of [[0, 1], [0, 2], [1, 2]]) assert.ok(!overlaps(rects[p], rects[q]), `${where}: buttons ${p} and ${q}`);
      }
    }
  }
  assert.ok(LAYOUT.length > 10);
});

test('the slim row\'s room is as wide as the vote makes it at its narrowest (web/vote_panel.js MIN_STRIP)', () => {
  const room = voteStripRoom(932, 430, [], false);
  assert.equal(room.right - room.left, Number(/const MIN_STRIP = (\d+)/.exec(readFileSync(new URL('./vote_panel.js', import.meta.url), 'utf8'))[1]));
});

test('the voice buttons keep the vote\'s room free where they fit elsewhere, and take it only where nothing else is free', () => {
  for (const [vw, vh] of [[740, 360], [844, 390], [932, 430]]) {
    const u = unitFor(vh, 1, vw), taken = reserved(vw, vh, u, false), room = voteRoom(vw, vh, taken, false);
    assert.ok(room && room.left >= vw * 2 / 3, `${vw}x${vh}: the vote's room in the face buttons' third`);
    const placed = voiceButtonRects({ vw, vh, u, taken, mirror: false, keep: [room] });
    for (const r of Object.values(placed)) assert.ok(r && !overlaps(r, room), `${vw}x${vh}: ${JSON.stringify(r)} in the vote's room ${JSON.stringify(room)}`);
  }
  // where the voice buttons fit beside no full grid, they keep the room of its 32px form (72px tall), else of its slim row at the top
  for (const [vw, vh, scale] of [[640, 360, 1], [640, 360, 1.2], [568, 320, 1], [568, 320, 1.2]]) {
    for (const mirror of [false, true]) {
      const t = reserved(vw, vh, unitFor(vh, scale, vw), mirror);
      const rooms = voteRooms(vw, vh, t, mirror);
      const placed = voiceButtonRects({ vw, vh, u: unitFor(vh, scale, vw), taken: t, mirror, keep: rooms });
      assert.ok(rooms.some((room) => Object.values(placed).every((r) => r && !overlaps(r, room))),
        `${vw}x${vh} size ${scale}${mirror ? ' left handed' : ''}: a vote room left free ${JSON.stringify(placed)}`);
    }
  }
  const vw = 568, vh = 320, u = unitFor(vh, 1.4, vw), taken = reserved(vw, vh, u, false);
  const everything = { left: vw * 2 / 3, top: 0, right: vw, bottom: vh };
  assert.ok(Object.values(voiceButtonRects({ vw, vh, u, taken, mirror: false, keep: [everything] })).every(Boolean), 'no room kept when none is left');
});

test('the voice buttons start at the face buttons\' edge and go where there is room: a control moved onto their place pushes them elsewhere; no room leaves them unplaced', () => {
  const vw = 740, vh = 360, u = unitFor(vh, 1, vw);
  const taken = reserved(vw, vh, u, false);
  const first = voiceButtonRects({ vw, vh, u, taken, mirror: false });
  const mirrored = voiceButtonRects({ vw, vh, u, taken: reserved(vw, vh, u, true), mirror: true });
  // the first column from the outer edge with room: one step nearer that edge has none; a left handed player's is the mirror image
  const nearer = { ...first.talk, left: first.talk.left + 4, right: first.talk.right + 4, bottom: first.menu.bottom };
  const stackFits = (r) => r.right <= vw && !taken.some((t) => overlaps({ left: r.left - 4, top: r.top - 4, right: r.right + 4, bottom: r.bottom + 4 }, t));
  assert.ok(first.talk.left >= vw * 2 / 3 && !stackFits(nearer), `right handed, from the right edge inward: ${JSON.stringify(first)}`);
  assert.ok(Math.abs(mirrored.talk.left - (vw - first.talk.right)) < 1, `left handed, the mirror image: ${JSON.stringify(mirrored)}`);
  const moved = voiceButtonRects({ vw, vh, u, taken: [...taken, first.talk], mirror: false });
  assert.ok(moved.talk && !overlaps(moved.talk, first.talk));
  const full = voiceButtonRects({ vw, vh, u, taken: [{ left: 0, top: 0, right: vw, bottom: vh }], mirror: false });
  assert.deepEqual(full, { talk: null, mic: null, menu: null });
});

const codeOf = (name) => Object.entries({ SPACE: 'Space', LSHIFT: 'ShiftLeft', LCTRL: 'ControlLeft', LALT: 'AltLeft', TAB: 'Tab', ENTER: 'Enter',
  UP: 'ArrowUp', DOWN: 'ArrowDown', LEFT: 'ArrowLeft', RIGHT: 'ArrowRight' }).find(([n]) => n === name)?.[1]
  ?? (/^[A-Z]$/.test(name) ? 'Key' + name : /^\d$/.test(name) ? 'Digit' + name : name);
const readKbLayout = () => /KB_LAYOUT = (\d+)/.exec(readFileSync(new URL('./keybinds.js', import.meta.url), 'utf8'))[1];
