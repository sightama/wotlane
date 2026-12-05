// ABOUTME: Measures what the game's audio puts out: the loudness (RMS and peak) of what the audio worklet played, which the page keeps in
// ABOUTME: Module.wotmAudio, or of every buffer of the ScriptProcessor raylib's web audio uses (a probe in the page), over a window of time.
import { sleep } from './player.mjs';

// Installed before the game makes its audio context (a context init script). Counts the samples the game's own handler wrote into
// each output buffer; the page's `window.__audio` holds the running sums.
export function audioProbe() {
  window.__audio = { n: 0, sumSquares: 0, peak: 0, buffers: 0 };
  const Context = window.AudioContext || window.webkitAudioContext;
  if (!Context) return;
  const make = Context.prototype.createScriptProcessor;
  Context.prototype.createScriptProcessor = function (...args) {
    const node = make.apply(this, args);
    let handler = null;
    Object.defineProperty(node, 'onaudioprocess', { configurable: true, get: () => handler, set: (f) => { handler = f; } });
    node.addEventListener('audioprocess', (e) => {
      if (handler) handler.call(node, e);
      const a = window.__audio;
      ++a.buffers;
      for (let c = 0; c < e.outputBuffer.numberOfChannels; c++) {
        const d = e.outputBuffer.getChannelData(c);
        for (let i = 0; i < d.length; i++) {
          a.sumSquares += d[i] * d[i];
          ++a.n;
          const m = Math.abs(d[i]);
          if (m > a.peak) a.peak = m;
        }
      }
    });
    return node;
  };
}

// The loudness of the game's output over the next `ms`: { rms, peak, buffers } (rms -1 when no buffer came)
export async function listen(page, ms) {
  const mark = () => page.evaluate(() => { const a = window.Module?.wotmAudio; return a ? { frames: a.frames, sumSquares: a.sumSquares, buffers: a.buffers, peak: a.peak } : null; });
  if (await page.evaluate(() => { const a = window.Module?.wotmAudio; if (a) a.peak = 0; return !!a; })) {   // the worklet counts on the audio thread
    const before = await mark();
    await sleep(ms);
    const a = await mark();
    const frames = a.frames - before.frames;
    return { rms: frames ? Math.sqrt((a.sumSquares - before.sumSquares) / (2 * frames)) : -1, peak: a.peak, buffers: a.buffers - before.buffers };
  }
  await page.evaluate(() => { window.__audio = { ...window.__audio, n: 0, sumSquares: 0, peak: 0, buffers: 0 }; });
  await sleep(ms);
  const a = await page.evaluate(() => window.__audio);
  return { rms: a.n ? Math.sqrt(a.sumSquares / a.n) : -1, peak: a.peak, buffers: a.buffers };
}
