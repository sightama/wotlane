// ABOUTME: Tests for lib/ab_plan.mjs: the order of the state-at-fight A/B's probe runs (arms alternating) and the guards that keep it
// ABOUTME: from starting while Lane plays. Run with `node --test tools/browser_mp_test/test/`.
import test from 'node:test';
import assert from 'node:assert/strict';
import { abPlan, guardReasons } from '../lib/ab_plan.mjs';

test('abPlan: each block runs both arms in each browser, the arms in turn first (off-on, then on-off), browsers interleaved', () => {
  const plan = abPlan({ browsers: ['firefox', 'chromium'], blocks: 2 });
  assert.deepEqual(plan.map((p) => `${p.block}:${p.browser}:${p.arm}`), [
    '1:firefox:off', '1:firefox:on', '1:chromium:off', '1:chromium:on',
    '2:firefox:on', '2:firefox:off', '2:chromium:on', '2:chromium:off',
  ]);
  const count = (arm) => plan.filter((p) => p.arm === arm).length;
  assert.equal(count('off'), count('on'));
});

test('guardReasons: the Teamfight Tactics client or gaming_mode.sh running refuses the start; neither, none', () => {
  const quiet = ['/sbin/launchd', '/usr/bin/node tools/x.mjs', '/bin/zsh'];
  assert.deepEqual(guardReasons(quiet), []);
  const tft = [...quiet, '/Applications/Teamfight Tactics.app/Contents/MacOS/TFTClient-Mac-Shipping'];
  assert.match(guardReasons(tft).join(' '), /Teamfight Tactics/);
  const gaming = [...quiet, '/bin/bash /Users/vulcan/.claude/handoffs/bin/gaming_mode.sh'];
  assert.match(guardReasons(gaming).join(' '), /gaming_mode\.sh/);
  assert.equal(guardReasons([...tft, gaming.at(-1)]).length, 2);
  // a command that only names the script (an editor, a grep) is not it running
  assert.deepEqual(guardReasons([...quiet, 'grep gaming_mode.sh notes.txt', 'vim gaming_mode.sh']), []);
});
