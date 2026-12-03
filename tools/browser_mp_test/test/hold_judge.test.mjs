// ABOUTME: Tests for lib/hold_judge.mjs: the verdict of the slow_note.mjs cases on the notes two pages showed. Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { judge } from '../lib/hold_judge.mjs';

const note = (head, detail, you = false) => ({ head, detail, you });
const other = (n, cause) => note(`P${n} holds the match back`, `looks like their ${cause} (x)`);
const self = (cause) => note('You hold the match back', `looks like your ${cause} (x)`, true);
const ev = (s, n) => ({ s, note: n });

test('a fair match must show nothing on either page', () => {
  assert.deepEqual(judge({ slow: null }, [[], []]), []);
  assert.equal(judge({ slow: null }, [[ev(20, other(2, 'device'))], []]).length, 1);
  assert.equal(judge({ slow: null }, [[], [ev(20, self('device'))]]).length, 1);
});

test('a slow member must be named by the other page and by itself, every time, with the right cause', () => {
  const ok = [[ev(15, other(2, 'device'))], [ev(16, self('device'))]];
  assert.deepEqual(judge({ slow: 1, cause: 'device' }, ok), []);
  assert.equal(judge({ slow: 1, cause: 'device' }, [[], [ev(16, self('device'))]]).length, 1);   // the observer saw nothing
  assert.equal(judge({ slow: 1, cause: 'device' }, [[ev(15, other(2, 'device'))], []]).length, 1);   // the member saw nothing
});

test('a later flip to the wrong cause or the wrong member fails even after a right first note', () => {
  const flipped = [[ev(15, other(2, 'device')), ev(50, other(2, 'connection'))], [ev(16, self('device'))]];
  assert.equal(judge({ slow: 1, cause: 'device' }, flipped).length, 1);
  const wrongMember = [[ev(15, other(2, 'device')), ev(30, null), ev(40, other(1, 'device'))], [ev(16, self('device'))]];
  assert.equal(judge({ slow: 1, cause: 'device' }, wrongMember).length, 1);
});

test('the slow member can be the first one: the second page is the observer', () => {
  assert.deepEqual(judge({ slow: 0, cause: 'device' }, [[ev(16, self('device'))], [ev(15, other(1, 'device'))]]), []);
});

test('mustHide wants the observer\'s note to go again after it showed', () => {
  const always = [[ev(15, other(2, 'connection'))], [ev(16, self('connection'))]];
  assert.equal(judge({ slow: 1, cause: 'connection', mustHide: true }, always).length, 2);   // neither page's note went again
  const hides = [[ev(15, other(2, 'connection')), ev(22, null), ev(26, other(2, 'connection'))], [ev(16, self('connection')), ev(22, null), ev(27, self('connection'))]];
  assert.deepEqual(judge({ slow: 1, cause: 'connection', mustHide: true }, hides), []);
});

test('mustHide wants the slow member\'s own note to go again too, so a note stuck on its page fails', () => {
  const stuckSelf = [[ev(15, other(2, 'connection')), ev(22, null), ev(26, other(2, 'connection'))], [ev(16, self('connection'))]];
  assert.equal(judge({ slow: 1, cause: 'connection', mustHide: true }, stuckSelf).length, 1);
  const both = [[ev(15, other(2, 'connection')), ev(22, null)], [ev(16, self('connection')), ev(22, null)]];
  assert.deepEqual(judge({ slow: 1, cause: 'connection', mustHide: true }, both), []);
});
