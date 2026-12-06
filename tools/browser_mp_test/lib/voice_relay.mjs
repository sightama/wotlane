// ABOUTME: The voice checks' relay: a local coturn on 127.0.0.1, locked down as the production one is (tools/voice/turnserver.conf.in), and
// ABOUTME: the wotm_server flags that hand its credentials out.
import { spawn } from 'node:child_process';
import { createHmac, randomBytes } from 'node:crypto';
import { chmodSync, openSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { freePort } from './infra.mjs';

// Starts coturn; returns { serverArgs (the wotm_server flags), turnLog, turnPort, pid, credential(ttlS), stop() }. Secrets live in `work`, mode 600,
// and are deleted by stop()
export async function startRelay(work) {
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
  // relays only to its own relay addresses (both ends are relay only), as tools/voice/turnserver.conf.in does
  const turnConf = secretFile('turnserver.conf', [
    'listening-ip=127.0.0.1', 'relay-ip=127.0.0.1', `listening-port=${turnPort}`, `min-port=${relayBase}`, `max-port=${relayBase + 999}`,
    'use-auth-secret', `static-auth-secret=${secret}`, 'realm=wotlane.test', 'fingerprint', 'no-tls', 'no-dtls', 'no-cli', 'no-stun', 'no-tcp-relay',
    'no-multicast-peers', 'allow-loopback-peers', 'denied-peer-ip=0.0.0.0-255.255.255.255', 'allowed-peer-ip=127.0.0.1',
    'user-quota=28', 'total-quota=500', 'max-bps=10000', 'bps-capacity=5000000', 'log-file=stdout', 'simple-log', 'verbose', '',
  ].join('\n'));
  const turnLog = join(work, 'turn.log');
  const children = [spawn('turnserver', ['-c', turnConf], { stdio: ['ignore', openSync(turnLog, 'w'), openSync(turnLog, 'a')] })];
  const turnUrl = `turn:127.0.0.1:${turnPort}?transport=udp`;
  const serverArgs = ['--turn-secret-file', secretFile('turn.secret', secret), '--turn-urls', turnUrl, '--turn-ttl', '600'];
  return {
    serverArgs, turnLog, turnPort, pid: children[0].pid,
    // a credential as wotm_server mints it (coturn's shared-secret scheme), for a check that talks to the relay itself
    credential(ttlS = 600) {
      const username = `${Math.floor(Date.now() / 1000) + ttlS}:check${randomBytes(4).toString('hex')}`;
      return { username, credential: createHmac('sha1', secret).update(username).digest('base64') };
    },
    stop() {
      for (const c of children) c.kill();
      for (const f of files) rmSync(f, { force: true });   // the run's secrets go with it
    },
  };
}
