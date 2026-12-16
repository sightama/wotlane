// ABOUTME: Compares two builds' WOTM_FRAMESHOTS captures of the same deterministic fight, frame by frame (pixels that differ, over 2
// ABOUTME: and 8 levels, worst channel, box), and can write each pair and their difference as PNGs to look at.
import { existsSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { basename, dirname, join } from 'node:path';
import { diffRgba, encodePng, parseFrameName } from './lib/framediff.mjs';

const USAGE = `usage: node tools/browser_mp_test/framediff.mjs <A> <B> [--png DIR] [--max-over8 N]
  A, B           capture sets as <folder>/<prefix>: the files <prefix>_<frame asked>_<frame drawn>_<w>x<h>.rgba there
                 (drawbench.mjs --frameshots writes <variant>_<round>_...; a native run writes frameshot_... in its folder)
  --png DIR      writes a_<A prefix>_<frame>.png, b_<B prefix>_<frame>.png and diff_<frame>.png (the difference times 8) for each pair
  --max-over8 N  exit 1 when a pair has more than N pixels over 8 levels apart (default 0)
Pairs the captures by frame asked and prints how many pairs it compared. A pair whose frames drawn differ (the presentation skipped a
different frame) is reported and not compared. Exit 1 also when a set is empty, a frame asked is in only one set, a pair's sizes differ
(the two runs were not set up alike) or no pair was compared.`;

const args = process.argv.slice(2);
if (args.includes('-h') || args.includes('--help')) { console.log(USAGE); process.exit(0); }
const opt = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args.splice(i, 2)[1] : d; };
const pngDir = opt('--png', '');
const maxOver8 = Number(opt('--max-over8', '0'));
if (args.length !== 2 || !(maxOver8 >= 0)) { console.error(USAGE); process.exit(2); }

function captures(set) {
  const dir = dirname(set), prefix = basename(set);
  if (!existsSync(dir)) return new Map();
  const out = new Map();
  for (const f of readdirSync(dir)) {
    const p = parseFrameName(f);
    if (p && p.prefix === prefix) out.set(p.want, { ...p, path: join(dir, f) });
  }
  return out;
}

const [A, B] = args.map(captures);
let bad = 0, pairs = 0, compared = 0;
if (!A.size || !B.size) { console.error(`no captures in ${!A.size ? args[0] : args[1]}`); process.exit(1); }
if (pngDir) mkdirSync(pngDir, { recursive: true });
for (const want of [...new Set([...A.keys(), ...B.keys()])].sort((x, y) => x - y)) {
  const a = A.get(want), b = B.get(want);
  if (!a || !b) { console.log(`frame ${want}: only in ${a ? args[0] : args[1]}`); ++bad; continue; }
  ++pairs;
  if (a.w !== b.w || a.h !== b.h) { console.log(`frame ${want}: sizes differ, ${a.w}x${a.h} against ${b.w}x${b.h}`); ++bad; continue; }
  if (a.frame !== b.frame) { console.log(`frame ${want}: not compared, drawn ${a.frame} against ${b.frame}`); continue; }
  ++compared;
  const ra = readFileSync(a.path), rb = readFileSync(b.path);
  const d = diffRgba(ra, rb, a.w, a.h);
  const pct = (n) => `${n} (${(100 * n / d.pixels).toFixed(3)}%)`;
  const box = d.box ? `, box ${d.box.x0},${d.box.y0}-${d.box.x1},${d.box.y1}` : '';
  console.log(`frame ${want} (drawn ${a.frame}, ${a.w}x${a.h}): differ ${pct(d.differ)}, over 2 ${d.over2}, over 8 ${d.over8}, worst ${d.worst}${box}` +
    (d.alphaDiffer ? `, alpha only ${d.alphaDiffer}` : ''));
  if (d.over8 > maxOver8) ++bad;
  if (pngDir) {
    const diff = new Uint8Array(ra.length);
    for (let i = 0; i < ra.length; i += 4) {
      for (let c = 0; c < 3; ++c) diff[i + c] = Math.min(255, 8 * Math.abs(ra[i + c] - rb[i + c]));
      diff[i + 3] = 255;
    }
    const opaque = (r) => { const o = Uint8Array.from(r); for (let i = 3; i < o.length; i += 4) o[i] = 255; return o; };
    writeFileSync(join(pngDir, `a_${basename(args[0])}_${want}.png`), encodePng(opaque(ra), a.w, a.h));
    writeFileSync(join(pngDir, `b_${basename(args[1])}_${want}.png`), encodePng(opaque(rb), a.w, a.h));
    writeFileSync(join(pngDir, `diff_${want}.png`), encodePng(diff, a.w, a.h));
  }
}
console.log(`compared ${compared} of ${pairs} frames`);
process.exit(bad || !compared ? 1 : 0);
