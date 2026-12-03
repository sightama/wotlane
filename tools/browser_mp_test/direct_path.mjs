// ABOUTME: Checks which path a page's lobby takes to wotm_server (the direct hostname or the proxied site) in a headless, muted browser:
// ABOUTME: a direct path that answers is used, one that does not falls back to the proxied site, and the server's join event says which.
import { mkdirSync, readdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { REPO, freePort, launchBrowsers, loadPlaywright, startLocal } from './lib/infra.mjs';
import { Player } from './lib/player.mjs';

const USAGE = `Usage: node tools/browser_mp_test/direct_path.mjs --site <web_dist> --data <folder with game.iso> [--server <wotm_server>] [--out <dir>]
Starts a local wotm_server and site, then opens the page three times (headless Chromium, muted): ?path=direct with the direct host
pointing at the server, ?path=direct with it pointing at a closed port (the page must fall back), and ?path=proxied. Each hosts a lobby;
the server's join diagnostics must say via=direct, via=fallback and via=proxied. Exit 1 on any mismatch.`;

const args = process.argv.slice(2);
const opt = (name, fallback) => (args.includes(name) ? args[args.indexOf(name) + 1] : fallback);
if (args.includes('--help') || !opt('--site') || !opt('--data')) {
  console.log(USAGE);
  process.exit(args.includes('--help') ? 0 : 2);
}
const out = opt('--out', join(REPO, 'runtime/direct_path', new Date().toISOString().replace(/[:.]/g, '-')));
const diagDir = join(out, 'diag');
mkdirSync(diagDir, { recursive: true });

const local = await startLocal({ site: opt('--site'), data: opt('--data'), server: opt('--server', join(REPO, 'native/net/build/wotm_server')), outDir: out, diagDir });
const pw = await loadPlaywright();
const [browser] = await launchBrowsers(pw, { n: 1, browser: 'chromium' });
const deadPort = await freePort();
const base = local.pageUrl;   // .../?server=ws://127.0.0.1:<ws>
const wsBase = `ws://127.0.0.1:${local.wsPort}`;
const cases = [
  { name: 'Direct', query: `&path=direct&direct=${wsBase}`, via: 'direct' },
  { name: 'Fallback', query: `&path=direct&direct=ws://127.0.0.1:${deadPort}`, via: 'fallback' },
  { name: 'Proxied', query: '&path=proxied', via: 'proxied' },
];
let failed = false;
try {
  for (const c of cases) {
    const player = await Player.open(browser, { name: c.name, index: 0, url: base + c.query });
    const lobby = await player.host();
    const seen = await waitForJoin(c.name);
    const ok = lobby.joined && seen.includes(`via=${c.via}`);
    console.log(`${ok ? 'PASS' : 'FAIL'} ${c.name}: lobby ${lobby.joined ? lobby.code : `not joined (${lobby.msg})`}, server saw ${seen.match(/via=\S+/)?.[0] ?? 'no join'}`);
    failed ||= !ok;
    await player.context.close();
  }
} finally {
  await browser.close();
  await local.stop();
}
process.exit(failed ? 1 : 0);

// the join line of `name` in the server's diagnostics files (written as the lobby is joined)
async function waitForJoin(name) {
  for (let i = 0; i < 50; i++) {
    for (const f of readdirSync(diagDir)) {
      const line = readFileSync(join(diagDir, f), 'utf8').split('\n').find((l) => l.includes(`event=join player=${name} `));
      if (line) return line;
    }
    await new Promise((r) => setTimeout(r, 100));
  }
  return '';
}
