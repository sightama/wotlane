// ABOUTME: Compares per-frame state hash files written by async_ab.mjs --mode hash (WOTM_STATEHASH records) and reports the first frame
// ABOUTME: and 128 KB block that differ, or that every frame in common is identical. Exit status 1 on any difference.
import { readFileSync } from 'node:fs';

const RECORD = 2064;   // u32 index, u32 g_frame, u64 total, 256 x u64 block hashes (native/runtime/wotm_sync.inc FrameHash)

if (process.argv.length < 4 || process.argv[2] === '-h' || process.argv[2] === '--help') {
  console.log('usage: node tools/browser_mp_test/async_ab_compare.mjs <a.hash> <b.hash> [<c.hash> ...]\n  Every file against the first.');
  process.exit(process.argv.length < 4 ? 2 : 0);
}

const files = process.argv.slice(2).map((p) => ({ p, buf: readFileSync(p) }));
const base = files[0];
let code = 0;
for (const f of files.slice(1)) {
  const n = Math.min(Math.floor(base.buf.length / RECORD), Math.floor(f.buf.length / RECORD));
  let bad = -1;
  for (let i = 0; i < n && bad < 0; i++) {
    if (!base.buf.subarray(i * RECORD, (i + 1) * RECORD).equals(f.buf.subarray(i * RECORD, (i + 1) * RECORD))) bad = i;
  }
  if (bad < 0) console.log(`${f.p} vs ${base.p}: ${n} frames, all state hashes identical (last frame index ${base.buf.readUInt32LE((n - 1) * RECORD)})`);
  else {
    code = 1;
    const a = base.buf.subarray(bad * RECORD), b = f.buf.subarray(bad * RECORD);
    const blocks = [];
    for (let k = 0; k < 256; k++) if (!a.subarray(16 + k * 8, 24 + k * 8).equals(b.subarray(16 + k * 8, 24 + k * 8))) blocks.push(k);
    console.log(`${f.p} vs ${base.p}: DIFFER at record ${bad} (frame index ${a.readUInt32LE(0)}, g_frame ${a.readUInt32LE(4)} vs ${b.readUInt32LE(4)}); ${blocks.length} blocks differ: ${blocks.slice(0, 16).join(',')}`);
  }
}
process.exit(code);
