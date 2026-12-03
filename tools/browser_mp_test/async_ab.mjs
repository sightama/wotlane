// ABOUTME: Runs one offline AI vs AI direct fight of a built web_dist in headless Chrome, Chromium, Firefox or WebKit and reports the game
// ABOUTME: thread's frame cost (the synctest's "present frame" line) or the per-frame state hashes (WOTM_STATEHASH), to compare two builds.
import { mkdirSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { spawn } from 'node:child_process';
import { REPO, freePort, loadPlaywright, launchBrowsers, launchFirefox, muted } from './lib/infra.mjs';

const USAGE = `usage: node tools/browser_mp_test/async_ab.mjs --mode cost|hash [options]
  --mode cost     WOTM_SYNCTEST=1 (every frame is also saved, restored and redone: the report's "present frame" is the frame the game
                  runs live, in ms on the game thread); prints the report lines and a summary of the median "present frame" avg.
  --mode hash     WOTM_STATEHASH: the state hash of every game frame (2064 bytes each) is read from OPFS after --frames frames and written to
                  <out>/<tag>.hash, for tools/browser_mp_test/async_ab_compare.mjs.
  --browser chrome|chromium|firefox|webkit   default chrome (the real one, its GPU); webkit is Playwright's WebKit, headless
  --match SPEC    direct fight (WOTM_MATCH, default 3,1,1; 8 monsters: 3,1,2,4,5,7,8,9,1)
  --minutes M     cost mode: how long to run (default 3)      --frames N   hash mode: game frames to record (default 1800)
  --site DIR      built page (default <runtime>/web_dist)     --data DIR   game.iso and SCUS_971.97 (default <runtime>/web_data)
  --label NAME    tag in the output names (default: the site folder's name)
  --out DIR       where logs and hashes go (default <runtime>/async_ab)   --env K=V   more game environment (repeatable)`;

function args() {
  const o = { mode: '', browser: 'chrome', match: '3,1,1', minutes: 3, frames: 1800, site: '', data: '', label: '', out: '', env: {} };
  const a = process.argv.slice(2);
  for (let i = 0; i < a.length; i++) {
    const k = a[i], v = () => { if (i + 1 >= a.length) { console.error(USAGE); process.exit(2); } return a[++i]; };
    if (k === '-h' || k === '--help') { console.log(USAGE); process.exit(0); }
    else if (k === '--mode') o.mode = v();
    else if (k === '--browser') o.browser = v();
    else if (k === '--match') o.match = v();
    else if (k === '--minutes') o.minutes = Number(v());
    else if (k === '--frames') o.frames = Number(v());
    else if (k === '--site') o.site = v();
    else if (k === '--data') o.data = v();
    else if (k === '--label') o.label = v();
    else if (k === '--out') o.out = v();
    else if (k === '--env') { const [n, ...rest] = v().split('='); o.env[n] = rest.join('='); }
    else { console.error(USAGE); process.exit(2); }
  }
  if (o.mode !== 'cost' && o.mode !== 'hash') { console.error(USAGE); process.exit(2); }
  const rt = join(REPO, 'runtime');
  o.site = resolve(o.site || join(rt, 'web_dist'));
  o.data = resolve(o.data || join(rt, 'web_data'));
  o.out = resolve(o.out || join(rt, 'async_ab'));
  o.label = o.label || o.site.split('/').pop();
  return o;
}

// the game's environment before boot.js runs it (the harness's Player does the same)
function envInit(env) {
  let module;
  Object.defineProperty(window, 'Module', {
    configurable: true,
    get() { return module; },
    set(v) {
      module = v;
      if (v && Array.isArray(v.preRun)) v.preRun.push(() => Object.assign(v.ENV, env));
    },
  });
}

// the bytes of a file in the page's OPFS root (the game's /save folder), or null
async function readOpfs(page, name) {
  const b64 = await page.evaluate(async (n) => {
    try {
      const f = await (await (await navigator.storage.getDirectory()).getFileHandle(n)).getFile();
      const buf = new Uint8Array(await f.arrayBuffer());
      let s = '';
      for (let i = 0; i < buf.length; i += 0x8000) s += String.fromCharCode.apply(null, buf.subarray(i, i + 0x8000));
      return btoa(s);
    } catch { return null; }
  }, name);
  return b64 === null ? null : Buffer.from(b64, 'base64');
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const median = (xs) => { const s = [...xs].sort((p, q) => p - q); return s.length ? s[s.length >> 1] : NaN; };

async function launch(pw, o) {
  if (o.browser === 'firefox') return launchFirefox(pw, {});
  if (o.browser === 'webkit') return pw.webkit.launch(muted('webkit', { headless: true }));
  return (await launchBrowsers(pw, { n: 1, browser: o.browser, unlockFrames: true }))[0];
}

async function main() {
  const o = args();
  mkdirSync(o.out, { recursive: true });
  const port = await freePort();
  const web = spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(port), '--site', o.site, '--data', o.data], { stdio: 'ignore' });
  const pw = await loadPlaywright();
  const browser = await launch(pw, o);
  const tag = `${o.label}_${o.browser}_${o.mode}_${o.match.split(',').length - 1}m`;
  const lines = [];
  const present = [];
  let mismatches = 0, code = 0, memoryMb = null;
  try {
    const context = await browser.newContext({ viewport: { width: 960, height: 540 } });
    const env = { WOTM_FIXEDSTEP: '1', WOTM_SEED: '7', WOTM_MUTE: '1', ...o.env };
    if (o.mode === 'cost') env.WOTM_SYNCTEST = '1';
    else env.WOTM_STATEHASH = '/save/state.hash';
    await context.addInitScript(envInit, env);
    const page = await context.newPage();
    page.on('pageerror', (e) => lines.push(`[page error] ${e.message}`));
    for (let t = 0; t < 60; t++) {   // the page server takes a moment
      try { await page.goto(`http://127.0.0.1:${port}/?WOTM_MATCH=${o.match}&WOTM_AIVSAI=1`); break; } catch { await sleep(500); }
    }
    console.log(`${tag}: ${o.mode}, match ${o.match}; ${o.mode === 'cost' ? `${o.minutes} min` : `${o.frames} frames`}`);
    let seen = 0, records = 0;
    const end = Date.now() + (o.mode === 'cost' ? o.minutes : 10) * 60000;
    while (Date.now() < end) {
      await sleep(2000);
      const fresh = await page.evaluate((from) => (window.wotmLog || []).slice(from), seen).catch(() => []);
      seen += fresh.length;
      for (const l of fresh) {
        lines.push(l);
        const at = l.indexOf('[synctest]');
        if (at < 0 || l.startsWith('[synctest]   ', at)) continue;
        if (l.startsWith('[synctest] MISMATCH', at)) ++mismatches;
        const m = /resimulated frame ([\d.]+)\/([\d.]+) ms, present frame ([\d.]+)\/([\d.]+) ms/.exec(l);
        if (m) present.push({ resim: Number(m[1]), present: Number(m[3]), presentMax: Number(m[4]) });
        console.log(l.slice(0, 300));
      }
      if (o.mode === 'hash') {
        const bytes = await readOpfs(page, 'state.hash');
        records = bytes ? Math.floor(bytes.length / 2064) : 0;
        if (records >= o.frames) {
          writeFileSync(join(o.out, `${tag}.hash`), bytes.subarray(0, o.frames * 2064));
          console.log(`${tag}: ${records} records read, ${o.frames} kept`);
          break;
        }
      }
    }
    // the wasm memory at the end of the run (Module.HEAPF32 is exported), MB
    memoryMb = await page.evaluate(() => (window.Module?.HEAPF32 ? window.Module.HEAPF32.buffer.byteLength / 1048576 : null)).catch(() => null);
    if (o.mode === 'hash') console.log(`${tag}: wasm memory at the end ${memoryMb === null ? '?' : memoryMb} MB`);
    if (o.mode === 'hash' && records < o.frames) { console.log(`${tag}: only ${records} records after 10 min`); code = 1; }
  } finally {
    writeFileSync(join(o.out, `${tag}.log`), lines.join('\n') + '\n');
    await browser.close().catch(() => {});
    web.kill();
  }
  if (o.mode === 'cost') {
    const pf = present.map((p) => p.present), rs = present.map((p) => p.resim);
    console.log(`summary ${tag}: ${present.length} reports; present frame avg ms: median ${median(pf).toFixed(2)} min ${Math.min(...pf).toFixed(2)} max ${Math.max(...pf).toFixed(2)}; ` +
      `resimulated frame avg ms median ${median(rs).toFixed(2)}; mismatch lines ${mismatches}; wasm memory at the end ${memoryMb === null ? '?' : memoryMb} MB`);
    if (!present.length || mismatches) code = 1;
  }
  process.exit(code);
}

main().catch((e) => { console.error(e); process.exit(1); });
