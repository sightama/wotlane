// ABOUTME: A TCP proxy that caps the bytes going down to its clients at one shared rate and delays both directions, so any browser
// ABOUTME: (Firefox has no network emulation) sees the same slow line to a local server. Counts the bytes that went down and up.
import { createServer, connect } from 'node:net';

const TICK_MS = 5;

// Listens on a free local port and forwards each connection to `target`. `mbps` caps the downloads of all connections together
// (0 = no cap), `delayMs` is added once to each direction (a round trip is twice it). Returns { port, stop(), stats() }.
export function startThrottleProxy({ target, mbps = 0, delayMs = 0 }) {
  const bytesPerTick = (mbps * 1e6 / 8) * (TICK_MS / 1000);
  const links = new Set();   // connections with data waiting to go down
  let budget = 0;
  let bytesDown = 0, bytesUp = 0;
  let lastTick = Date.now();

  const timer = setInterval(() => {
    const now = Date.now();
    const ticks = Math.max(1, Math.round((now - lastTick) / TICK_MS));
    lastTick = now;
    if (mbps > 0) budget = Math.min(budget + bytesPerTick * ticks, bytesPerTick * 40);
    drain();
  }, TICK_MS);

  // gives the waiting connections the budget in turn, a slice each, until it or the queues run out
  function drain() {
    let progress = true;
    while (progress && links.size) {
      progress = false;
      const share = mbps > 0 ? Math.max(1, Math.floor(budget / links.size)) : Infinity;
      for (const link of [...links]) {
        if (mbps > 0 && budget < 1) return;
        const take = Math.min(share, mbps > 0 ? Math.floor(budget) : Infinity);
        const chunk = link.take(take);
        if (!chunk) continue;
        budget -= mbps > 0 ? chunk.length : 0;
        progress = true;
        link.send(chunk);
        if (!link.waiting()) links.delete(link);
      }
    }
  }

  const later = (fn) => (delayMs > 0 ? setTimeout(fn, delayMs) : fn());

  const server = createServer((client) => {
    const upstream = connect(target.port, target.host);
    let queue = [];
    let queued = 0;
    let upstreamEnded = false;
    client.on('error', () => upstream.destroy());
    upstream.on('error', () => client.destroy());
    client.on('close', () => { links.delete(link); upstream.destroy(); });

    const link = {
      waiting: () => queued > 0,
      take(n) {
        if (!queued) return null;
        const head = queue[0];
        if (head.length <= n) { queue.shift(); queued -= head.length; return head; }
        queue[0] = head.subarray(n);
        queued -= n;
        return head.subarray(0, n);
      },
      send(chunk) {
        bytesDown += chunk.length;
        later(() => { if (!client.destroyed) client.write(chunk, () => finishIfDone()); });
      },
    };
    const finishIfDone = () => { if (upstreamEnded && !link.waiting() && !client.destroyed) later(() => client.end()); };

    upstream.on('data', (d) => {
      queue.push(d);
      queued += d.length;
      links.add(link);
      if (queued > 1 << 20) upstream.pause();
    });
    const resume = setInterval(() => { if (upstream.isPaused() && queued < 1 << 18) upstream.resume(); }, TICK_MS * 2);
    upstream.on('close', () => clearInterval(resume));
    upstream.on('end', () => {
      upstreamEnded = true;
      const wait = setInterval(() => { if (!link.waiting()) { clearInterval(wait); finishIfDone(); } }, TICK_MS);
    });
    client.on('data', (d) => { bytesUp += d.length; later(() => { if (!upstream.destroyed) upstream.write(d); }); });
    client.on('end', () => later(() => upstream.end()));
  });

  return new Promise((resolve, reject) => {
    server.on('error', reject);
    server.listen(0, '127.0.0.1', () => resolve({
      port: server.address().port,
      stats: () => ({ bytesDown, bytesUp }),
      stop: () => new Promise((done) => { clearInterval(timer); server.close(() => done()); server.closeAllConnections?.(); }),
    }));
  });
}
