// ABOUTME: A local copy of the public site for load timing: Caddy with the deploy owner's own Caddyfile (headers, brotli copies, the
// ABOUTME: versioned /b/<page id>/ layout, the disc as chunk files), plus a build that is a later deploy of the same wasm.
import { spawn, execFileSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync, copyFileSync, openSync, readdirSync, statSync } from 'node:fs';
import { join } from 'node:path';
import { createHash } from 'node:crypto';
import { homedir } from 'node:os';
import { freePort, REPO } from './infra.mjs';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
export const COORD = process.env.WOTLANE_COORD || join(homedir(), 'projects/wotlane-coord');
const sh = (cmd, args, opts = {}) => execFileSync(cmd, args, { encoding: 'utf8', stdio: ['ignore', 'pipe', 'inherit'], ...opts });

// the dist as a later deploy would ship it when only a page script changed: the same wotm.wasm and wotm.js, another page id (the hash
// of every file) and the entry page that opens it. Returns the new dist's folder
export function laterDeploy(dist, out, note) {
  rmSync(out, { recursive: true, force: true });
  cpSync(dist, out, { recursive: true });
  writeFileSync(join(out, 'deploy_note.txt'), `${note}\n`);
  const version = JSON.parse(readFileSync(join(out, 'version.json'), 'utf8'));
  const page = sh('sh', [join(REPO, 'tools/page_id.sh'), out, version.build, version.sim]).trim();
  const entry = readFileSync(join(out, 'entry.html'), 'utf8').replaceAll(`b/${version.page}/`, `b/${page}/`);
  writeFileSync(join(out, 'entry.html'), entry);
  writeFileSync(join(out, 'version.json'), JSON.stringify({ ...version, page }) + '\n');
  return out;
}

// splits the disc into the site's chunk files (scripts/split_disc.py) in `dataDir`, which holds game.iso and SCUS_971.97 (links will do)
export function ensureChunks(dataDir) {
  if (existsSync(join(dataDir, 'index.json'))) return;
  sh('python3', ['-I', join(COORD, 'scripts/split_disc.py'), dataDir, 'game.iso', 'SCUS_971.97']);
}

// brotli copies (-q 11, as the deploy makes them, kept only when smaller) of the chunks in `wanted` ({file name: [chunk numbers]})
export function ensureBrotli(dataDir, wanted) {
  const index = JSON.parse(readFileSync(join(dataDir, 'index.json'), 'utf8'));
  const jobs = [];
  for (const [name, chunks] of Object.entries(wanted)) {
    const digest = index.files[name].digest;
    for (const n of chunks) {
      const raw = join(dataDir, digest, `${n}.bin`);
      if (!existsSync(raw) || existsSync(`${raw}.br`) || existsSync(`${raw}.raw`)) continue;
      jobs.push(raw);
    }
  }
  const workers = 6;
  const run = (raw) => {
    sh('brotli', ['-f', '-q', '11', '-o', `${raw}.br.tmp`, raw]);
    if (statSync(`${raw}.br.tmp`).size >= statSync(raw).size) { rmSync(`${raw}.br.tmp`); writeFileSync(`${raw}.raw`, ''); }   // left raw
    else sh('mv', [`${raw}.br.tmp`, `${raw}.br`]);
  };
  return Promise.all(Array.from({ length: workers }, async (_, w) => { for (let i = w; i < jobs.length; i += workers) { await sleep(0); run(jobs[i]); } }));
}

// the Caddyfile for this Mac: the deploy owner's, with the site on a plain-HTTP port of any host (the throttle proxy's Host header is
// its own) and without the www and old-host redirects. Every edit must match or this throws, so a changed Caddyfile is noticed.
// `tls`: HTTPS on localhost with Caddy's own certificate instead (HTTP/2, as the edge serves the site; the browser must ignore the
// certificate). `sockets`: the port of the wotm_server WebSockets that /lobby and /match go to, as on the site.
export function localCaddyfile(port, { tls = false, sockets = 0 } = {}) {
  let text = readFileSync(join(COORD, 'web/Caddyfile'), 'utf8');
  const edit = (from, to) => { if (!text.includes(from)) throw new Error(`the coord Caddyfile no longer has: ${from.trim().split('\n')[0]}`); text = text.replace(from, to); };
  edit('{\n\tservers {', tls ? '{\n\tskip_install_trust\n\tservers {' : '{\n\tauto_https off\n\tservers {');
  edit('\n{$WOTLANE_HOST} {', tls ? `\nhttps://localhost:${port} {\n\ttls internal\n` : `\n:${port} {`);
  if (sockets) edit('reverse_proxy 127.0.0.1:7780 {', `reverse_proxy 127.0.0.1:${sockets} {`);
  edit(/\nwww\.\{\$WOTLANE_HOST\} \{[\s\S]*?\n\}\n/.exec(text)?.[0] ?? 'www-block-missing', '\n');
  edit(/\n\{\$WOTLANE_OLD_HOST\} \{[\s\S]*?\n\}\n/.exec(text)?.[0] ?? 'old-block-missing', '\n');
  return text;
}

// Lays the builds out as the site's web root (site_layout.sh), makes the wasm's brotli copy once per distinct wasm, and serves it all
// with Caddy. `dists`: web dist folders, the last one the newest (its entry page is /); `tls` and `sockets` as in localCaddyfile.
// Returns { port, root, spki, stop() }: `spki`, with tls, is the base64 SHA-256 of the certificate's public key (Chromium's
// --ignore-certificate-errors-spki-list takes it, and unlike a certificate error ignored it keeps the HTTP cache on).
export async function startProdSite({ dists, data, outDir, tls = false, sockets = 0 }) {
  const root = join(outDir, 'root');
  rmSync(root, { recursive: true, force: true });
  mkdirSync(join(root, 'web/b'), { recursive: true });
  symlinkData(data, join(root, 'data'));
  const brCache = new Map();   // wasm sha -> its .br
  for (const dist of dists) {
    const tmp = join(outDir, 'layout');
    const page = sh('sh', [join(COORD, 'scripts/site_layout.sh'), dist, tmp]).trim().split('\n').pop();
    cpSync(join(tmp, 'b', page), join(root, 'web/b', page), { recursive: true });
    const wasm = JSON.parse(readFileSync(join(dist, 'version.json'), 'utf8')).wasm;
    if (!brCache.has(wasm)) {
      const br = join(outDir, `wotm.${wasm.slice(0, 12)}.wasm.br`);
      if (!existsSync(br)) { sh('brotli', ['-f', '-q', '11', '-o', `${br}.tmp`, join(dist, 'wotm.wasm')]); sh('mv', [`${br}.tmp`, br]); }
      brCache.set(wasm, br);
    }
    copyFileSync(brCache.get(wasm), join(root, 'web/b', page, 'wotm.wasm.br'));
    for (const f of readdirSync(tmp)) if (f !== 'b') cpSync(join(tmp, f), join(root, 'web', f), { recursive: true });
    rmSync(tmp, { recursive: true, force: true });
    sh('python3', ['-I', join(COORD, 'scripts/build_index.py'), join(root, 'web'), page]);
  }
  const port = await freePort();
  const configDir = join(outDir, 'caddy');
  rmSync(configDir, { recursive: true, force: true });
  cpSync(join(COORD, 'web'), configDir, { recursive: true });
  writeFileSync(join(configDir, 'Caddyfile'), localCaddyfile(port, { tls, sockets }));
  const log = openSync(join(outDir, 'caddy.log'), 'w');
  const env = { ...process.env, WOTLANE_HOST: 'unused.localhost', WOTLANE_OLD_HOST: 'unused-old.localhost', WOTLANE_ROOT: root,
    WOTLANE_DATA_MODE: 'open', WOTLANE_DATA_RAW: 'off', XDG_DATA_HOME: join(outDir, 'caddy-data'), XDG_CONFIG_HOME: join(outDir, 'caddy-config') };
  const caddy = spawn('caddy', ['run', '--config', join(configDir, 'Caddyfile'), '--adapter', 'caddyfile'], { stdio: ['ignore', log, log], env });
  const end = Date.now() + 15000;
  for (;;) {
    if (await up(port, tls)) break;
    if (Date.now() > end) { caddy.kill(); throw new Error(`Caddy did not come up (see ${join(outDir, 'caddy.log')})`); }
    await sleep(200);
  }
  const spki = tls ? keyHash(join(outDir, 'caddy-data/caddy/certificates/local/localhost/localhost.crt')) : '';
  return { port, root, spki, stop: async () => { caddy.kill('SIGTERM'); await sleep(300); } };
}

// the root's data/ is the chunk folder by links (the chunk files are big and many)
function symlinkData(data, link) {
  sh('ln', ['-sfn', data, link]);
}

// whether the local site answers /version.json (over HTTPS, Caddy's own certificate is not checked)
async function up(port, tls) {
  if (!tls) {
    try { return (await fetch(`http://127.0.0.1:${port}/version.json`)).ok; } catch { return false; }
  }
  try { return sh('curl', ['-sk', '-o', '/dev/null', '-w', '%{http_code}', `https://localhost:${port}/version.json`]).trim() === '200'; } catch { return false; }
}

// the base64 SHA-256 of a PEM certificate's public key (its SPKI)
function keyHash(certPath) {
  const pub = execFileSync('openssl', ['x509', '-in', certPath, '-pubkey', '-noout']);
  const der = execFileSync('openssl', ['pkey', '-pubin', '-outform', 'der'], { input: pub });
  return createHash('sha256').update(der).digest('base64');
}
