// ABOUTME: Counts the audio dropouts of a built web_dist in an AI vs AI fight, with the main thread stalled on purpose now and then, and runs
// ABOUTME: two builds interleaved (A B A B ...) so the machine's load falls on both alike. Muted: the browser plays nothing aloud.
import { join, resolve } from 'node:path';
import { spawn } from 'node:child_process';
import { REPO, freePort, loadPlaywright, launchBrowsers, launchFirefox } from './lib/infra.mjs';

const USAGE = `usage: node tools/browser_mp_test/audio_glitches.mjs --site DIR [--site DIR2] [options]
  --site DIR      a built page (a second one is run interleaved with the first: A B A B ...)
  --warmup S      seconds before measuring (default 15)
  --runs N        runs per site (default 3)             --seconds S   fight seconds measured per run, after a 15 s warmup (default 40)
  --stall MS/EVERY  blocks the page's main thread MS ms every EVERY ms (default 30/250; 0/1 for none): a loaded device
  --match SPEC    direct fight (WOTM_MATCH, default 3,1,1)   --fixed   fixed step 60 Hz, as an online match (default: free-running, as offline)
  --break-worklet   the worklet's module fails to load: the engine must fall back to raylib's audio (opened then, not at startup)
  --data DIR      game.iso and SCUS_971.97 (default <runtime>/web_data)   --browser chromium|chrome (default chromium; chrome: WOTM_ALLOW_INSTALLED_CHROME=1)
Prints one line per run: dropouts counted by the audio thread (the worklet's underruns) or, for a build that still uses raylib's
ScriptProcessorNode, the callbacks that came later than 1.5 buffers; then the totals per site.`;

function args() {
  const o = { sites: [], runs: 3, seconds: 40, warmup: 15, stall: [30, 250], match: '3,1,1', fixed: false, breakWorklet: false, data: '', browser: 'chromium' };
  const a = process.argv.slice(2);
  for (let i = 0; i < a.length; i++) {
    const k = a[i], v = () => a[++i];
    if (k === '-h' || k === '--help') { console.log(USAGE); process.exit(0); }
    else if (k === '--site') o.sites.push(resolve(v()));
    else if (k === '--runs') o.runs = Number(v());
    else if (k === '--seconds') o.seconds = Number(v());
    else if (k === '--warmup') o.warmup = Number(v());
    else if (k === '--stall') o.stall = v().split('/').map(Number);
    else if (k === '--match') o.match = v();
    else if (k === '--fixed') o.fixed = true;
    else if (k === '--break-worklet') o.breakWorklet = true;
    else if (k === '--data') o.data = resolve(v());
    else if (k === '--browser') o.browser = v();
    else { console.error(USAGE); process.exit(2); }
  }
  if (!o.sites.length) { console.error(USAGE); process.exit(2); }
  o.data = o.data || join(REPO, 'runtime', 'web_data');
  return o;
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// before the game runs: its environment, the stall, and a count of the ScriptProcessor callbacks that came late (what a build without the
// worklet reports; a build with it reports through Module.wotmAudio)
function pageInit({ env, stall, breakWorklet }) {
  if (breakWorklet && window.AudioWorklet) window.AudioWorklet.prototype.addModule = () => Promise.reject(new Error('the test broke the worklet'));
  let module;
  Object.defineProperty(window, 'Module', {
    configurable: true,
    get() { return module; },
    set(v) {
      module = v;
      if (v && Array.isArray(v.preRun)) v.preRun.push(() => Object.assign(v.ENV, env));
    },
  });
  window.__sp = { cb: 0, gaps: 0, maxGapMs: 0, bufferMs: 0, handlerMs: 0 };
  const proto = (window.AudioContext || window.webkitAudioContext)?.prototype;
  const make = proto?.createScriptProcessor;
  if (make) {
    proto.createScriptProcessor = function (...args) {
      const node = make.apply(this, args);
      const period = ((node.bufferSize || args[0] || 4096) / (this.sampleRate || 48000)) * 1000;
      let last = null;
      window.__sp.bufferMs = period;
      // the time the page's main thread spends in the game's audio callback (raylib's ScriptProcessor handler)
      const setter = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(node), 'onaudioprocess')?.set;
      if (setter) {
        let handler = null;
        Object.defineProperty(node, 'onaudioprocess', {
          configurable: true,
          get: () => handler,
          set: (f) => {
            handler = f;
            setter.call(node, f ? function (e) { const t = performance.now(); try { return f.call(this, e); } finally { window.__sp.handlerMs += performance.now() - t; } } : f);
          },
        });
      }
      node.addEventListener('audioprocess', () => {
        const now = performance.now();
        ++window.__sp.cb;
        if (last !== null) {
          const gap = now - last;
          window.__sp.maxGapMs = Math.max(window.__sp.maxGapMs, gap);
          if (gap > period * 1.5) ++window.__sp.gaps;
        }
        last = now;
      });
      return node;
    };
  }
  // how long the game went without presenting a frame (the game runs on a worker: its stalls are not the page's)
  window.__fg = { frames: -1, at: 0, max: 0, over100: 0 };
  setInterval(() => {
    const f = window.wotmFrames?.frames;
    if (f === undefined) return;
    const now = performance.now();
    if (window.__fg.frames >= 0 && f !== window.__fg.frames) {
      const gap = now - window.__fg.at;
      window.__fg.max = Math.max(window.__fg.max, gap);
      if (gap > 100) ++window.__fg.over100;
    }
    if (f !== window.__fg.frames) { window.__fg.frames = f; window.__fg.at = now; }
  }, 5);
  if (stall[0] > 0) setInterval(() => { const t = performance.now(); while (performance.now() - t < stall[0]); }, stall[1]);
}

const readFrames = () => ({ ...window.__fg });
const readAudio = () => {
  const w = window.Module?.wotmAudio;
  if (w) return { kind: 'worklet', cb: w.buffers, gaps: w.underruns, overruns: w.overruns, state: w.state, maxQueuedMs: w.maxQueued / 48, rms: w.frames ? Math.sqrt(w.sumSquares / (2 * w.frames)) : 0,
    spCb: window.__sp.cb, handlerMs: window.__sp.handlerMs };   // an idle ScriptProcessor next to the worklet: raylib's device, open or not
  return { kind: 'script-processor', cb: window.__sp.cb, gaps: window.__sp.gaps, overruns: 0, state: 'n/a', maxQueuedMs: window.__sp.bufferMs, maxGapMs: window.__sp.maxGapMs, handlerMs: window.__sp.handlerMs };
};

async function runOnce(o, site) {
  const port = await freePort();
  const web = spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(port), '--site', site, '--data', o.data], { stdio: 'ignore' });
  const pw = await loadPlaywright();
  const browser = o.browser === 'firefox' ? await launchFirefox(pw, { headed: false, prefs: {} })   // muted: infra.mjs
    : (await launchBrowsers(pw, { n: 1, browser: o.browser, headed: false, unlockFrames: true }))[0];
  try {
    const context = await browser.newContext({ viewport: { width: 960, height: 540 } });
    const env = { WOTM_SEED: '7', ...(o.fixed ? { WOTM_FIXEDSTEP: '1' } : {}) };
    await context.addInitScript(pageInit, { env, stall: o.stall, breakWorklet: o.breakWorklet });
    const page = await context.newPage();
    const problems = [];
    page.on('pageerror', (e) => problems.push(`page error: ${e.message}`));
    page.on('console', (m) => { if (m.type() === 'error') problems.push(`console: ${m.text()}`); });
    for (let t = 0; t < 60; t++) {
      try { await page.goto(`http://127.0.0.1:${port}/?WOTM_MATCH=${o.match}&WOTM_AIVSAI=1`); break; } catch { await sleep(500); }
    }
    await sleep(o.warmup * 1000);
    const before = await page.evaluate(readAudio);
    const fgBefore = await page.evaluate(readFrames);
    await page.evaluate(() => { window.__fg.max = 0; });
    await sleep(o.seconds * 1000);
    const after = await page.evaluate(readAudio);
    const fg = await page.evaluate(readFrames);
    if (!after.cb) {   // no audio at all: what the game said about it
      const log = await page.evaluate(() => (window.wotmLog || []).filter((l) => /\[snd\]|audio|worklet/i.test(l)).slice(-12)).catch(() => []);
      console.log([...log, ...problems.slice(0, 5)].map((l) => `    ${l.slice(0, 300)}`).join('\n'));
    }
    return { kind: after.kind, cb: after.cb - before.cb, gaps: after.gaps - before.gaps, overruns: after.overruns - before.overruns, state: after.state,
      maxQueuedMs: after.maxQueuedMs, maxGapMs: after.maxGapMs ?? 0, handlerMs: (after.handlerMs ?? 0) - (before.handlerMs ?? 0), spCb: (after.spCb ?? after.cb) - (before.spCb ?? before.cb), frameGapMs: fg.max, framesOver100: fg.over100 - fgBefore.over100 };
  } finally {
    await browser.close().catch(() => {});
    web.kill();
  }
}

async function main() {
  const o = args();
  const totals = o.sites.map(() => ({ runs: 0, gaps: 0, cb: 0 }));
  console.log(`stall ${o.stall[0]} ms every ${o.stall[1]} ms, ${o.fixed ? 'fixed step 60 Hz' : 'free-running'}, match ${o.match}, ${o.seconds} s per run`);
  for (let r = 0; r < o.runs; r++) {
    for (let s = 0; s < o.sites.length; s++) {
      const m = await runOnce(o, o.sites[s]);
      totals[s].runs++;
      totals[s].gaps += m.gaps;
      totals[s].cb += m.cb;
      console.log(`run ${r + 1} site ${'AB'[s] ?? s} (${o.sites[s].split('/').slice(-1)[0]}): ${m.kind}, ${m.cb} buffers, ${m.gaps} dropouts, ${m.overruns} overruns, state ${m.state}, queued up to ${m.maxQueuedMs.toFixed(0)} ms${m.maxGapMs ? `, longest gap ${m.maxGapMs.toFixed(0)} ms` : ''}; main thread in raylib's audio callback ${(m.handlerMs / o.seconds).toFixed(2)} ms per second (${(m.spCb / o.seconds).toFixed(0)} callbacks per second); the game waited up to ${m.frameGapMs.toFixed(0)} ms for a frame, ${m.framesOver100} over 100 ms`);
    }
  }
  totals.forEach((t, s) => console.log(`site ${'AB'[s] ?? s}: ${t.gaps} dropouts in ${t.runs} runs (${t.cb} buffers)`));
}

main().catch((e) => { console.error(e); process.exit(1); });
