// ABOUTME: Reads the voice timelines voice.mjs --trace wrote (trace_<name>.json): one row per sample from `--from` a marked step, with
// ABOUTME: the main thread's lag and frames, audio context states, gain and heard level, and each link's packets in and out since the last row.
// Usage: node tools/browser_mp_test/voice_trace_read.mjs <trace_listener.json> [--speaker <trace_speaker.json>] [--from "<mark text>"] [--seconds 20]
import { readFileSync } from 'node:fs';

const args = process.argv.slice(2);
const arg = (name) => (args.includes(name) ? args[args.indexOf(name) + 1] : null);
if (!args[0] || args[0].startsWith('--')) {
  console.log('usage: node tools/browser_mp_test/voice_trace_read.mjs <trace_listener.json> [--speaker <trace_speaker.json>] [--from "<mark text>"] [--seconds 20]');
  process.exit(2);
}
const listener = JSON.parse(readFileSync(args[0], 'utf8'));
const speaker = arg('--speaker') ? JSON.parse(readFileSync(arg('--speaker'), 'utf8')) : null;
const from = arg('--from'), seconds = Number(arg('--seconds') || 20);

// the listener's clock is the one shown; the speaker's samples are matched by their own marks (each page has its own performance.now)
const markAt = (trace, text) => trace.events.find((e) => e[1] === 'mark' && String(e[2]).includes(text))?.[0];
const t0 = from ? markAt(listener, from) : listener.samples[0]?.t;
if (t0 === undefined) {
  console.log(`no mark containing "${from}"; marks: ${listener.events.filter((e) => e[1] === 'mark').map((e) => e[2]).join(' | ')}`);
  process.exit(1);
}
const s0 = speaker ? (from ? markAt(speaker, from) : speaker.samples[0]?.t) : null;
if (speaker && s0 === undefined) {
  console.log(`the speaker's trace has no mark containing "${from}" (marks only one page made, such as talk, cannot line the two up); its marks: ${speaker.events.filter((e) => e[1] === 'mark').map((e) => e[2]).join(' | ')}`);
  process.exit(1);
}

console.log('events:');
for (const [t, kind, ...rest] of listener.events) if (t >= t0 - 2000 && t <= t0 + seconds * 1000) console.log(`  L ${((t - t0) / 1000).toFixed(2).padStart(7)} ${kind} ${rest.join(' ')}`);
if (speaker) for (const [t, kind, ...rest] of speaker.events) if (t >= s0 - 2000 && t <= s0 + seconds * 1000) console.log(`  S ${((t - s0) / 1000).toFixed(2).padStart(7)} ${kind} ${rest.join(' ')}`);

const inbound = (s) => s.pcs.filter((p) => p.inPk !== undefined);
console.log('\n     t   lag  raf  ctx            gain   level  heard | listener in: pk lost concealed jb(ms) | speaker out: pk sender');
let prev = null, prevS = null;
for (const s of listener.samples) {
  if (s.t < t0 - 1000 || s.t > t0 + seconds * 1000) continue;
  const rel = (s.t - t0) / 1000;
  const sp = speaker?.samples.reduce((best, x) => (Math.abs(x.t - s0 - (s.t - t0)) < Math.abs((best?.t ?? Infinity) - s0 - (s.t - t0)) ? x : best), null);
  const ins = inbound(s).map((p) => {
    const q = prev && inbound(prev).find((x) => x.i === p.i);
    const jb = p.jbEmitted ? ((p.jbDelay / p.jbEmitted) * 1000).toFixed(0) : '-';
    return `#${p.i} ${q ? p.inPk - q.inPk : p.inPk} ${p.inLost ?? '-'} ${q ? p.concealed - q.concealed : p.concealed} ${jb}`;
  }).join(' ');
  const outs = sp ? sp.pcs.map((p) => {
    const q = prevS?.pcs.find((x) => x.i === p.i);
    return `#${p.i} ${q ? p.outPk - q.outPk : p.outPk} ${p.sender}`;
  }).join(' ') : '';
  const num = (v, d = 4) => (v === null || v === undefined ? '-' : Number(v).toFixed(d));
  console.log(`${rel.toFixed(2).padStart(7)} ${String(s.lag).padStart(4)} ${String(prev ? s.raf - prev.raf : 0).padStart(4)}  ${s.ctx.join(',').padEnd(14)} ${num(s.gain, 3)} ${num(s.level)} ${num(s.heard)} | ${ins} | ${outs}`);
  prev = s;
  prevS = sp;
}
