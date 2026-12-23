// ABOUTME: Measures the page's main-thread work per frame (wotmFrames.workMs) in an offline AI vs AI direct fight, headless and muted,
// ABOUTME: alternating builds or settings round by round (A/B), in Chrome (optionally with a CPU throttle on the page) or Firefox.
import { existsSync, mkdirSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { spawn } from 'node:child_process';
import { REPO, cdpBrowser, freePort, loadPlaywright, launchBrowsers, firefoxOptions } from './lib/infra.mjs';
import { selfTop, totalTop } from './lib/cpuprofile.mjs';
import { glCallsInit, glCallsRead, glCallsDiff } from './lib/glcalls.mjs';
import { sleepWatch, sleptNote } from './lib/sleepclock.mjs';

const USAGE = `usage: node tools/browser_mp_test/drawbench.mjs [options]
  --browser firefox|chromium|chrome|webkit   default firefox; firefox, chromium (software GL) and webkit are Playwright's, chrome the installed one (WOTM_ALLOW_INSTALLED_CHROME=1), all headless
                  (WebKit has no mute switch: the game's own WOTM_MUTE=1, always set here, keeps it silent)
  --match SPEC    direct fight (WOTM_MATCH, default 3,1,1; 8 monsters: 3,1,2,4,5,7,8,9,1)
  --step 1|2      fixed step in fields (WOTM_FIXEDSTEP, default 1 = 60 Hz; 2 = 30 Hz)
  --warmup S      seconds of fight before measuring (default 20)
  --seconds S     seconds measured per round (default 20)
  --rounds N      rounds per variant, variants alternating (default 3)
  --throttle K    Chrome only: the page's main thread K times slower (CDP Emulation.setCPUThrottlingRate; 4 = the phone profile)
  --mobile        a phone held sideways: 844 x 390, device pixel ratio 3, touch, and in Chrome and WebKit isMobile (Firefox has no
                  mobile mode); the page sees pointer: coarse
  With WOTM_DRAWSTATS=1 in a variant's environment, each round also prints the game's GPU time per redraw (its timer query, when the
  browser exposes EXT_disjoint_timer_query_webgl2) and the last per-view draw breakdown of the window. With WOTM_MESHCHECK (and
  WOTM_MSAA=0), each round sums the [meshcheck] lines of its window (GPU meshes against the CPU path in the same redraw); with
  WOTM_SILCHECK=1, the [silcheck] lines of the page (each GPU shadow silhouette against the CPU one).
  --variant NAME:SITE[:K=V,K=V...]   a build (SITE, a web_dist folder) with extra game environment; repeatable, the A/B alternates
                  them. Default: one variant "base" on <runtime>/web_dist
  --data DIR      the disc (default <runtime>/web_data)
  --env K=V       game environment for every variant (repeatable)
  --gl-calls      count the page's synchronous WebGL queries (getParameter, readPixels, getError...) per redraw, with the time in them,
                  the parameters asked and a sample of their callers (lib/glcalls.mjs; the wrapper adds a little time of its own)
  --gl-calls-all  every WebGL call (bindings, uniforms, draws...) counted: how many of each kind a redraw makes. Counts only: no
                  times and no callers (the wrapper on every call slows the page)
  --profile       Chrome only: a CPU profile of the page's main thread over each measured window, top functions by self time and by
                  total time
                  (a page built with wasm names, --profiling-funcs, shows the game's functions)
  --memory        each round also reads the page's memory at the end of its window: the game's wasm heap (its guest RAM is in it) and,
                  where the browser has it (Chromium, cross-origin isolated), performance.measureUserAgentSpecificMemory's total
  --json FILE     the results as JSON too
  --shot DIR      a screenshot of the page at the end of each round's window and the game's log of that window: DIR/<variant>_<n>.png
                  and .log (n counts that variant's rounds)
  --frameshots F1,F2,...:DIR   the native frame of those fight frames (WOTM_FRAMESHOTS, with WOTM_INTERP=0 so a redraw is exactly one game
                  frame), saved raw as DIR/<variant>_<n>_<frame asked>_<frame drawn>_<w>x<h>.rgba at the end of each round: compare two
                  builds with framediff.mjs
Each round is a fresh page: page load, warm-up, then the measured window. Prints one line per round and a median per variant.
Timing runs belong under heavy-run --exclusive, in pieces of 15 minutes or less.`;

function args() {
  const o = { browser: 'firefox', match: '3,1,1', step: 1, warmup: 20, seconds: 20, rounds: 3, throttle: 1, variants: [], data: '', env: {}, json: '', profile: false, mobile: false, glCalls: false, glCallsAll: false, shot: '', shots: {}, frameshots: '', frameshotDir: '', fshots: {} };
  const a = process.argv.slice(2);
  for (let i = 0; i < a.length; i++) {
    const k = a[i], v = () => { if (i + 1 >= a.length) { console.error(USAGE); process.exit(2); } return a[++i]; };
    if (k === '-h' || k === '--help') { console.log(USAGE); process.exit(0); }
    else if (k === '--browser') o.browser = v();
    else if (k === '--match') o.match = v();
    else if (k === '--step') o.step = Number(v());
    else if (k === '--warmup') o.warmup = Number(v());
    else if (k === '--seconds') o.seconds = Number(v());
    else if (k === '--rounds') o.rounds = Number(v());
    else if (k === '--throttle') o.throttle = Number(v());
    else if (k === '--data') o.data = v();
    else if (k === '--json') o.json = resolve(v());
    else if (k === '--shot') o.shot = resolve(v());
    else if (k === '--frameshots') {
      const [list, dir] = v().split(':');
      if (!/^\d+(,\d+)*$/.test(list ?? '') || !dir) { console.error(`--frameshots wants F1,F2,...:DIR\n${USAGE}`); process.exit(2); }
      o.frameshots = list;
      o.frameshotDir = resolve(dir);
    }
    else if (k === '--profile') o.profile = true;
    else if (k === '--gl-calls') o.glCalls = true;
    else if (k === '--gl-calls-all') o.glCalls = o.glCallsAll = true;
    else if (k === '--mobile') o.mobile = true;
    else if (k === '--memory') o.memory = true;
    else if (k === '--env') { const [n, ...rest] = v().split('='); o.env[n] = rest.join('='); }
    else if (k === '--variant') {
      const [name, site, envs = ''] = v().split(':');
      const env = {};
      for (const kv of envs.split(',').filter(Boolean)) { const [n, ...rest] = kv.split('='); env[n] = rest.join('='); }
      o.variants.push({ name, site: resolve(site), env });
    } else { console.error(`unknown option ${k}\n${USAGE}`); process.exit(2); }
  }
  if (!['chrome', 'chromium', 'firefox', 'webkit'].includes(o.browser)) { console.error(USAGE); process.exit(2); }
  if ((o.throttle !== 1 || o.profile) && !cdpBrowser(o.browser)) { console.error('--throttle and --profile need --browser chromium or chrome'); process.exit(2); }
  const rt = join(REPO, 'runtime');
  if (!o.variants.length) o.variants.push({ name: 'base', site: join(rt, 'web_dist'), env: {} });
  for (const vr of o.variants)
    if (!existsSync(join(vr.site, 'wotm.wasm'))) { console.error(`no wotm.wasm in ${vr.site}`); process.exit(2); }
  o.data = resolve(o.data || join(rt, 'web_data'));
  return o;
}

// the game's environment before boot.js runs it (as in profile_chrome.mjs)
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
const median = (xs) => { const s = [...xs].sort((p, q) => p - q); return s.length ? s[Math.floor(s.length / 2)] : NaN; };

// Redraws per second from the "<s>s [native] frame <n> redraws=<r>" lines (one every 300 game frames) logged during the window, by
// their own timestamps: the counter only moves on those lines, so a difference taken at the window's ends would cover another span.
// NaN with fewer than two lines in the window.
const redrawRate = (lines) => {
  const pts = lines.map((x) => x.match(/^([\d.]+)s \[native\] frame \d+ redraws=(\d+)/)).filter(Boolean).map((m) => [Number(m[1]), Number(m[2])]);
  if (pts.length < 2) return NaN;
  const [t0, r0] = pts[0], [t1, r1] = pts.at(-1);
  return t1 > t0 ? (r1 - r0) / (t1 - t0) : NaN;
};

// The game's GPU time per redraw ("[native] GPU per redraw: <ms> ms", WOTM_DRAWSTATS, every 300 game frames) in the window: the median
// of its lines with samples, NaN without
const gpuPerRedraw = (lines) => median(lines.map((x) => x.match(/\[native\] GPU per redraw: ([\d.]+) ms \(x (\d+)\)/))
  .filter((m) => m && Number(m[2]) > 0).map((m) => Number(m[1])));

// The [meshcheck] lines of a page (WOTM_MESHCHECK, the format tools/meshcheck_summary.py reads): views, and the GPU-only pixels over 8
// levels per view (GPU against CPU minus CPU against CPU) as median and worst; null without lines
function meshcheckSum(lines) {
  const views = lines.map((l) => [l, l.match(/\[meshcheck\] view \d+: .*GPU vs CPU: worst \d+ levels, pixels over 2: \d+, over 8: (\d+) .*CPU vs CPU: worst \d+, over 2: \d+, over 8: (\d+)/)])
    .filter(([, m]) => m).map(([l, m]) => ({ line: l, extra: Math.max(0, Number(m[1]) - Number(m[2])) }));
  if (!views.length) return null;
  const extra = views.map((v) => v.extra), worst = views.reduce((a, v) => (v.extra > a.extra ? v : a));
  return { views: views.length, median: median(extra), worst: worst.extra, worstLine: worst.line.replace(/^[\d.]+s /, '') };
}

// The [silcheck] lines of a page (WOTM_SILCHECK with WOTM_GPUSIL: each GPU shadow silhouette read back against the CPU one):
// silhouettes, the texels over 2 levels per silhouette as mean, median and worst, and the worst difference; null without lines
function silcheckSum(lines) {
  const sils = lines.map((l) => [l, l.match(/\[silcheck\] blocker -?\d+: \d+ tris, coverage [\d.]+, worst (\d+) levels, (\d+) texels over 2/)])
    .filter(([, m]) => m).map(([l, m]) => ({ line: l, worst: Number(m[1]), over: Number(m[2]) }));
  if (!sils.length) return null;
  const worst = sils.reduce((a, s) => (s.over > a.over ? s : a));
  return { sils: sils.length, mean: sils.reduce((a, s) => a + s.over, 0) / sils.length, median: median(sils.map((s) => s.over)), worst: worst.over, worstLevels: sils.reduce((a, s) => (s.worst > a ? s.worst : a), 0),
           worstLine: worst.line.replace(/^[\d.]+s /, '') };
}

async function round(o, vr, port, browser) {
  const phone = { viewport: { width: 844, height: 390 }, deviceScaleFactor: 3, hasTouch: true, ...(o.browser === 'firefox' ? {} : { isMobile: true }) };
  const context = await browser.newContext(o.mobile ? phone : { viewport: { width: 960, height: 540 } });
  try {
    const shots = o.frameshots ? { WOTM_FRAMESHOTS: o.frameshots, WOTM_INTERP: '0' } : {};
    await context.addInitScript(envInit, { WOTM_FIXEDSTEP: String(o.step), WOTM_SEED: '7', WOTM_MUTE: '1', PS2X_STATS: '1', ...o.env, ...vr.env, ...shots });
    if (o.glCalls) await context.addInitScript(glCallsInit, { sampleEvery: o.glCallsAll ? 0 : 50, all: o.glCallsAll });
    const page = await context.newPage();
    const glWarnings = [];   // the browser's WebGL warnings (an invalid operation, a bad binding): console lines naming WebGL or GL_
    page.on('console', (m) => { if (/WebGL|GL_INVALID|GL ERROR/i.test(m.text())) glWarnings.push(m.text()); });
    for (let t = 0; t < 60; t++) {   // the page server takes a moment
      try { await page.goto(`http://127.0.0.1:${port}/?WOTM_MATCH=${o.match}&WOTM_AIVSAI=1`); break; } catch { await sleep(500); }
    }
    const log = () => page.evaluate(() => window.wotmLog || []);
    const t0 = Date.now(), sleepW = sleepWatch();
    while (!(await log()).some((l) => /\[native\] frame \d+ redraws=/.test(l))) {
      if (Date.now() - t0 > 180000) throw new Error(`no fight after 180 s${sleptNote(sleepW)}; the log ends:\n` + (await log()).slice(-10).join('\n'));
      await sleep(1000);
    }
    sleepW.stop();
    const renderer = await page.evaluate(() => {
      const gl = document.createElement('canvas').getContext('webgl2');
      const ext = gl?.getExtension('WEBGL_debug_renderer_info');
      const r = ext ? gl.getParameter(ext.UNMASKED_RENDERER_WEBGL) : gl?.getParameter(gl.RENDERER);
      gl?.getExtension('WEBGL_lose_context')?.loseContext();
      return r;
    });
    const cdp = cdpBrowser(o.browser) ? await context.newCDPSession(page) : null;
    if (o.throttle !== 1) await cdp.send('Emulation.setCPUThrottlingRate', { rate: o.throttle });
    await sleep(o.warmup * 1000);
    const read = async () => {
      const [f, lines] = await Promise.all([page.evaluate(() => ({ t: performance.now(), ...(window.wotmFrames || {}) })), log()]);
      return { t: f.t, frames: f.frames ?? 0, workMs: f.workMs ?? 0, nLines: lines.length };
    };
    if (o.profile) { await cdp.send('Profiler.enable'); await cdp.send('Profiler.start'); }
    const a = await read();
    const glA = o.glCalls ? await glCallsRead(page) : null;
    await sleep(o.seconds * 1000);
    const b = await read();
    const glB = o.glCalls ? await glCallsRead(page) : null;
    const prof = o.profile ? (await cdp.send('Profiler.stop')).profile : null;
    const memory = o.memory ? await page.evaluate(async () => {
      const m = window.Module ?? {};
      const heap = m.HEAPU8?.length ?? m.wasmMemory?.buffer?.byteLength ?? globalThis.wasmMemory?.buffer?.byteLength ?? 0;
      let total = 0;
      try { if (performance.measureUserAgentSpecificMemory) total = (await performance.measureUserAgentSpecificMemory()).bytes; } catch { /* not isolated */ }
      return { heap, total };
    }) : null;
    const top = prof ? selfTop(prof) : null, totals = prof ? totalTop(prof, 40) : null;
    const lines = await log();
    if (o.shot) {   // after the profile: the screenshot's own work stays out of it
      o.shots[vr.name] = (o.shots[vr.name] ?? 0) + 1;
      mkdirSync(o.shot, { recursive: true });
      await page.screenshot({ path: join(o.shot, `${vr.name}_${o.shots[vr.name]}.png`) });
      writeFileSync(join(o.shot, `${vr.name}_${o.shots[vr.name]}.log`), lines.slice(a.nLines).join('\n') + '\n');
    }
    if (o.frameshots) {   // the page's WOTM_FRAMESHOTS captures (window.wotmFrameShots, wotm_framecapture.inc), raw
      o.fshots[vr.name] = (o.fshots[vr.name] ?? 0) + 1;
      mkdirSync(o.frameshotDir, { recursive: true });
      const got = await page.evaluate(() => Object.entries(window.wotmFrameShots ?? {}).map(([want, f]) => {
        let bin = '';
        for (let i = 0; i < f.rgba.length; i += 0x8000) bin += String.fromCharCode.apply(null, f.rgba.subarray(i, i + 0x8000));
        return { want: Number(want), frame: f.frame, w: f.w, h: f.h, b64: btoa(bin) };
      }));
      for (const f of got)
        writeFileSync(join(o.frameshotDir, `${vr.name}_${o.fshots[vr.name]}_${f.want}_${f.frame}_${f.w}x${f.h}.rgba`), Buffer.from(f.b64, 'base64'));
      console.log(`  ${vr.name} round ${o.fshots[vr.name]}: ${got.length} of ${o.frameshots.split(',').length} frames captured` +
        (got.length ? ` (${got.map((f) => f.want === f.frame ? f.want : `${f.want} at ${f.frame}`).join(', ')})` : ''));
    }
    const secs = (b.t - a.t) / 1000, frames = b.frames - a.frames, work = b.workMs - a.workMs;
    const win = lines.slice(a.nLines, b.nLines);
    const rate = redrawRate(win);
    if (!(rate > 0)) console.error(`${vr.name}: no redraw rate (fewer than two of the game's 300-frame lines in ${o.seconds} s; lengthen --seconds)`);
    return {
      variant: vr.name, renderer,
      memory,
      fps: frames / secs,
      workPerFrame: work / Math.max(1, frames),
      redrawsPerSec: rate,
      workPerRedraw: work / secs / rate,
      redrawLine: lines.filter((l) => l.includes('[native] redraw:')).at(-1) ?? '',
      gpuPerRedraw: gpuPerRedraw(win),
      drawLine: win.filter((l) => l.includes('[native] draw per view')).at(-1) ?? '',
      meshcheck: meshcheckSum(lines),
      silcheck: silcheckSum(lines),
      gl: o.glCalls ? { ...glCallsDiff(glA, glB, rate * secs), perRedraw: rate * secs > 1 } : null,
      glWarnings,
      top,
      totals,
    };
  } finally {
    await context.close().catch(() => {});
  }
}

async function main() {
  const o = args();
  const pw = await loadPlaywright();
  const servers = new Map();   // one page server per site
  for (const vr of o.variants) {
    if (servers.has(vr.site)) continue;
    const port = await freePort();
    servers.set(vr.site, { port, proc: spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(port), '--site', vr.site, '--data', o.data], { stdio: 'ignore' }) });
  }
  process.on('exit', () => { for (const s of servers.values()) s.proc.kill(); });
  const browser = o.browser === 'firefox' ? await pw.firefox.launch(firefoxOptions({}))
    : o.browser === 'webkit' ? await pw.webkit.launch({ headless: true })
    : (await launchBrowsers(pw, { n: 1, browser: o.browser, unlockFrames: true }))[0];
  console.log(`drawbench ${o.browser}${o.mobile ? ' mobile' : ''}${o.throttle !== 1 ? ` throttle ${o.throttle}x` : ''}: match ${o.match}, step ${o.step}, ${o.rounds} rounds x ${o.variants.map((v) => v.name).join('/')}, ${o.warmup} s warm-up, ${o.seconds} s measured`);
  const results = [];
  try {
    for (let r = 0; r < o.rounds; r++)
      for (const vr of (r % 2 ? [...o.variants].reverse() : o.variants)) {   // ABBA: drift over the run hits both variants alike
        const res = await round(o, vr, servers.get(vr.site).port, browser);
        results.push(res);
        console.log(`  ${res.variant.padEnd(12)} ${res.fps.toFixed(1)} fps, work ${res.workPerFrame.toFixed(2)} ms/frame, ${res.redrawsPerSec.toFixed(1)} redraws/s, ` +
          `${res.workPerRedraw.toFixed(2)} ms/redraw${res.gpuPerRedraw > 0 ? `, GPU ${res.gpuPerRedraw.toFixed(2)} ms/redraw` : ''} | ` +
          `${res.redrawLine.replace('[native] redraw:', '').trim()}`);
        if (res.memory) console.log(`      memory: wasm heap ${(res.memory.heap / 1048576).toFixed(0)} MB` +
          (res.memory.total ? `, the page ${(res.memory.total / 1048576).toFixed(0)} MB (measureUserAgentSpecificMemory)` : ''));
        if (res.drawLine) console.log(`      ${res.drawLine.replace(/^[\d.]+s \[native\] /, '').slice(0, 400)}`);
        if (res.glWarnings.length) console.log(`      WebGL warnings: ${res.glWarnings.length}, the first: ${res.glWarnings[0].slice(0, 200)}`);
        if (res.gl) {
          console.log(`      GL ${o.glCallsAll ? 'calls' : 'queries'} ${res.gl.perRedraw ? 'per redraw' : 'in the window (no redraw count)'}: ${res.gl.calls.map((c) => `${c.method} ${c.perRedraw.toFixed(1)}${o.glCallsAll ? '' : ` (${(1000 * c.msPerRedraw).toFixed(0)} us)`}`).join(', ') || 'none'}`);
          if (res.gl.pnames.length) console.log(`        getParameter of: ${res.gl.pnames.slice(0, 8).map(([p, n]) => `${p} ${n.toFixed(1)}`).join(', ')}`);
          for (const [k, n] of res.gl.callers) console.log(`        ${String(n).padStart(5)} sampled  ${k.slice(0, 200)}`);
        }
        if (res.meshcheck) console.log(`      meshcheck: ${res.meshcheck.views} views, GPU-only pixels over 8 levels per view: median ${res.meshcheck.median}, worst ${res.meshcheck.worst}\n        worst: ${res.meshcheck.worstLine.slice(0, 300)}`);
        if (res.silcheck) console.log(`      silcheck: ${res.silcheck.sils} silhouettes, texels over 2 levels per silhouette: mean ${res.silcheck.mean.toFixed(1)}, median ${res.silcheck.median}, worst ${res.silcheck.worst} (worst difference ${res.silcheck.worstLevels} levels)\n        worst: ${res.silcheck.worstLine.slice(0, 300)}`);
        for (const t of res.top ?? []) console.log(`      ${(100 * t.share).toFixed(1).padStart(5)}% ${t.ms.toFixed(0).padStart(6)} ms  ${t.fn}`);
        if (res.totals) console.log('      by total time (the function anywhere on the stack):');
        for (const t of res.totals ?? []) console.log(`      ${(100 * t.share).toFixed(1).padStart(5)}% ${t.ms.toFixed(0).padStart(6)} ms  ${t.fn.slice(0, 160)}`);
      }
  } finally {
    await browser.close().catch(() => {});
    for (const s of servers.values()) s.proc.kill();
  }
  console.log(`renderer: ${results[0]?.renderer}`);
  const summary = o.variants.map((vr) => {
    const rs = results.filter((x) => x.variant === vr.name);
    return { variant: vr.name, rounds: rs.length, workPerFrame: median(rs.map((x) => x.workPerFrame)), workPerRedraw: median(rs.map((x) => x.workPerRedraw)),
      gpuPerRedraw: median(rs.map((x) => x.gpuPerRedraw).filter((x) => x > 0)), fps: median(rs.map((x) => x.fps)) };
  });
  for (const s of summary)
    console.log(`median ${s.variant.padEnd(12)} work ${s.workPerFrame.toFixed(2)} ms/frame, ${s.workPerRedraw.toFixed(2)} ms/redraw` +
      `${s.gpuPerRedraw > 0 ? `, GPU ${s.gpuPerRedraw.toFixed(2)} ms/redraw` : ''}, ${s.fps.toFixed(1)} fps (${s.rounds} rounds)`);
  if (o.json) {
    mkdirSync(dirname(o.json), { recursive: true });
    writeFileSync(o.json, JSON.stringify({ options: { ...o, variants: o.variants }, results, summary }, null, 2));
  }
}

main().catch((e) => { console.error(e); process.exit(1); });
