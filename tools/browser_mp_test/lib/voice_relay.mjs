// ABOUTME: The voice checks' relay: a local coturn on 127.0.0.1 and, in Cloudflare mode, a stand-in of Cloudflare's TURN API that mints
// ABOUTME: coturn credentials, so wotm_server's real Cloudflare path (curl, parsing, renewal) runs end to end without a Cloudflare account.
import { spawn } from 'node:child_process';
import { createHmac, randomBytes } from 'node:crypto';
import { chmodSync, openSync, rmSync, writeFileSync } from 'node:fs';
import http from 'node:http';
import { join } from 'node:path';
import { freePort } from './infra.mjs';

// Starts coturn (and the API stand-in with `mode` 'cloudflare'); returns { serverArgs (the wotm_server flags), turnLog, requests (what
// the API stand-in was asked), stop() }. Secrets live in `work`, mode 600, and are deleted by stop()
export async function startRelay(work, mode = 'cloudflare') {
  const turnPort = await freePort();
  // relay ports of its own, away from another run's: a browser allocates once per network interface and URL, so a mesh of 8 needs
  // a few hundred
  const relayBase = 40000 + Math.floor(Math.random() * 20) * 1000;
  const secret = randomBytes(24).toString('hex');
  const files = [];
  const secretFile = (name, value) => {
    const f = join(work, name);
    writeFileSync(f, value + '\n');
    chmodSync(f, 0o600);
    files.push(f);
    return f;
  };
  // relays only to its own relay addresses (both ends are relay only), as tools/voice/turnserver.conf.in does; in Cloudflare mode its users
  // are <expiry>-<id>, plain words like Cloudflare's, so the server's revoke requests go out
  const turnConf = secretFile('turnserver.conf', [
    'listening-ip=127.0.0.1', 'relay-ip=127.0.0.1', `listening-port=${turnPort}`, `min-port=${relayBase}`, `max-port=${relayBase + 999}`,
    'use-auth-secret', ...(mode === 'cloudflare' ? ['rest-api-separator=-'] : []), `static-auth-secret=${secret}`, 'realm=wotlane.test', 'fingerprint', 'no-tls', 'no-dtls', 'no-cli', 'no-tcp-relay',
    'no-multicast-peers', 'allow-loopback-peers', 'denied-peer-ip=0.0.0.0-255.255.255.255', 'allowed-peer-ip=127.0.0.1',
    'user-quota=64', 'total-quota=2048', 'max-bps=16000', 'log-file=stdout', 'simple-log', 'verbose', '',
  ].join('\n'));
  const turnLog = join(work, 'turn.log');
  const children = [spawn('turnserver', ['-c', turnConf], { stdio: ['ignore', openSync(turnLog, 'w'), openSync(turnLog, 'a')] })];
  const turnUrl = `turn:127.0.0.1:${turnPort}?transport=udp`;
  const requests = [];
  let api = null, serverArgs;
  if (mode === 'coturn') {
    serverArgs = ['--turn-secret-file', secretFile('turn.secret', secret), '--turn-urls', turnUrl, '--turn-ttl', '600'];
  } else {
    // Cloudflare's generate-ice-servers, answered with a coturn credential (shared-secret scheme) for the asked ttl
    const keyId = 'testkey' + randomBytes(4).toString('hex'), token = randomBytes(16).toString('hex');
    api = http.createServer((req, res) => {
      let body = '';
      req.on('data', (d) => { body += d; });
      req.on('end', () => {
        requests.push({ method: req.method, url: req.url, auth: req.headers.authorization, body });
        if (req.method !== 'POST' || req.url !== `/v1/turn/keys/${keyId}/credentials/generate-ice-servers` || req.headers.authorization !== `Bearer ${token}`) {
          res.writeHead(401, { 'content-type': 'application/json' });
          return res.end('{"errors":[{"message":"unauthorized"}]}');
        }
        const ttl = Number(JSON.parse(body).ttl) || 600;
        const username = `${Math.floor(Date.now() / 1000) + ttl}-cf${randomBytes(4).toString('hex')}`;
        const credential = createHmac('sha1', secret).update(username).digest('base64');
        res.writeHead(201, { 'content-type': 'application/json' });
        res.end(JSON.stringify({ iceServers: [{ urls: [`stun:127.0.0.1:${turnPort}`] }, { urls: [turnUrl], username, credential }] }));
      });
    });
    await new Promise((r) => api.listen(0, '127.0.0.1', r));
    serverArgs = ['--turn-cloudflare-key-file', secretFile('cf.key', keyId), '--turn-cloudflare-secret-file', secretFile('cf.secret', token),
      '--turn-cloudflare-url', `http://127.0.0.1:${api.address().port}`, '--turn-ttl', '600'];
  }
  return {
    serverArgs, turnLog, requests,
    stop() {
      for (const c of children) c.kill();
      api?.close();
      for (const f of files) rmSync(f, { force: true });   // the run's secrets go with it
    },
  };
}
