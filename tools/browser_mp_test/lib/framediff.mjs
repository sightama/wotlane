// ABOUTME: Compares two raw RGBA frames (WOTM_FRAMESHOTS captures) pixel by pixel and writes a frame as a PNG, for framediff.mjs and
// ABOUTME: drawbench.mjs --frameshots. Pure apart from the zlib it compresses with.
import { crc32, deflateSync } from 'node:zlib';

// How two w x h RGBA frames differ: pixels whose color (R, G or B) differs at all, by more than 2 and by more than 8 levels, the worst
// channel difference, the box around the pixels that differ ({x0, y0, x1, y1}, null when none) and the pixels whose alpha alone differs
// (the frame's alpha is what the GS blends left, not shown)
export function diffRgba(a, b, w, h) {
  if (a.length !== w * h * 4 || b.length !== w * h * 4) throw new Error(`frame sizes differ from ${w}x${h}: ${a.length} and ${b.length} bytes`);
  let differ = 0, over2 = 0, over8 = 0, worst = 0, alphaDiffer = 0;
  let x0 = w, y0 = h, x1 = -1, y1 = -1;
  for (let y = 0, i = 0; y < h; ++y)
    for (let x = 0; x < w; ++x, i += 4) {
      const d = Math.max(Math.abs(a[i] - b[i]), Math.abs(a[i + 1] - b[i + 1]), Math.abs(a[i + 2] - b[i + 2]));
      if (!d) { if (a[i + 3] !== b[i + 3]) ++alphaDiffer; continue; }
      ++differ;
      if (d > 2) ++over2;
      if (d > 8) ++over8;
      if (d > worst) worst = d;
      if (x < x0) x0 = x;
      if (x > x1) x1 = x;
      if (y < y0) y0 = y;
      if (y > y1) y1 = y;
    }
  return { pixels: w * h, differ, over2, over8, worst, box: differ ? { x0, y0, x1, y1 } : null, alphaDiffer };
}

// A w x h RGBA frame as a PNG (8-bit RGBA, rows unfiltered)
export function encodePng(rgba, w, h) {
  const chunk = (type, data) => {
    const len = Buffer.alloc(4);
    len.writeUInt32BE(data.length);
    const body = Buffer.concat([Buffer.from(type, 'latin1'), data]);
    const crc = Buffer.alloc(4);
    crc.writeUInt32BE(crc32(body));
    return Buffer.concat([len, body, crc]);
  };
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(w, 0);
  ihdr.writeUInt32BE(h, 4);
  ihdr.set([8, 6, 0, 0, 0], 8);
  const raw = Buffer.alloc(h * (w * 4 + 1));
  for (let y = 0; y < h; ++y) raw.set(rgba.subarray(y * w * 4, (y + 1) * w * 4), y * (w * 4 + 1) + 1);
  return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', ihdr), chunk('IDAT', deflateSync(raw)), chunk('IEND', Buffer.alloc(0))]);
}

// A capture's file name, <prefix>_<frame asked>_<frame drawn>_<w>x<h>.rgba, as {prefix, want, frame, w, h}; null for any other name
export function parseFrameName(name) {
  const m = /^(.+)_(\d+)_(\d+)_(\d+)x(\d+)\.rgba$/.exec(name);
  return m ? { prefix: m[1], want: Number(m[2]), frame: Number(m[3]), w: Number(m[4]), h: Number(m[5]) } : null;
}
