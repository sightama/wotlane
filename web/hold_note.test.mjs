// ABOUTME: Tests for web/hold_note.js: the HOLD line (who holds an online match back, and whether it looks like their connection or their
// ABOUTME: device) and the note the page draws from it. Presentation only: it reads a line and writes text. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { parseHold, holdNote, mountHold } from './hold_note.js';
import { parseLine } from './lobby.js';

test('parseHold reads who holds the match back and the cause, and "-" as nobody', () => {
  assert.deepEqual(parseHold(parseLine('HOLD QZXW 2 device')), { code: 'QZXW', slot: 2, cause: 'device' });
  assert.deepEqual(parseHold(parseLine('HOLD QZXW 0 connection')), { code: 'QZXW', slot: 0, cause: 'connection' });
  assert.deepEqual(parseHold(parseLine('HOLD QZXW -')), { code: 'QZXW', slot: null, cause: null });
});

test('parseHold treats a line it does not understand as nobody', () => {
  assert.equal(parseHold(parseLine('HOLD QZXW 2 sunspots')).slot, null);
  assert.equal(parseHold(parseLine('HOLD QZXW x device')).slot, null);
  assert.equal(parseHold(parseLine('HOLD QZXW -1 device')).slot, null);
  assert.equal(parseHold(parseLine('HOLD')).slot, null);
});

test('holdNote names another player and what it looks like', () => {
  const names = ['Ana', 'Bia', 'Caio'];
  const device = holdNote({ slot: 1, cause: 'device' }, names, 0);
  assert.equal(device.headline, 'Bia holds the match back');
  assert.match(device.detail, /device/);
  assert.match(device.detail, /game fps/);
  const connection = holdNote({ slot: 2, cause: 'connection' }, names, 0);
  assert.equal(connection.headline, 'Caio holds the match back');
  assert.match(connection.detail, /connection/);
  assert.match(connection.detail, /ping/);
});

test('holdNote speaks to you when you are the one', () => {
  const n = holdNote({ slot: 0, cause: 'device' }, ['Ana', 'Bia'], 0);
  assert.equal(n.headline, 'You hold the match back');
  assert.match(n.detail, /your device/);
  assert.equal(n.you, true);
});

test('holdNote says it only looks like the cause, and never claims it as fact', () => {
  for (const cause of ['device', 'connection']) assert.match(holdNote({ slot: 1, cause }, ['A', 'B'], 0).detail, /^looks like/);
});

test('holdNote has nothing to say for nobody or a slot the match has no name for', () => {
  assert.equal(holdNote({ slot: null, cause: null }, ['Ana'], 0), null);
  assert.equal(holdNote({ slot: 5, cause: 'device' }, ['Ana', 'Bia'], 0), null);
});

test('holdNote uses no dashes in what it says', () => {
  for (const cause of ['device', 'connection']) for (const you of [0, 1]) {
    const n = holdNote({ slot: 0, cause }, ['Ana', 'Bia'], you);
    assert.doesNotMatch(`${n.headline} ${n.detail}`, /[–—]/);
  }
});

// a stand-in for the note's element
const fakeEl = () => {
  const on = new Set();
  return { hidden: true, textContent: '', classList: { toggle: (c, force) => (force ? on.add(c) : on.delete(c)), contains: (c) => on.has(c) } };
};
const fakeDoc = () => {
  const els = { hold: fakeEl(), holdHead: fakeEl(), holdDetail: fakeEl() };
  return { els, doc: { getElementById: (id) => els[id] } };
};

test('mountHold shows the note on a HOLD and hides it when it clears', () => {
  const { els, doc } = fakeDoc();
  const hold = mountHold({ doc, names: ['Ana', 'Bia'], you: 0 });
  assert.equal(els.hold.hidden, true);
  hold.show({ slot: 1, cause: 'connection' });
  assert.equal(els.hold.hidden, false);
  assert.equal(els.holdHead.textContent, 'Bia holds the match back');
  assert.match(els.holdDetail.textContent, /connection/);
  hold.show({ slot: 0, cause: 'device' });
  assert.equal(els.holdHead.textContent, 'You hold the match back');
  assert.equal(els.hold.classList.contains('you'), true);
  hold.show({ slot: null, cause: null });
  assert.equal(els.hold.hidden, true);
});

test('mountHold ignores a bad line without throwing and keeps what it showed off the screen', () => {
  const { els, doc } = fakeDoc();
  const hold = mountHold({ doc, names: ['Ana', 'Bia'], you: 0 });
  hold.show({ slot: 9, cause: 'device' });
  assert.equal(els.hold.hidden, true);
  hold.show(undefined);
  assert.equal(els.hold.hidden, true);
});

test('holdNote takes only the two causes the server sends, not names that every object has', () => {
  for (const cause of ['toString', 'constructor', '__proto__', 'hasOwnProperty']) assert.equal(holdNote({ slot: 0, cause }, ['Ana'], 0), null);
});

test('mountHold drops the "you" look when the note moves from you to another player', () => {
  const { els, doc } = fakeDoc();
  const hold = mountHold({ doc, names: ['Ana', 'Bia'], you: 0 });
  hold.show({ slot: 0, cause: 'device' });
  assert.equal(els.hold.classList.contains('you'), true);
  hold.show({ slot: 1, cause: 'device' });
  assert.equal(els.hold.classList.contains('you'), false);
});
