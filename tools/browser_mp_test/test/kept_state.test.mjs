// ABOUTME: Tests for lib/kept_state.mjs: whether the second watcher should have had the kept fight state or a fresh one, from the
// ABOUTME: server log, and whether the server did that. Run with `node --test tools/browser_mp_test/test/`.
import test from 'node:test';
import assert from 'node:assert/strict';
import { keptStateVerdict } from '../lib/kept_state.mjs';

const L = (s) => `[server] lobby WRLD: ${s}`;
const head = [
  L('W1 joined (watching), 3 player(s)'),
  L('W1 watches the fight in progress (1 watching)'),
  '[server] lobby 0: W1 reached the match (watching)',
  L("M2,M1 send the fight's state at frame 413 for 1 joiner(s)"),
  L("the fight's state at frame 413 arrived (897748 bytes, 1639 ms, 2 of 2 donor(s) alike)"),
];
const joined = [L('W2 joined (watching), 4 player(s)'), L('W2 watches the fight in progress (2 watching)')];
const reached = '[server] lobby 0: W2 reached the match (watching)';
const expired = (f) => L(`the kept state of frame ${f} expired`);
const ask = (f) => L(`M2,M1 send the fight's state at frame ${f} for 1 joiner(s)`);
const arrived = (f) => L(`the fight's state at frame ${f} arrived (1 bytes, 1 ms, 2 of 2 donor(s) alike)`);
const log = (...parts) => parts.flat().join('\n') + '\n';
const NAMES = { first: 'W1', second: 'W2' };

test('a state that expired before the second watcher joined: one fresh ask, no kept state', () => {
  const v = keptStateVerdict(log(head, expired(413), joined, reached, ask(520)), NAMES);
  assert.equal(v.expired, true);
  assert.equal(v.ok, true);
});

test('a state that expired between the second watcher\'s join and its game asking (the release check\'s log): one fresh ask', () => {
  const v = keptStateVerdict(log(head, joined, expired(413), reached, ask(520), arrived(520), expired(520)), NAMES);   // 520 is W2's own
  assert.equal(v.expired, true);
  assert.equal(v.ok, true);
});

test('a state still kept when the second watcher\'s game asked: the kept state and no ask, even if it expires later', () => {
  const v = keptStateVerdict(log(head, joined, reached, L('W2 gets the kept state of frame 413'), expired(413)), NAMES);
  assert.equal(v.expired, false);
  assert.equal(v.ok, true);
});

test('the donors asked again although the state was still kept: fails', () => {
  const v = keptStateVerdict(log(head, joined, reached, ask(520), expired(413)), NAMES);
  assert.equal(v.expired, false);
  assert.equal(v.ok, false);
  assert.equal(keptStateVerdict(log(head, joined, reached, L('W2 gets the kept state of frame 413'), ask(520)), NAMES).ok, false);
});

test('an expired state followed by two fresh asks fails, and so does a kept state handed over after it expired', () => {
  assert.equal(keptStateVerdict(log(head, joined, expired(413), reached, ask(520), ask(530)), NAMES).ok, false);
  assert.equal(keptStateVerdict(log(head, joined, expired(413), reached, L('W2 gets the kept state of frame 413'), ask(520)), NAMES).ok, false);
});

test('only the expiry of the state the first watcher got counts, not an earlier state\'s', () => {
  const earlier = [L("the fight's state at frame 100 arrived (1 bytes, 1 ms, 2 of 2 donor(s) alike)"), expired(100)];
  const text = log(earlier, head, joined, reached, L('W2 gets the kept state of frame 413'));
  // the first watcher's state is the one W1 joined for: the first one that arrives after W1 watches the fight
  assert.deepEqual([keptStateVerdict(text, NAMES).expired, keptStateVerdict(text, NAMES).ok], [false, true]);
});

test('a second watcher that never reached the match fails, whatever came after, and the detail names the missing step', () => {
  const v = keptStateVerdict(log(head, joined, ask(520), expired(413)), NAMES);
  assert.equal(v.ok, false);
  assert.match(v.detail, /W2 never reached the match/);
});

test('the first watcher\'s "watches the fight in progress" must be there and come before the second watcher\'s join', () => {
  const noW1 = head.filter((l) => !/W1 watches/.test(l));
  const v = keptStateVerdict(log(noW1, joined, reached, L('W2 gets the kept state of frame 413')), NAMES);
  assert.equal(v.ok, false);
  assert.match(v.detail, /W1 never watched the fight/);
  const late = keptStateVerdict(log(noW1, joined, L('W1 watches the fight in progress (2 watching)'), reached, L('W2 gets the kept state of frame 413')), NAMES);
  assert.equal(late.ok, false);
});

test('the state the first watcher got is the last one that arrived between its watching and the second watcher\'s join', () => {
  const again = [ask(450), L("the fight's state at frame 450 arrived (1 bytes, 1 ms, 2 of 2 donor(s) alike)")];
  const after = [L("the fight's state at frame 600 arrived (1 bytes, 1 ms, 2 of 2 donor(s) alike)")];
  const v = keptStateVerdict(log(head, again, expired(413), joined, reached, L('W2 gets the kept state of frame 450'), after), NAMES);
  assert.deepEqual([v.expired, v.ok], [false, true]);
  assert.match(v.detail, /frame 450/);
});

test('a kept state of another frame than the one the first watcher got fails', () => {
  assert.equal(keptStateVerdict(log(head, joined, reached, L('W2 gets the kept state of frame 999')), NAMES).ok, false);
});
