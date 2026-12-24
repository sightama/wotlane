// ABOUTME: The phone release check for big maps: bigmap_join.mjs once per phone view (an iPhone in WebKit, an Android phone in Chromium,
// ABOUTME: and each phone's screen without phone signals), one local big-map world each, judged and printed as one table.
import { mkdirSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { spawnSync } from 'node:child_process';
import os from 'node:os';
import { REPO } from './lib/infra.mjs';
import { judgeJoin } from './lib/bigmap.mjs';

// Android views run in the installed Chrome (its GPU): Playwright's Chromium draws in software, which the page refuses big maps for anyway
const VIEWS = [
  { name: 'iphone', args: ['--browser', 'webkit', '--phone'], expect: 'refused', reason: 'phone', what: 'iPhone 13 sideways, WebKit' },
  { name: 'android', args: ['--browser', 'chrome', '--phone'], expect: 'refused', reason: 'phone', what: 'Android phone, Chrome mobile emulation' },
  { name: 'iphone-size', args: ['--browser', 'webkit', '--phone-size'], expect: 'joined', what: "an iPhone's screen, no phone signals, WebKit" },
  { name: 'android-size', args: ['--browser', 'chrome', '--phone-size'], expect: 'joined', what: "an Android phone's screen, no phone signals, Chrome" },
  { name: 'iphone-flag', args: ['--browser', 'webkit', '--phone', '--bigmap-phone'], expect: 'joined', what: 'iPhone 13 sideways, WebKit, WOTM_BIGMAP_PHONE=1' },
  { name: 'android-flag', args: ['--browser', 'chrome', '--phone', '--bigmap-phone'], expect: 'joined', what: 'Android phone, Chrome mobile emulation, WOTM_BIGMAP_PHONE=1' },
];
const USAGE = `usage: node tools/browser_mp_test/bigmap_phones.mjs --mods <folder> [--site <dist>] [--seconds S] [--only a,b] [--out <folder>]
  --mods     a mods folder with one mod whose levels/CENTRAL.json says "bigMap": true (e.g. a copy of mods/_bigmap_trial without the _)
  --site     a web_dist built with tools/build_web.sh --big (default <runtime>/web_dist)
  --seconds  how long each joined view is measured (default 60)
  --only     views to run (default all): ${VIEWS.map((v) => v.name).join(', ')}
  --out      where each view's logs and JSON go (default a new folder under the OS temp dir)
Each view is one bigmap_join.mjs run (its own wotm_server --world on a big-map city, the 128 MB copy and N1, a native thin player that
starts the fight), joined the page's default way (on a big map the server seats a page as a thin player):
${VIEWS.map((v) => `  ${v.name.padEnd(13)} ${v.what}: must be ${v.expect}`).join('\n')}
A phone is refused (web/lobby.js bigMapBlock keeps it to the 64 MB build) unless its page has WOTM_BIGMAP_PHONE=1 (off by default), which
lets it draw the copy's stream (the server lets a 30 Hz device onto a big map only so); a phone's screen alone stands in for a phone-class device the
gate let in. Prints first frame, the thin seat rate, the stream's kbit/s, the page's wasm memory, the browser's resident memory (not
for WebKit, whose processes run outside the tree) and console errors. Exit 1 when a view fails. Run it under heavy-run.`;

function args() {
  const o = { mods: '', site: '', seconds: 60, only: VIEWS.map((v) => v.name), out: '' };
  const a = process.argv.slice(2);
  for (let i = 0; i < a.length; i++) {
    const k = a[i], v = () => { if (i + 1 >= a.length) { console.error(USAGE); process.exit(2); } return a[++i]; };
    if (k === '-h' || k === '--help') { console.log(USAGE); process.exit(0); }
    else if (k === '--mods') o.mods = resolve(v());
    else if (k === '--site') o.site = resolve(v());
    else if (k === '--seconds') o.seconds = Number(v());
    else if (k === '--only') o.only = v().split(',');
    else if (k === '--out') o.out = resolve(v());
    else { console.error(`unknown option ${k}\n${USAGE}`); process.exit(2); }
  }
  if (!o.mods || !(o.seconds > 0) || o.only.some((n) => !VIEWS.some((v) => v.name === n))) { console.error(USAGE); process.exit(2); }
  o.out = o.out || mkdtempSync(join(os.tmpdir(), 'bigmap-phones-'));
  mkdirSync(o.out, { recursive: true });
  return o;
}

const o = args();
const rows = [];
for (const view of VIEWS.filter((v) => o.only.includes(v.name))) {
  const dir = join(o.out, view.name), json = join(dir, 'result.json');
  mkdirSync(dir, { recursive: true });
  rmSync(json, { force: true }); // a run that dies before writing its result must not be judged on an earlier run's
  console.log(`${view.name}: ${view.what} ...`);
  const run = spawnSync(process.execPath, [join(REPO, 'tools/browser_mp_test/bigmap_join.mjs'), '--mods', o.mods, '--join', 'stream', ...view.args,
    '--seconds', String(o.seconds), '--out', dir, '--json', json, ...(o.site ? ['--site', o.site] : [])], { encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'] });
  let r;
  try { r = JSON.parse(readFileSync(json, 'utf8')); } catch { r = { error: `bigmap_join.mjs exited ${run.status} with no result: ${(run.stderr || run.stdout || run.error?.message || '').trim().split('\n').slice(-2).join(' | ')}` }; }
  rows.push({ view, r, ...judgeJoin(view.expect, r, view.reason) });
}

const fmt = (x, unit = '') => (x === null || x === undefined ? '-' : `${x}${unit}`);
console.log('\n| view | expected | result | first frame | thin fps (min) | stream kbit/s | wasm MB | resident MB | console errors |');
console.log('|---|---|---|---|---|---|---|---|---|');
for (const { view, r, ok } of rows)
  console.log(`| ${view.name} | ${view.expect} | ${ok ? 'PASS' : 'FAIL'} ${r.refused ? 'refused' : r.error ? 'error' : 'joined'} | ${fmt(r.firstFrameS, ' s')} | ` +
    `${r.seatFps ? `${r.seatFps.thin} (${fmt(r.seatFps.thinMin)})` : '-'} | ${fmt(r.wireKbit)} | ${fmt(r.wasmMb)} | ${fmt(r.memMb?.max)} | ${fmt(r.consoleErrors?.count)} |`);
for (const { view, why } of rows) console.log(`${view.name}: ${why}`);
const bad = rows.filter((x) => !x.ok).length;
console.log(`\n${rows.length - bad}/${rows.length} views passed; logs in ${o.out}`);
process.exit(bad ? 1 : 0);
