// ABOUTME: The voice relay is closed: a local coturn configured as the production one (lib/voice_relay.mjs) is driven with coturn's own
// ABOUTME: test client. It relays between its own addresses only, and refuses other peers, old or forged credentials, and STUN.
// Usage: node tools/browser_mp_test/voice_relay_check.mjs   (needs coturn's turnserver, turnutils_uclient and turnutils_peer: brew install coturn)
import { spawn, spawnSync } from 'node:child_process';
import { mkdtempSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import os from 'node:os';
import { freePort } from './lib/infra.mjs';
import { startRelay } from './lib/voice_relay.mjs';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push([name, ok]); console.log(`${ok ? 'ok     ' : 'FAILED '} ${name}${ok || !detail ? '' : ': ' + detail}`); };

const work = mkdtempSync(join(os.tmpdir(), 'voice-relay-check-'));
const relay = await startRelay(work);
const peerPort = await freePort();
const peer = spawn('turnutils_peer', ['-L', '127.0.0.1', '-p', String(peerPort)], { stdio: 'ignore' });   // an echo peer on an allowed address
process.on('exit', () => { peer.kill(); relay.stop(); });

// coturn's client: allocates with `cred`, binds a channel to `peerIp`:`peerPort` and sends 3 messages through it; its output
function uclient(cred, peerIp, ms = 6000) {
  const r = spawnSync('gtimeout', [String(ms / 1000), 'turnutils_uclient', '-u', cred.username, '-w', cred.credential, '-p', String(relay.turnPort), '-e', peerIp,
    '-r', String(peerPort), '-n', '3', '-c', '-X', '127.0.0.1'], { encoding: 'utf8' });
  return `${r.stdout}${r.stderr}`;
}
const turnLog = () => readFileSync(relay.turnLog, 'utf8');
const relayed = (out) => /Total lost packets 0 \(0\.000000%\)/.test(out);

try {
  await sleep(1000);
  const good = relay.credential();
  check('a credential minted as wotm_server mints it relays to an allowed peer (its own relay address)', relayed(uclient(good, '127.0.0.1')));
  // anything else is refused before a byte goes out: another loopback address, a private range, a public address (TEST-NET)
  for (const ip of ['127.0.0.2', '10.0.0.5', '192.168.1.1', '203.0.113.1']) {
    const out = uclient(relay.credential(), ip);
    check(`a peer outside the relay's own addresses is refused: ${ip}`, /error 403/.test(out) && !relayed(out), out.split('\n').slice(-3).join(' | '));
  }
  check('coturn logged each refusal as 403 Forbidden IP', (turnLog().match(/error 403: Forbidden IP/g) ?? []).length >= 4);

  const expired = relay.credential(-60);
  const before = (turnLog().match(/error 401: Unauthorized/g) ?? []).length;
  check('an expired credential relays nothing', !relayed(uclient(expired, '127.0.0.1', 4000)));
  const forged = { ...relay.credential(), credential: 'AAAAAAAAAAAAAAAAAAAAAAAAAAA=' };
  check('a forged password relays nothing', !relayed(uclient(forged, '127.0.0.1', 4000)));
  check('coturn refused both as 401 Unauthorized', (turnLog().match(/error 401: Unauthorized/g) ?? []).length > before);

  const stun = spawnSync('gtimeout', ['8', 'turnutils_stunclient', '-p', String(relay.turnPort), '127.0.0.1'], { encoding: 'utf8' });
  check('no STUN: the relay answers no binding request', /STUN receive timeout/.test(`${stun.stdout}${stun.stderr}`), `${stun.stdout}${stun.stderr}`.slice(-200));
} catch (e) {
  check('the run', false, e.stack || e.message);
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed} of ${results.length} checks passed (logs: ${work})`);
process.exit(failed ? 1 : 0);
