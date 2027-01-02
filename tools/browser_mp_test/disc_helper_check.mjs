// ABOUTME: Checks in real browsers that a game worker's synchronous disc read is answered by the page's disc cache helper: stand-in
// ABOUTME: game workers (pool, late, second match) read chunks the page stored; a miss downloads the chunk, a hit does not.
import { createServer } from 'node:http';
import { createReadStream, existsSync, statSync } from 'node:fs';
import { join, resolve, extname, sep } from 'node:path';
import { chromiumOptions, firefoxOptions, loadPlaywright, REPO } from './lib/infra.mjs';

const HELP = `Usage: node tools/browser_mp_test/disc_helper_check.mjs [options]
  --web <dir>         the page files for both the page and the workers (default <repo>/web)
  --page-web <dir>    the page's own files (disc_cache.js and the rest), when they differ from the workers'
  --worker-web <dir>  the files the workers load (data_retry.js, disc_cache.js, disc_chunks.js), e.g. another build's
  --data <dir>        a split disc folder: index.json and data/<digest>/<n>.bin (default <repo>/runtime/prod_site/data)
  --browser B         chromium, firefox, webkit or all (default all): Playwright's bundled browsers, headless and muted
  --chunks a,b,c,d,e,f  six game.iso chunks to store and read (default 87,88,89,90,778,779)
  --json              print the results as JSON
The page stores the chunks through its disc cache, then starts stand-in game workers named as Emscripten names them: two at once
(pool), one later, and two more after those are terminated (a second match). Each loads data_retry.js first, sets onmessage after
it, as the game's workers do, and reads its own chunks with synchronous XHR on its load message. A read counts as a hit when no chunk
file was downloaded for it. Checks, per browser: every read is a hit; no read waits 250 ms or more; no worker's onmessage sees the
port message, and each one's first message is its load message. Exits 1 when a check fails.`;

const args = process.argv.slice(2);
if (args.includes('-h') || args.includes('--help')) { console.log(HELP); process.exit(0); }
const opt = (name, dflt) => { const i = args.indexOf(`--${name}`); return i >= 0 ? args[i + 1] : dflt; };
const web = resolve(opt('web', join(REPO, 'web')));
const pageWeb = resolve(opt('page-web', web)), workerWeb = resolve(opt('worker-web', web));
const data = resolve(opt('data', join(REPO, 'runtime/prod_site/data')));
const chunks = opt('chunks', '87,88,89,90,778,779').split(',').map(Number);
const which = opt('browser', 'all');
const browsers = which === 'all' ? ['chromium', 'firefox', 'webkit'] : [which];
if (chunks.length !== 6 || !existsSync(join(data, 'index.json')) || browsers.some((b) => !['chromium', 'firefox', 'webkit'].includes(b))) {
  console.error(HELP);
  process.exit(2);
}
const checkDir = join(REPO, 'tools/browser_mp_test/disc_helper_check');

// the server: /p/ the page's files, /w/ the workers', each with data/ beside them; /check/ this check's own files and the mark
let downloads = [], marked = false;
const types = { '.html': 'text/html', '.js': 'text/javascript', '.json': 'application/json' };
const server = createServer((req, res) => {
  const path = decodeURIComponent(new URL(req.url, 'http://x').pathname);
  if (path === '/check/mark') { marked = true; downloads = []; res.writeHead(204); res.end(); return; }
  const m = /^\/(p|w|check)\/(.+)$/.exec(path);
  let base = null, rel = null;
  if (m && m[1] === 'check') [base, rel] = [checkDir, m[2]];
  else if (m && m[2].startsWith('data/')) [base, rel] = [data, m[2].slice(5)];
  else if (m) [base, rel] = existsSync(join(checkDir, m[2])) ? [checkDir, m[2]] : [m[1] === 'p' ? pageWeb : workerWeb, m[2]];
  const file = base && resolve(base, rel);
  if (!file || !file.startsWith(resolve(base) + sep) || !existsSync(file) || !statSync(file).isFile()) { res.writeHead(404); res.end(); return; }   // only inside its folder
  if (marked && /\/data\/[0-9a-f]+\/\d+\.bin$/.test(path)) downloads.push(Number(/(\d+)\.bin$/.exec(path)[1]));
  res.writeHead(200, { 'content-type': types[extname(file)] ?? 'application/octet-stream', 'content-length': statSync(file).size,
    'cross-origin-opener-policy': 'same-origin', 'cross-origin-embedder-policy': 'require-corp', 'cache-control': 'no-store' });
  createReadStream(file).pipe(res);
});
await new Promise((ready) => server.listen(0, '127.0.0.1', ready));   // this machine only
const port = server.address().port;

const pw = await loadPlaywright();
const launch = {
  chromium: () => pw.chromium.launch({ ...chromiumOptions({}), args: [...chromiumOptions({}).args, '--mute-audio'] }),
  firefox: () => pw.firefox.launch(firefoxOptions({})),
  webkit: () => pw.webkit.launch({ headless: true }),
};
const all = [];
let failed = false;
const WORKERS = 5, READS = 6;   // page.js: two pool workers, one later (two reads), two after those were terminated
try {
  for (const name of browsers) {
    const browser = await launch[name]();
    let r, timer;
    try {
      const page = await (await browser.newContext()).newPage();
      marked = false;
      downloads = [];
      await page.goto(`http://127.0.0.1:${port}/p/page.html?worker=/w/worker.js&disc=data/game.iso&chunks=${chunks.join(',')}`);
      r = await Promise.race([page.evaluate(() => window.__check),
        new Promise((done) => { timer = setTimeout(() => done({ error: 'timed out after 60 s' }), 60000); })]);
      r ??= { error: 'the page set no window.__check' };
    } catch (e) {
      r = { error: String(e?.message ?? e) };
    } finally {
      clearTimeout(timer);
    }
    const version = browser.version();
    await browser.close();
    const workers = (r.runs ?? []).flatMap((run) => run.workers);
    const reads = workers.flatMap((w) => w.reads.map((x) => ({ ...x, worker: w.label, hit: !downloads.includes(x.chunk) })));
    const checks = {
      isolated: r.isolated === true,
      'every read a hit': reads.length === READS && reads.every((x) => x.hit && x.status === 206 && x.bytes === 1048576),
      'no read waits 250 ms': reads.length === READS && reads.every((x) => x.ms < 250),
      'onmessage never sees the port, its first message is load': workers.length === WORKERS
        && workers.every((w) => w.seen[0] === 'cmd,url,chunks' && !w.seen.some((s) => /wotmDiscPort/.test(s))),
    };
    if (r.error || Object.values(checks).some((ok) => !ok)) failed = true;
    all.push({ browser: name, version, error: r.error ?? null, checks, reads, hitsReported: (r.runs ?? []).map((run) => run.hits) });
  }
} finally {
  server.close();
}
if (args.includes('--json')) console.log(JSON.stringify(all, null, 2));
else for (const b of all) {
  console.log(`${b.browser} ${b.version}${b.error ? `: ${b.error}` : ''}`);
  for (const x of b.reads) console.log(`  ${x.worker.padEnd(15)} chunk ${String(x.chunk).padStart(4)}: ${x.hit ? 'hit ' : 'miss'} ${x.ms.toFixed(1).padStart(6)} ms`);
  console.log(`  hits the workers reported, per run: ${b.hitsReported.join(', ')}`);
  for (const [k, ok] of Object.entries(b.checks)) console.log(`  ${ok ? 'ok  ' : 'FAIL'} ${k}`);
}
process.exitCode = failed ? 1 : 0;
