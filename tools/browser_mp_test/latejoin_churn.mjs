// ABOUTME: SPIKE (not for merge): where two late-join snapshots (latejoin_spike.mjs's .snap.gz files) differ: bytes changed per piece and,
// ABOUTME: in the RAM pieces, per 256 KB block of guest address, to see what a delta transfer would have to carry.

import { readFileSync } from 'node:fs';
import { gunzipSync } from 'node:zlib';

const [a, b] = process.argv.slice(2);
if (!a || !b) { console.log('Usage: node tools/browser_mp_test/latejoin_churn.mjs <older.snap.gz> <newer.snap.gz>'); process.exit(2); }

function parse(file) {
  const buf = gunzipSync(readFileSync(file));
  let at = 4;
  const u64 = () => { const v = Number(buf.readBigUInt64LE(at)); at += 8; return v; };
  const frame = u64(), n = u64(), ends = [];
  for (let i = 0; i < n; i++) ends.push(u64());
  const size = u64(), bytes = buf.subarray(at, at + size);
  at += size;
  const blobs = [];
  for (let k = u64(); k > 0; k--) { const s = u64(); blobs.push(buf.subarray(at, at + s)); at += s; }
  return { frame, ends, bytes, blobs };
}

const A = parse(a), B = parse(b);
const names = ['guest RAM (32 MB)', 'upper RAM', 'scratchpad', 'CPU context', 'VU0 data'];
console.log(`frames ${A.frame} -> ${B.frame}; pieces ${A.ends.length}/${B.ends.length}; blobs ${A.blobs.length}/${B.blobs.length} (${B.blobs.map((x) => x.length).join(', ')} B)`);
let from = 0;
for (let i = 0; i < B.ends.length; i++) {
  const s = from, e = B.ends[i], ea = A.ends[i];
  let changed = 0;
  for (let j = s; j < e; j++) if (j >= ea || A.bytes[j] !== B.bytes[j]) changed++;
  if (changed || i < 2) console.log(`piece ${i} ${names[i] ?? ''}: ${e - s} B, ${changed} changed${ea - (i ? A.ends[i - 1] : 0) !== e - s ? ' (size differs)' : ''}`);
  if (i === 0) {   // guest RAM: blocks of 256 KB by address
    const rows = [];
    for (let blk = 0; blk < (e - s) / 0x40000; blk++) {
      let c = 0;
      for (let j = s + blk * 0x40000; j < s + (blk + 1) * 0x40000; j++) c += A.bytes[j] !== B.bytes[j] ? 1 : 0;
      if (c > 0x4000) rows.push(`0x${(blk * 0x40000).toString(16).padStart(7, '0')}: ${(c / 1024).toFixed(0)} KB`);
    }
    console.log(`  blocks with over 16 KB changed: ${rows.join(', ')}`);
  }
  from = e;
}
// the delta a joiner would need when it rebuilt the older state itself: each piece XOR the older one when its size is the same,
// else the newer piece whole; blobs (stream samples read from the disc) as references, not content
const parts = [];
let s0 = 0;
for (let i = 0; i < B.ends.length; i++) {
  const sa = i ? A.ends[i - 1] : 0, pa = A.bytes.subarray(sa, A.ends[i]), pb = B.bytes.subarray(s0, B.ends[i]);
  if (pa.length === pb.length) { const x = Buffer.alloc(pb.length); for (let j = 0; j < pb.length; j++) x[j] = pa[j] ^ pb[j]; parts.push(x); }
  else parts.push(Buffer.from(pb));
  s0 = B.ends[i];
}
const delta = Buffer.concat(parts);
const { gzipSync, brotliCompressSync, constants } = await import('node:zlib');
console.log(`delta of the pieces (blobs by reference): gzip ${gzipSync(delta, { level: 9 }).length} B, brotli ${brotliCompressSync(delta, { params: { [constants.BROTLI_PARAM_QUALITY]: 9 } }).length} B`);
// the same with only page hashes of the older state kept: every 4 KB page whose bytes differ goes whole (pieces of another size whole)
const pages = [];
let s1 = 0, nPages = 0;
for (let i = 0; i < B.ends.length; i++) {
  const sa = i ? A.ends[i - 1] : 0, pa = A.bytes.subarray(sa, A.ends[i]), pb = B.bytes.subarray(s1, B.ends[i]);
  if (pa.length !== pb.length) pages.push(Buffer.from(pb));
  else for (let p = 0; p < pb.length; p += 4096) {
    const q = Math.min(p + 4096, pb.length);
    if (!pa.subarray(p, q).equals(pb.subarray(p, q))) { pages.push(Buffer.from(pb.subarray(p, q))); nPages++; }
  }
  s1 = B.ends[i];
}
const paged = Buffer.concat(pages);
console.log(`changed 4 KB pages: ${nPages} (${paged.length} B), brotli ${brotliCompressSync(paged, { params: { [constants.BROTLI_PARAM_QUALITY]: 9 } }).length} B`);
const blobBytes = B.blobs.reduce((n, x) => n + x.length, 0);
console.log(`whole newer snapshot without blobs: ${B.bytes.length} B, gzip ${gzipSync(B.bytes, { level: 6 }).length} B; blobs ${blobBytes} B`);
