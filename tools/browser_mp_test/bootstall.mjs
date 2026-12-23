// ABOUTME: Boots the page into an offline AI vs AI fight again and again, headless and muted, timing each boot to the first fight frame;
// ABOUTME: a boot past --stall seconds dumps its log, its unanswered requests and the page's state, to find why a boot stops.
import { mkdirSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { spawn } from 'node:child_process';
import { loadavg } from 'node:os';
import { REPO, cdpBrowser, freePort, loadPlaywright, launchBrowsers, firefoxOptions } from './lib/infra.mjs';
import { sleepWatch } from './lib/sleepclock.mjs';

const USAGE = `usage: node tools/browser_mp_test/bootstall.mjs --site <web_dist> [options]
  --site DIR      the built page        --data DIR   the disc (default <runtime>/web_data)
  --boots N       boots (default 20), each a fresh page in the same browser
  --stall S       a boot without a fight frame after S seconds is a stall (default 60)
  --match SPEC    direct fight (default 3,1,1)    --step 1|2   fixed step (default 1)
  --browser B     firefox (default), chromium, chrome (WOTM_LANE_AWAY=1) or webkit; the threads' stacks in a stall dump need chromium or chrome (DevTools protocol)
  --mobile        a phone held sideways (844 x 390, DPR 3, touch, and in Chrome and WebKit isMobile)
  --throttle K    the page's main thread K times slower (CDP; the game thread is not slowed)
  --env K=V       game environment (repeatable)
  --out DIR       results.json and one stall_<n>.txt per stall (default <runtime>/bootstall)
Prints a line per boot (seconds to the first fight frame, the machine's load average, the slowest [boot] step) and, per stall, where
it stopped. A boot during which the machine slept is reported apart, not as a stall.
Run it under heavy-run (it starts one browser).`;

function args() {
  const o = { browser: 'firefox', site: '', data: '', boots: 20, stall: 60, match: '3,1,1', step: 1, mobile: false, throttle: 1, env: {}, out: '' };
  const a = process.argv.slice(2);
  for (let i = 0; i < a.length; i++) {
    const k = a[i], v = () => { if (i + 1 >= a.length) { console.error(USAGE); process.exit(2); } return a[++i]; };
    if (k === '-h' || k === '--help') { console.log(USAGE); process.exit(0); }
    else if (k === '--site') o.site = resolve(v());
    else if (k === '--data') o.data = resolve(v());
    else if (k === '--boots') o.boots = Number(v());
    else if (k === '--stall') o.stall = Number(v());
    else if (k === '--match') o.match = v();
    else if (k === '--step') o.step = Number(v());
    else if (k === '--browser') o.browser = v();
    else if (k === '--mobile') o.mobile = true;
    else if (k === '--throttle') o.throttle = Number(v());
    else if (k === '--out') o.out = resolve(v());
    else if (k === '--env') { const [n, ...rest] = v().split('='); o.env[n] = rest.join('='); }
    else { console.error(`unknown option ${k}\n${USAGE}`); process.exit(2); }
  }
  if (!o.site) { console.error(USAGE); process.exit(2); }
  if (o.throttle !== 1 && !cdpBrowser(o.browser)) { console.error('error: --throttle needs --browser chromium or chrome (DevTools protocol)'); process.exit(2); }
  o.data ||= join(REPO, 'runtime', 'web_data');
  o.out ||= join(REPO, 'runtime', 'bootstall');
  return o;
}

// the game's environment before boot.js runs it (as in drawbench.mjs)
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

// `promise`, or what `late()` gives (or throws) if it hasn't settled within `ms`: a page whose main thread is blocked answers nothing,
// and the harness must still reach its stall dump
function within(promise, ms, late) {
  let timer;
  const timeout = new Promise((resolve, reject) => {
    timer = setTimeout(() => { try { resolve(late()); } catch (e) { reject(e); } }, ms);
  });
  return Promise.race([promise, timeout]).finally(() => clearTimeout(timer));
}

// A DevTools channel to one thread: send(method, params), and paused() for the next Debugger.paused event's params (null after 3 s)
function pageChannel(session) {
  return {
    name: 'main thread',
    send: (method, params) => within(session.send(method, params), 3000, () => { throw new Error(`${method}: no answer in 3 s`); }),
    paused: () => new Promise((res) => { session.once('Debugger.paused', res); setTimeout(() => res(null), 3000); }),
  };
}

// The channels to the page's workers. Playwright opens DevTools sessions on pages and frames only, so the page's session attaches to
// each worker and wraps its messages in Target.sendMessageToTarget. A worker that answers nothing within 3 s is blocked outside
// JavaScript's reach (in Atomics.wait, say), and its send rejects
async function workerChannels(session) {
  const attached = [], waiting = new Map();
  let id = 0;
  session.on('Target.attachedToTarget', (e) => { if (e.targetInfo.type === 'worker') attached.push(e); });
  session.on('Target.receivedMessageFromTarget', (e) => {
    const m = JSON.parse(e.message);
    const key = m.id ?? `${e.sessionId} ${m.method}`;
    waiting.get(key)?.(m.id ? m : m.params);
    waiting.delete(key);
  });
  await session.send('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: false, flatten: false });
  await sleep(500);
  return attached.map((a, i) => ({
    name: `worker ${i} ${a.targetInfo.url.split('/').pop()}`,
    send: (method, params = {}) => new Promise((res, rej) => {
      const n = ++id;
      waiting.set(n, (m) => (m.error ? rej(new Error(m.error.message)) : res(m.result)));
      setTimeout(() => { if (waiting.delete(n)) rej(new Error(`${method}: no answer in 3 s`)); }, 3000);
      session.send('Target.sendMessageToTarget', { sessionId: a.sessionId, message: JSON.stringify({ id: n, method, params }) }).catch(rej);
    }),
    paused: () => new Promise((res) => {
      const key = `${a.sessionId} Debugger.paused`;
      waiting.set(key, res);
      setTimeout(() => { if (waiting.delete(key)) res(null); }, 3000);
    }),
  }));
}

// The call stack of the page's main thread and of each of its workers, from a DevTools pause: [{name, frames}], frames empty when the
// thread ran nothing within 3 s (idle, waiting on its event loop: a pause only takes effect when code runs)
async function threadStacks(context, page) {
  const one = async (ch) => {
    try {
      await ch.send('Debugger.enable');
      const paused = ch.paused();
      await ch.send('Debugger.pause');
      const e = await paused;
      const frames = e ? e.callFrames.slice(0, 15).map((f) => `${f.functionName || '(anonymous)'} ${f.url.split('/').pop()}:${f.location.lineNumber + 1}`) : [];
      if (e) await ch.send('Debugger.resume').catch(() => {});
      await ch.send('Debugger.disable').catch(() => {});
      return { name: ch.name, frames };
    } catch (err) {
      return { name: ch.name, frames: [`(no stack: ${String(err).slice(0, 120)})`] };
    }
  };
  const session = await context.newCDPSession(page);
  const out = [await one(pageChannel(session))];
  for (const ch of await workerChannels(session)) out.push(await one(ch));
  return out;
}

async function boot(o, n, port, browser) {
  const context = await browser.newContext(o.mobile ? { viewport: { width: 844, height: 390 }, deviceScaleFactor: 3, hasTouch: true, ...(o.browser === 'firefox' ? {} : { isMobile: true }) }
    : { viewport: { width: 960, height: 540 } });
  const t0 = Date.now(), sleepW = sleepWatch();
  const pending = new Map();   // request -> {url, range, at}
  const done = [];             // {url, ms, status, bytes}
  try {
    await context.addInitScript(envInit, { WOTM_FIXEDSTEP: String(o.step), WOTM_SEED: '7', WOTM_MUTE: '1', PS2X_STATS: '1', ...o.env });
    const page = await context.newPage();
    page.on('request', (r) => pending.set(r, { url: r.url(), range: r.headers().range ?? '', at: (Date.now() - t0) / 1000 }));
    const finish = (r, status) => {
      const p = pending.get(r);
      if (!p) return;
      pending.delete(r);
      done.push({ url: p.url, range: p.range, at: p.at, ms: Date.now() - t0 - p.at * 1000, status });
    };
    page.on('requestfinished', (r) => finish(r, 'ok'));
    page.on('requestfailed', (r) => finish(r, `failed: ${r.failure()?.errorText ?? '?'}`));
    if (o.throttle !== 1) await (await context.newCDPSession(page)).send('Emulation.setCPUThrottlingRate', { rate: o.throttle });
    // the page server takes a moment to listen; past the document's first bytes, a load that stops is the stall check's to report
    // (a server that never listens, or any other navigation error, ends the run: that's not the page's stall)
    for (let t = 0; ; t++) {
      try { await page.goto(`http://127.0.0.1:${port}/?WOTM_MATCH=${o.match}&WOTM_AIVSAI=1`, { waitUntil: 'commit' }); break; }
      catch (e) {
        if (/Timeout/.test(String(e))) break;
        if (t >= 59 || !/ERR_CONNECTION_REFUSED|NS_ERROR_CONNECTION_REFUSED|Could not connect/.test(String(e))) throw e;
        await sleep(500);
      }
    }
    // the page's log, or null when the page answered nothing within 3 s
    const log = () => within(page.evaluate(() => window.wotmLog || []).catch(() => null), 3000, () => null);
    let lines = [];
    let fight = NaN;
    while ((Date.now() - t0) / 1000 < o.stall) {
      lines = (await log()) ?? lines;
      const f = lines.find((l) => /\[native\] frame \d+ redraws=/.test(l));
      if (f) { fight = Number(f.match(/^([\d.]+)s/)?.[1] ?? NaN); break; }
      await sleep(500);
    }
    // the [boot] steps: "<page s>s [boot]  <game s> s  <step>"; the slowest gap between two of them
    const steps = lines.map((l) => l.match(/^([\d.]+)s \[boot\]\s+([\d.]+) s\s+(.*)$/)).filter(Boolean).map((m) => ({ at: Number(m[1]), step: m[3] }));
    let slowest = { gap: 0, step: '' };
    for (let i = 1; i < steps.length; i++) if (steps[i].at - steps[i - 1].at > slowest.gap) slowest = { gap: steps[i].at - steps[i - 1].at, step: steps[i - 1].step };
    // a boot during which the machine slept says nothing about the page: not counted as a stall
    const slept = Math.round(sleepW.slept() / 1000);
    // the machine's 1-minute load average at the end of the boot: the stalls reported came under heavy load
    const load = Number(loadavg()[0].toFixed(1));
    const r = { n, fight, slept, load, stalled: !Number.isFinite(fight) && !slept, slowest, requests: done.length, pendingAtEnd: pending.size };
    if (r.stalled) {
      // the page's state twice, 2 s apart (between them the stacks): whether the render loop still presents frames
      const pageState = () => within(page.evaluate(() => ({ visibility: document.visibilityState, frames: window.wotmFrames ?? null, status: document.getElementById('status')?.textContent ?? '' })).catch((e) => ({ error: String(e) })),
        3000, () => ({ error: 'no answer in 3 s: the main thread is blocked' }));
      const state = await pageState();
      const stacks = cdpBrowser(o.browser) ? await threadStacks(context, page) : [];
      await sleep(2000);
      const later = await pageState();
      const dump = [`boot ${n}: no fight frame after ${o.stall} s`, `page state: ${JSON.stringify(state)}`, `and 2 s after the stacks: ${JSON.stringify(later)}`,
        'where each thread is (paused through the DevTools protocol; "idle" = nothing ran within 3 s, waiting on its event loop):',
        ...stacks.flatMap((s) => [`  ${s.name}: ${s.frames.length ? '' : 'idle'}`, ...s.frames.map((f) => `    ${f}`)]),
        `requests still unanswered (${pending.size}):`, ...[...pending.values()].map((p) => `  ${p.at.toFixed(2)}s ${p.url} ${p.range}`),
        'the last 20 requests answered:', ...done.slice(-20).map((d) => `  ${d.at.toFixed(2)}s +${d.ms} ms ${d.status} ${d.url} ${d.range}`),
        'the page log:', ...lines];
      writeFileSync(join(o.out, `stall_${n}.txt`), dump.join('\n') + '\n');
      r.lastLine = lines.at(-1) ?? '';
      r.pending = [...pending.values()].map((p) => p.url.split('/').slice(-2).join('/'));
    }
    return r;
  } finally {
    sleepW.stop();
    await context.close().catch(() => {});
  }
}

async function main() {
  const o = args();
  mkdirSync(o.out, { recursive: true });
  const port = await freePort();
  const web = spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(port), '--site', o.site, '--data', o.data], { stdio: 'ignore' });
  process.on('exit', () => web.kill());
  const pw = await loadPlaywright();
  const browser = o.browser === 'firefox' ? await pw.firefox.launch(firefoxOptions({}))
    : o.browser === 'webkit' ? await pw.webkit.launch({ headless: true })
    : (await launchBrowsers(pw, { n: 1, browser: o.browser, unlockFrames: true }))[0];
  const results = [];
  try {
    for (let n = 1; n <= o.boots; n++) {
      const r = await boot(o, n, port, browser);
      results.push(r);
      console.log(r.slept && !Number.isFinite(r.fight) ? `boot ${n}: no fight, but the machine slept ${r.slept} s meanwhile: not counted`
        : r.stalled ? `boot ${n}: STALL at load ${r.load} (${r.requests} requests answered, ${r.pendingAtEnd} pending: ${r.pending.join(' ')}) last: ${r.lastLine.slice(0, 160)}`
        : `boot ${n}: fight at ${r.fight.toFixed(1)} s, load ${r.load}, slowest step ${r.slowest.gap.toFixed(1)} s after "${r.slowest.step.slice(0, 80)}"`);
    }
  } finally {
    await browser.close().catch(() => {});
    web.kill();
  }
  const stalls = results.filter((r) => r.stalled).length;
  const slept = results.filter((r) => r.slept && !Number.isFinite(r.fight)).length;
  console.log(`${stalls} stall(s) in ${results.length} boots${slept ? ` (${slept} more without a fight while the machine slept, not counted)` : ''}; dumps in ${o.out}`);
  writeFileSync(join(o.out, 'results.json'), JSON.stringify({ options: o, results }, null, 2));
}

main().catch((e) => { console.error(e); process.exit(1); });
