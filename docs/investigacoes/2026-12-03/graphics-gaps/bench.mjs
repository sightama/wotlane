// ABOUTME: Interleaved A/B benchmark and screenshot harness for Limitation 4.3 (lens flares and instanced particles) in headless muted Chrome and Firefox.
import { existsSync, mkdirSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { spawn } from 'node:child_process';
import { pathToFileURL } from 'node:url';

const REPO = process.cwd();
const infra = await import(pathToFileURL(join(REPO, 'tools/browser_mp_test/lib/infra.mjs')).href);
const { freePort, loadPlaywright, launchBrowsers, firefoxOptions } = infra;

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const median = (xs) => { const s = [...xs].sort((a, b) => a - b); return s.length ? s[Math.floor(s.length / 2)] : NaN; };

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

function parseArgs() {
  const o = {
    browser: 'chrome',
    match: '3,1,2,4,5,7,8,9,1',
    step: 1,
    msaa: 0,
    warmup: 12,
    seconds: 15,
    rounds: 3,
    site: join(REPO, 'runtime/web_dist'),
    data: join(REPO, 'runtime/web_data'),
    variants: [],
    shotDir: '',
    json: '',
    drawStats: false,
  };
  const a = process.argv.slice(2);
  for (let i = 0; i < a.length; i++) {
    const k = a[i], v = () => a[++i];
    if (k === '--browser') o.browser = v();
    else if (k === '--match') o.match = v();
    else if (k === '--step') o.step = Number(v());
    else if (k === '--msaa') o.msaa = Number(v());
    else if (k === '--warmup') o.warmup = Number(v());
    else if (k === '--seconds') o.seconds = Number(v());
    else if (k === '--rounds') o.rounds = Number(v());
    else if (k === '--site') o.site = resolve(v());
    else if (k === '--data') o.data = resolve(v());
    else if (k === '--shot-dir') o.shotDir = resolve(v());
    else if (k === '--json') o.json = resolve(v());
    else if (k === '--drawstats') o.drawStats = true;
    else if (k === '--variant') {
      const [name, envs = ''] = v().split(':');
      const env = {};
      for (const kv of envs.split(',').filter(Boolean)) {
        const [ek, ...rest] = kv.split('=');
        env[ek] = rest.join('=');
      }
      o.variants.push({ name, env });
    }
  }
  if (!o.variants.length) {
    o.variants = [
      { name: 'before', env: { WOTM_INSTPART: '0' } },
      { name: 'default', env: {} },
      { name: 'gpuflare', env: { WOTM_GPUFLARE: '1' } },
    ];
  }
  return o;
}

const redrawsIn = (lines) => {
  const l = lines.filter((x) => /\[native\] frame \d+ redraws=/.test(x)).at(-1);
  return l ? Number(l.match(/redraws=(\d+)/)[1]) : NaN;
};

function parseDrawStats(lines) {
  const rows = [];
  for (const l of lines) {
    if (!l.includes('draw per view')) continue;
    const mSpr = /sprites\s+([\d.]+)/.exec(l);
    const mFx = /particles\s+([\d.]+)/.exec(l);
    const mHud = /HUD\s+([\d.]+)/.exec(l);
    const mSky = /sky\s+([\d.]+)\s+traversal\s+([\d.]+)\s+OT\s+([\d.]+)\s+shadows\s+([\d.]+)/.exec(l);
    if (mFx) {
      const spr = mSpr ? +mSpr[1] : 0, fx = +mFx[1], hud = mHud ? +mHud[1] : 0;
      const base = mSky ? (+mSky[1] + +mSky[2] + +mSky[3] + +mSky[4]) : 0;
      rows.push({ spr, fx, total: base + spr + fx + hud, raw: l });
    }
  }
  return rows;
}

async function runRound(o, vr, roundIdx, port, browser) {
  const context = await browser.newContext({ viewport: { width: 1280, height: 720 } });
  try {
    const env = {
      WOTM_FIXEDSTEP: String(o.step),
      WOTM_SEED: '7',
      WOTM_MUTE: '1',
      PS2X_STATS: '1',
      ...(o.msaa > 0 ? { WOTM_MSAA: String(o.msaa) } : {}),
      ...(o.drawStats ? { WOTM_DRAWSTATS: '1' } : {}),
    };
    await context.addInitScript(envInit, env);
    const page = await context.newPage();
    const errs = [];
    const glWarns = [];
    page.on('console', (m) => {
      if (m.type() === 'error') errs.push(m.text());
      else if (m.type() === 'warning' && /webgl|gl_invalid|framebuffer/i.test(m.text())) glWarns.push(m.text());
    });
    page.on('pageerror', (e) => errs.push(String(e)));

    // Pass variant switches (WOTM_GPUFLARE, WOTM_INSTPART) strictly via the page URL so pageenv.js is exercised.
    const url = new URL(`http://127.0.0.1:${port}/`);
    url.searchParams.set('WOTM_MATCH', o.match);
    url.searchParams.set('WOTM_AIVSAI', '1');
    url.searchParams.set('PS2X_STATS', '1');
    for (const [k, v] of Object.entries(vr.env)) url.searchParams.set(k, v);

    for (let t = 0; t < 60; t++) {
      try { await page.goto(url.href); break; } catch { await sleep(500); }
    }
    const log = () => page.evaluate(() => window.wotmLog || []);
    const t0 = Date.now();
    while (!(await log()).some((l) => /\[native\] frame \d+ redraws=/.test(l))) {
      const st = await page.evaluate(() => document.getElementById('status')?.textContent || '');
      if (st.startsWith('Stopped:')) throw new Error(`page stopped: ${st}\n${(await log()).slice(-15).join('\n')}`);
      if (Date.now() - t0 > 180000) throw new Error('timeout waiting for fight:\n' + (await log()).slice(-15).join('\n'));
      await sleep(1000);
    }
    const renderer = await page.evaluate(() => {
      const gl = document.createElement('canvas').getContext('webgl2');
      const ext = gl?.getExtension('WEBGL_debug_renderer_info');
      const r = ext ? gl.getParameter(ext.UNMASKED_RENDERER_WEBGL) : gl?.getParameter(gl.RENDERER);
      gl?.getExtension('WEBGL_lose_context')?.loseContext();
      return r;
    });
    await sleep(o.warmup * 1000);
    if (o.shotDir && roundIdx === 0) {
      mkdirSync(o.shotDir, { recursive: true });
      await page.screenshot({ path: join(o.shotDir, `${o.browser}_${vr.name}.png`) });
    }
    const read = async () => {
      const [f, lines] = await Promise.all([page.evaluate(() => ({ t: performance.now(), ...(window.wotmFrames || {}) })), log()]);
      return { f, lines, redraws: redrawsIn(lines) };
    };
    const a = await read();
    await sleep(o.seconds * 1000);
    const b = await read();
    const dt = (b.f.t - a.f.t) / 1000;
    const presents = (b.f.frames ?? 0) - (a.f.frames ?? 0);
    const workMs = (b.f.workMs ?? 0) - (a.f.workMs ?? 0);
    const redraws = b.redraws - a.redraws;
    const dp = parseDrawStats(b.lines.slice(a.lines.length));
    const msaaLine = b.lines.find((l) => l.includes('[msaa]')) || '';
    const flareLines = b.lines.filter((l) => l.includes('[flare]'));
    const flareGpuLine = flareLines.find((l) => l.includes('[flare] gpu')) || '';
    const wantGpuFlare = vr.env.WOTM_GPUFLARE === '1';
    if (wantGpuFlare && !flareGpuLine) {
      throw new Error(`${o.browser} ${vr.name} r${roundIdx + 1}: expected '[flare] gpu' marker in log, got: ${JSON.stringify(flareLines)}`);
    }
    if (!wantGpuFlare && flareGpuLine) {
      throw new Error(`${o.browser} ${vr.name} r${roundIdx + 1}: unexpected '[flare] gpu' marker when WOTM_GPUFLARE!=1: ${flareGpuLine}`);
    }
    return {
      variant: vr.name,
      round: roundIdx + 1,
      dt,
      presents,
      redraws,
      fps: presents / dt,
      redrawFps: redraws / dt,
      msPerPresent: presents > 0 ? workMs / presents : NaN,
      msPerRedraw: redraws > 0 ? workMs / redraws : NaN,
      drawStatsFxMs: dp.length ? median(dp.map((x) => x.fx)) : NaN,
      drawStatsSprMs: dp.length ? median(dp.map((x) => x.spr)) : NaN,
      drawStatsTotalMs: dp.length ? median(dp.map((x) => x.total)) : NaN,
      msaaLine,
      flareGpuLine,
      flareLines,
      renderer,
      consoleErrors: errs.length,
      webglWarnings: glWarns.length,
      firstWebglWarn: glWarns[0] || '',
    };
  } finally {
    await context.close();
  }
}

const o = parseArgs();
if (!existsSync(join(o.site, 'wotm.wasm'))) throw new Error(`no wotm.wasm in ${o.site}`);
const port = await freePort();
const srv = spawn('python3', [join(REPO, 'tools/serve_web.py'), '--port', String(port), '--site', o.site, '--data', o.data], { stdio: 'ignore' });
const pw = await loadPlaywright();
const browser = o.browser === 'firefox'
  ? await pw.firefox.launch(firefoxOptions({ headed: false }))
  : (await launchBrowsers(pw, { n: 1, browser: 'chrome', headed: false }))[0];

const results = [];
try {
  for (let r = 0; r < o.rounds; r++) {
    for (const vr of o.variants) {
      const res = await runRound(o, vr, r, port, browser);
      results.push(res);
      console.log(
        `r${res.round} ${res.variant.padEnd(10)} | fps=${res.fps.toFixed(1)} redraws/s=${res.redrawFps.toFixed(1)} ` +
        `ms/present=${res.msPerPresent.toFixed(2)} ms/redraw=${res.msPerRedraw.toFixed(2)}` +
        (Number.isFinite(res.drawStatsFxMs) ? ` | Spr=${res.drawStatsSprMs.toFixed(2)} Fx=${res.drawStatsFxMs.toFixed(2)}` : '') +
        ` | errs=${res.consoleErrors} glWarns=${res.webglWarnings}` +
        (res.msaaLine ? ` | ${res.msaaLine.replace(/^[\d.]+s\s+/, '')}` : '') +
        (res.flareGpuLine ? ` | ${res.flareGpuLine.replace(/^[\d.]+s\s+/, '')}` : '')
      );
    }
  }
  console.log('\n--- MEDIANS ---');
  for (const vr of o.variants) {
    const xs = results.filter((x) => x.variant === vr.name);
    console.log(
      `${vr.name.padEnd(10)} | ms/present=${median(xs.map((x) => x.msPerPresent)).toFixed(2)} ` +
      `ms/redraw=${median(xs.map((x) => x.msPerRedraw)).toFixed(2)} fps=${median(xs.map((x) => x.fps)).toFixed(1)}`
    );
  }
  if (o.json) {
    mkdirSync(dirname(o.json), { recursive: true });
    writeFileSync(o.json, JSON.stringify({ opts: { ...o, site: 'runtime/web_dist', data: 'runtime/web_data', json: '' }, results }, null, 2) + '\n');
  }
} finally {
  await browser.close();
  srv.kill('SIGTERM');
}
