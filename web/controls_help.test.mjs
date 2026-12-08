// ABOUTME: Tests for web/controls_help.js: the front page's Controls section has a Keyboard and mouse, a Controller and a Touch tab, built
// ABOUTME: from the same rows the input code is checked against, and opens on Touch on a phone. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';

const require = createRequire(import.meta.url);
const { helpTabs, firstHelpTab, openAtStart } = require('./controls_help.js');
const { controlRows, padRows, voiceRows } = require('./controls.js');
const { touchRows } = require('./touch.js');
const html = readFileSync(new URL('./index.html', import.meta.url), 'utf8');

test('three tabs: keyboard and mouse, controller, touch', () => {
  assert.deepEqual(helpTabs().map((t) => [t.id, t.label]), [['keys', 'Keyboard and mouse'], ['pad', 'Controller'], ['touch', 'Touch']]);
});

test('each tab shows the rows the input code is checked against, under one heading per column', () => {
  const [keys, pad, touch] = helpTabs();
  const voice = voiceRows();
  assert.deepEqual(keys.rows, [...controlRows(), ...voice.keys]);
  assert.deepEqual(pad.rows, [...padRows(), ...voice.pad.map(([does, how]) => [does, how, how])]);
  assert.deepEqual(touch.rows, [...touchRows(), ...voice.touch]);
  for (const t of helpTabs()) {
    assert.ok(t.rows.length > 5, t.id);
    for (const r of t.rows) assert.equal(r.length, t.head.length, `${t.id}: ${r[0]}`);
  }
  assert.deepEqual(pad.head, ['Action', 'Xbox', 'PlayStation']);
});

test('each tab says how to change it and the things the table does not show', () => {
  const [keys, pad, touch] = helpTabs();
  assert.match(keys.notes.join(' '), /Settings, Controls/);
  assert.match(keys.notes.join(' '), /click the game/i);
  assert.match(pad.notes.join(' '), /Recompiled options, Controls/);
  assert.match(pad.notes.join(' '), /phone/i, 'a controller works on a phone too');
  assert.match(touch.notes.join(' '), /sideways/i);
  assert.match(touch.notes.join(' '), /controller/i, 'the touch buttons step aside for a controller');
  assert.match(pad.notes.join(' '), /Lock-on Off/, 'the table is for the default Lock-on');
  assert.match(pad.notes.join(' '), /block to LB/, 'Lock-on Tap or Hold moves block');
  for (const t of [keys, pad, touch]) assert.match(t.notes.join(' '), /voice chat.*Settings, Voice/i, `${t.id}: where the voice keys change`);
});

test('a phone or tablet opens on Touch, anything with a mouse on Keyboard and mouse', () => {
  const media = (fine) => (q) => ({ matches: q === '(any-pointer: fine)' ? fine : false });
  assert.equal(firstHelpTab(media(false)), 'touch');
  assert.equal(firstHelpTab(media(true)), 'keys');
  assert.equal(firstHelpTab(undefined), 'keys');
});

test('the page has the Controls section on the front card, after the Settings button, and loads the script after its data', () => {
  const body = html.slice(html.indexOf('<body>'));
  const section = body.indexOf('<section id="help"');
  assert.ok(section > body.indexOf('<div id="home"') && section > body.indexOf('id="openSettings"'),
    'below Settings: the section fills and opens after first paint, which must not move a control');
  assert.match(body, /<section id="help" aria-labelledby="helpHeading">\s*<h2 id="helpHeading">Controls<\/h2>\s*<details id="helpFold">\s*<summary>Controls <span class="hint">[^<]+<\/span><\/summary>/,
    'a heading screen readers reach outside the summary (some flatten a summary), then the fold, closed in the HTML');
  const css = html.slice(html.indexOf('<style>'), html.indexOf('</style>'));
  assert.match(css, /#helpFold summary::before \{ content: "▸"; content: "▸" \/ ""; /, 'a plain arrow first, for Safari before 17.4, which drops the alt-text form');
  for (const t of helpTabs()) {
    assert.match(body, new RegExp(`<button type="button" role="tab" id="help-${t.id}"[^>]*>${t.label}</button>`), t.id);
    assert.match(body, new RegExp(`<div id="helpPanel-${t.id}" role="tabpanel" aria-labelledby="help-${t.id}"`), t.id);
  }
  const script = (name) => body.indexOf(`<script src="${name}"></script>`);
  assert.ok(script('controls_help.js') > script('controls.js') && script('controls_help.js') > script('touch.js'));
});

test('the section starts open on a wide screen and closed on a phone, where it would push Settings two screens down', () => {
  const media = (wide) => (q) => ({ matches: q === '(min-width: 700px)' ? wide : false });
  assert.equal(openAtStart(media(true)), true);
  assert.equal(openAtStart(media(false)), false);
  assert.equal(openAtStart(undefined), false);
});
