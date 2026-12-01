// ABOUTME: SPIKE (not for merge): late join by snapshot in headless, muted tabs. A host tab hands out its whole state at fight frame N,
// ABOUTME: a joiner tab that boots later restores it and plays on, and a reference tab plays from frame 0; their state hashes must agree.

import { mkdirSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { spawn } from 'node:child_process';
import { gzipSync, gunzipSync, brotliCompressSync, constants as zc } from 'node:zlib';
import { REPO, freePort, loadPlaywright, launchBrowsers, launchFirefox } from './lib/infra.mjs';

const USAGE = `Usage: node tools/browser_mp_test/latejoin_spike.mjs [options]
  --match 3,1,1       direct fight (8 monsters: 3,1,2,4,5,7,8,9,1)      --step 1|2   fixed step (2 = 30 Hz)
  --save N            fight frame the host hands its snapshot out at (default 1800)
  --until U           last fight frame compared (default N + 1800)       --hash K     hash every K frames (default 60)
  --base B            frame of the reference tab's early snapshot, for the delta size (default 60)
  --browser chrome|chromium   host and reference      --joiner chrome|chromium|firefox   the late joiner (default: --browser)
  --site <dist>  --data <disc folder>  --out <folder>
Exit 0 when every frame both the joiner and another tab hashed agrees and the joiner restored the snapshot.`;

function args() {
  const a = process.argv.slice(2);
  if (a.includes('-h') || a.includes('--help')) { console.log(USAGE); process.exit(0); }
  const o = { match: '3,1,1', step: 1, save: 1800, until: 0, hash: 60, base: 60, browser: 'chrome', joiner: '', site: '', data: '', out: '' };
  for (let i = 0; i < a.length; i += 2) {
    const k = a[i].replace(/^--/, ''), v = a[i + 1];
    if (!(k in o) || v === undefined) { console.error(USAGE); process.exit(2); }
    o[k] = typeof o[k] === 'number' ? Number(v) : v;
  }
  o.until ||= o.save + 1800;
  o.joiner ||= o.browser;
  const rt = join(REPO, 'runtime');
  o.site = resolve(o.site || join(rt, 'web_dist'));
  o.data = resolve(o.data || join(rt, 'web_data'));
  o.out = resolve(o.out || join(rt, 'latejoin_spike'));
  return o;
}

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

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// the snapshot a tab handed out (globalThis.wotmLateJoinOut), gzipped in the page and carried as base64
async function takeOut(page) {
  return page.evaluate(async () => {
    const raw = globalThis.wotmLateJoinOut;
    const gz = new Uint8Array(await new Response(new Blob([raw]).stream().pipeThrough(new CompressionStream('gzip'))).arrayBuffer());
    let s = '';
    for (let i = 0; i < gz.length; i += 0x8000) s += String.fromCharCode.apply(null, gz.subarray(i, i + 0x8000));
    return btoa(s);
  });
}

async function handIn(page, b64) {
  return page.evaluate(async (b) => {
    const bin = atob(b);
    const gz = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) gz[i] = bin.charCodeAt(i);
    globalThis.wotmLateJoinIn = new Uint8Array(await new Response(new Blob([gz]).stream().pipeThrough(new DecompressionStream('gzip'))).arrayBuffer());
    return globalThis.wotmLateJoinIn.length;
  }, b64);
}

class Tab {
  constructor(name, page) { this.name = name; this.page = page; this.lines = []; this.seen = 0; this.hashes = new Map(); this.t0 = Date.now(); }
  async poll() {
    const fresh = await this.page.evaluate((from) => (window.wotmLog || []).slice(from), this.seen).catch(() => []);
    this.seen += fresh.length;
    for (const l of fresh) {
      this.lines.push(l);
      const m = /\[latejoin\] hash frame (\d+) ([0-9a-f]+) blobs (\S+) pieces(.*)$/.exec(l);
      if (m) this.hashes.set(Number(m[1]), { all: m[2], blobs: m[3], pieces: m[4].trim() });
      else if (l.includes('[latejoin]') || l.includes('[page error]')) console.log(`  ${this.name}: ${l.slice(0, 300)}`);
    }
  }
  has(re) { return this.lines.some((l) => re.test(l)); }
  last() { return Math.max(-1, ...this.hashes.keys()); }
}

async function main() {
  const o = args();
  mkdirSync(o.out, { recursive: true });
  const port = await freePort();
  const web = spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(port), '--site', o.site, '--data', o.data], { stdio: 'ignore' });
  const pw = await loadPlaywright();
  const host = (await launchBrowsers(pw, { n: 1, browser: o.browser, headed: false, unlockFrames: true }))[0];
  const joinBrowser = o.joiner === o.browser ? host
    : o.joiner === 'firefox' ? await launchFirefox(pw, { headed: false })
      : (await launchBrowsers(pw, { n: 1, browser: o.joiner, headed: false, unlockFrames: true }))[0];
  const common = { WOTM_FIXEDSTEP: String(o.step), WOTM_SEED: '7', WOTM_MUTE: '1', WOTM_STATEHASH: String(o.hash) };
  const url = `http://127.0.0.1:${port}/?WOTM_MATCH=${o.match}&WOTM_AIVSAI=1`;
  async function open(browser, name, env) {
    const context = await browser.newContext({ viewport: { width: 640, height: 400 } });
    await context.addInitScript(envInit, { ...common, ...env });
    const page = await context.newPage();
    const tab = new Tab(name, page);
    page.on('pageerror', (e) => tab.lines.push(`[page error] ${e.message}`));
    for (let t = 0; t < 60; t++) { try { await page.goto(url); break; } catch { await sleep(500); } }
    return tab;
  }
  const report = { match: o.match, step: o.step, save: o.save, until: o.until, browser: o.browser, joiner: o.joiner };
  let status = 1;
  try {
    console.log(`late join spike: match ${o.match}, step ${o.step}, host hands out frame ${o.save}, compare to ${o.until}; out ${o.out}`);
    const A = await open(host, 'host', { WOTM_LATEJOIN_SAVE: String(o.save) });
    const C = await open(host, 'reference', { WOTM_LATEJOIN_SAVE: String(o.base) });
    let baseB64 = null, snapB64 = null;
    while (!snapB64) {
      await sleep(1000);
      await A.poll(); await C.poll();
      if (!baseB64 && C.has(/\[latejoin\] saved the snapshot/)) baseB64 = await takeOut(C.page);
      if (A.has(/\[latejoin\] saved the snapshot/)) snapB64 = await takeOut(A.page);
      if (Date.now() - A.t0 > (o.save / 60 * o.step + 240) * 1000) throw new Error('the host never handed its snapshot out');
    }
    writeFileSync(join(o.out, `host_${o.save}.snap.gz`), Buffer.from(snapB64, 'base64'));
    if (baseB64) writeFileSync(join(o.out, `reference_${o.base}.snap.gz`), Buffer.from(baseB64, 'base64'));
    const snap = gunzipSync(Buffer.from(snapB64, 'base64'));
    report.snapshotBytes = snap.length;
    report.gzipBytes = Buffer.from(snapB64, 'base64').length;
    report.brotliBytes = brotliCompressSync(snap, { params: { [zc.BROTLI_PARAM_QUALITY]: 5 } }).length;
    if (baseB64) {
      const base = gunzipSync(Buffer.from(baseB64, 'base64'));
      const n = Math.min(base.length, snap.length);
      const x = Buffer.alloc(snap.length);
      for (let i = 0; i < snap.length; i++) x[i] = snap[i] ^ (i < n ? base[i] : 0);
      let changed = 0;
      for (let i = 0; i < snap.length; i++) changed += x[i] ? 1 : 0;
      report.baseFrame = o.base;
      report.sameLayoutAsBase = base.length === snap.length;
      report.bytesChangedSinceBase = changed;
      report.deltaGzipBytes = gzipSync(x).length;
      report.deltaBrotliBytes = brotliCompressSync(x, { params: { [zc.BROTLI_PARAM_QUALITY]: 5 } }).length;
    }
    console.log(`  snapshot ${snap.length} B, gzip ${report.gzipBytes}, brotli ${report.brotliBytes}` +
      (baseB64 ? `; vs frame ${o.base}: ${report.bytesChangedSinceBase} B changed, delta gzip ${report.deltaGzipBytes}, brotli ${report.deltaBrotliBytes}` : ''));
    const J = await open(joinBrowser, 'joiner', { WOTM_LATEJOIN_LOAD: '60' });
    const joinStart = Date.now();
    await handIn(J.page, snapB64);
    const tabs = [A, C, J];
    while (tabs.some((t) => t.last() < o.until)) {
      await sleep(2000);
      for (const t of tabs) await t.poll();
      if (!report.restoredAfterMs && J.has(/\[latejoin\] loaded the snapshot/)) report.restoredAfterMs = Date.now() - joinStart;
      if (J.has(/can't be (read|restored)/)) throw new Error('the joiner could not restore the snapshot');
      if (Date.now() - joinStart > ((o.until - o.save) / 60 * o.step + 300) * 1000) throw new Error('timed out before every tab reached the last frame');
    }
    // every frame two tabs both hashed
    const pairs = [['host', A, 'reference', C], ['joiner', J, 'host', A], ['joiner', J, 'reference', C]];
    report.compare = {};
    let bad = 0;
    for (const [an, a, bn, b] of pairs) {
      let same = 0, diff = 0, first = null;
      for (const [f, h] of a.hashes) {
        const g = b.hashes.get(f);
        if (!g || f > o.until) continue;
        if (h.all === g.all) same++;
        else { diff++; first ??= { frame: f, [an]: h.pieces, [bn]: g.pieces }; }
      }
      report.compare[`${an} vs ${bn}`] = { same, diff, first };
      console.log(`  ${an} vs ${bn}: ${same} frames equal, ${diff} differ${first ? `; first at ${first.frame}` : ''}`);
      bad += diff;
    }
    const joinedFrames = [...J.hashes.keys()].filter((f) => f >= o.save);
    report.joinerFramesFromSnapshot = joinedFrames.length;
    report.joinerFirstFrame = Math.min(...J.hashes.keys());
    status = bad === 0 && report.restoredAfterMs && joinedFrames.length > 0 && J.hashes.has(o.save) ? 0 : 1;
    for (const t of tabs) writeFileSync(join(o.out, `${t.name}.log`), t.lines.join('\n') + '\n');
  } catch (e) {
    console.error(e.message);
    report.error = e.message;
  } finally {
    writeFileSync(join(o.out, 'report.json'), JSON.stringify(report, null, 1) + '\n');
    await host.close().catch(() => {});
    if (joinBrowser !== host) await joinBrowser.close().catch(() => {});
    web.kill();
  }
  console.log(`${status === 0 ? 'PASSED' : 'FAILED'}; report ${join(o.out, 'report.json')}`);
  process.exit(status);
}

main().catch((e) => { console.error(e); process.exit(1); });
