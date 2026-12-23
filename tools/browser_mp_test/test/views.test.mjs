// ABOUTME: Tests for lib/views.mjs: running a check's views one after the other into one result table, a view that throws keeping
// ABOUTME: the rows it had and adding a failed row, so the table still prints. Run: node --test tools/browser_mp_test/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { runViews } from '../lib/views.mjs';

test('runViews collects every view\'s rows in order', async () => {
  const rows = await runViews(['mac', 'iphone'], async (view, check) => { check('boots', true); check('draws', view === 'mac', 'x'); });
  assert.deepEqual(rows, [
    { name: '[mac] boots', ok: true, detail: '' }, { name: '[mac] draws', ok: true, detail: 'x' },
    { name: '[iphone] boots', ok: true, detail: '' }, { name: '[iphone] draws', ok: false, detail: 'x' },
  ]);
});

test('a view that throws keeps its rows, gets a failed row with the first line of the error, and the next view still runs', async () => {
  const rows = await runViews(['mac', 'iphone'], async (view, check) => {
    check('boots', true);
    if (view === 'mac') throw new Error('page.goto: Timeout 30000ms exceeded\n  at stack');
    check('draws', true);
  });
  assert.deepEqual(rows, [
    { name: '[mac] boots', ok: true, detail: '' },
    { name: '[mac] the view ran to the end', ok: false, detail: 'page.goto: Timeout 30000ms exceeded' },
    { name: '[iphone] boots', ok: true, detail: '' }, { name: '[iphone] draws', ok: true, detail: '' },
  ]);
});
