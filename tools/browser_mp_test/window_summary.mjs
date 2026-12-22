// ABOUTME: Reads a match's diagnostics files (a latency.mjs run's diag folder) and prints, per player, its first diag window of the fight
// ABOUTME: and its worst: delay, input latency, the game's waits for the network, its frame rate and its longest frame. Usage below.
import { readdirSync, readFileSync, realpathSync } from 'node:fs';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const USAGE = `usage: node tools/browser_mp_test/window_summary.mjs <diag folder> [--json]
  Reads every *.log in the folder and below (wotm_server --diag-dir files): the pages' periodic reports (src=client why=periodic) of the
  fight (frame above 0: the window before it is left out). Per player:
  first  the fight's first window: delay (frames), lat_ms (median input latency of its presses), wait_ms (the game's waits for the
         network), gfps
  worst  over its windows: lat_max_ms (the slowest press), the most wait_ms in one, the lowest gfps, raf_max_ms (the longest frame)
  wait   wait_tot_ms of its last window: all the game's waits for the network
  --json   one JSON object instead of the table`;

function fields(line) {
  const out = {};
  for (const word of line.split(' ')) {
    const eq = word.indexOf('=');
    if (eq > 0) out[word.slice(0, eq)] = word.slice(eq + 1);
  }
  return out;
}

// `text`: a diag file's lines. Returns {name: {windows, first: {delay, lat, wait, gfps}, worst: {latMax, wait, gfps, frameMs}, waitTotal}},
// added to `players` (the earlier files' summary, to read a folder of them in order)
export function windowSummary(text, players = {}) {
  for (const line of text.split(/\r?\n/)) {
    const f = fields(line);
    if (f.src !== 'client' || f.why !== 'periodic' || !f.player || !(Number(f.frame ?? 0) > 0)) continue;
    const p = (players[f.player] ??= { windows: 0, first: null, worst: { latMax: 0, wait: 0, gfps: Infinity, frameMs: 0 }, waitTotal: 0 });
    const lat = f.lat_ms !== undefined ? Number(f.lat_ms) : null, wait = Number(f.wait_ms ?? 0), gfps = f.gfps !== undefined ? Number(f.gfps) : null;
    ++p.windows;
    if (!p.first) p.first = { delay: Number(f.delay ?? 0), lat, wait, gfps };
    p.worst.latMax = Math.max(p.worst.latMax, Number(f.lat_max_ms ?? 0));
    p.worst.wait = Math.max(p.worst.wait, wait);
    if (f.gfps !== undefined) p.worst.gfps = Math.min(p.worst.gfps, gfps);
    p.worst.frameMs = Math.max(p.worst.frameMs, Number(f.raf_max_ms ?? 0));
    if (f.wait_tot_ms !== undefined) p.waitTotal = Number(f.wait_tot_ms);
  }
  return players;
}

function main() {
  const args = process.argv.slice(2);
  if (!args.length || args.includes('-h') || args.includes('--help')) {
    console.log(USAGE);
    process.exit(args.length ? 0 : 2);
  }
  const dir = args.find((a) => !a.startsWith('--'));
  if (!dir) {
    console.log(USAGE);
    process.exit(2);
  }
  const files = readdirSync(dir, { recursive: true }).map(String).filter((f) => f.endsWith('.log')).sort();
  if (!files.length) {
    console.error(`window_summary: no .log files in ${dir}`);
    process.exit(1);
  }
  const all = {};
  for (const f of files) windowSummary(readFileSync(join(dir, f), 'utf8'), all);
  if (args.includes('--json')) return console.log(JSON.stringify(all, null, 2));
  const col = (v, w) => String(v ?? '-').padStart(w);
  console.log('player   windows | first: delay lat_ms wait_ms gfps | worst: lat_max_ms wait_ms gfps raf_max_ms | wait_tot_ms');
  for (const [name, p] of Object.entries(all))
    console.log(`${name.padEnd(8)} ${col(p.windows, 7)} | ${col(p.first?.delay, 12)} ${col(p.first?.lat, 6)} ${col(p.first?.wait, 7)} ${col(p.first?.gfps, 4)} | ` +
      `${col(p.worst.latMax, 17)} ${col(p.worst.wait, 7)} ${col(p.worst.gfps === Infinity ? null : p.worst.gfps, 4)} ${col(p.worst.frameMs, 10)} | ${col(p.waitTotal, 11)}`);
}

function isMain() {
  try {
    return Boolean(process.argv[1]) && import.meta.url === pathToFileURL(realpathSync(process.argv[1])).href;
  } catch {
    return false;   // argv[1] is no file (node -e, node -): imported, not run
  }
}

if (isMain()) main();
