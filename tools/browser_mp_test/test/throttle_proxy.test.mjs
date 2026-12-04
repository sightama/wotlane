// ABOUTME: Tests for lib/throttle_proxy.mjs against real local TCP servers: the shared download cap, the one-way delay and the byte counts.
// ABOUTME: Run with `node --test tools/browser_mp_test/test/`. Timing bounds are loose on purpose (a busy Mac adds scheduling noise).
import test from 'node:test';
import assert from 'node:assert/strict';
import { createServer, connect } from 'node:net';
import { startThrottleProxy } from '../lib/throttle_proxy.mjs';

// a server that writes `bytes` zero bytes to every connection and ends it
function sender(bytes) {
  return new Promise((resolve) => {
    const server = createServer((s) => { s.on('error', () => {}); s.end(Buffer.alloc(bytes)); });
    server.listen(0, '127.0.0.1', () => resolve({ server, port: server.address().port }));
  });
}

// connects through the proxy and resolves with { bytes, firstMs, totalMs }
function download(port) {
  return new Promise((resolve, reject) => {
    const t0 = Date.now();
    let bytes = 0, firstMs = 0;
    const c = connect(port, '127.0.0.1');
    c.on('data', (d) => { if (!bytes) firstMs = Date.now() - t0; bytes += d.length; });
    c.on('end', () => resolve({ bytes, firstMs, totalMs: Date.now() - t0 }));
    c.on('error', reject);
  });
}

test('one download takes bytes over the cap', async () => {
  const up = await sender(1_000_000);
  const proxy = await startThrottleProxy({ target: { host: '127.0.0.1', port: up.port }, mbps: 8 });   // 8 Mbit/s = 1 MB/s
  try {
    const r = await download(proxy.port);
    assert.equal(r.bytes, 1_000_000);
    assert.ok(r.totalMs > 800 && r.totalMs < 1600, `took ${r.totalMs} ms`);
  } finally { await proxy.stop(); up.server.close(); }
});

test('parallel downloads share one cap', async () => {
  const up = await sender(500_000);
  const proxy = await startThrottleProxy({ target: { host: '127.0.0.1', port: up.port }, mbps: 8 });
  try {
    const rs = await Promise.all([download(proxy.port), download(proxy.port)]);
    for (const r of rs) assert.equal(r.bytes, 500_000);
    const slowest = Math.max(...rs.map((r) => r.totalMs));
    assert.ok(slowest > 800 && slowest < 1600, `slowest took ${slowest} ms`);
  } finally { await proxy.stop(); up.server.close(); }
});

test('a delay holds back the first byte', async () => {
  const up = await sender(1000);
  const proxy = await startThrottleProxy({ target: { host: '127.0.0.1', port: up.port }, mbps: 0, delayMs: 150 });   // 0 = no cap
  try {
    const r = await download(proxy.port);
    assert.equal(r.bytes, 1000);
    assert.ok(r.firstMs >= 140, `first byte after ${r.firstMs} ms`);
  } finally { await proxy.stop(); up.server.close(); }
});

test('stats count the bytes that went down', async () => {
  const up = await sender(123_456);
  const proxy = await startThrottleProxy({ target: { host: '127.0.0.1', port: up.port }, mbps: 0 });
  try {
    await download(proxy.port);
    assert.equal(proxy.stats().bytesDown, 123_456);
  } finally { await proxy.stop(); up.server.close(); }
});
