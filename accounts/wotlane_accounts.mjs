#!/usr/bin/env node
// ABOUTME: Starts the wotlane accounts service (optional sign-in that keeps a player's saves) on 127.0.0.1 behind Caddy's /api route.
// ABOUTME: Reads its flags and WOTLANE_GOOGLE_CLIENT_ID, refuses unsafe setups, and sweeps expired sessions every hour.
import { isIP } from 'node:net';
import { GoogleKeys } from './google_token.mjs';
import { Store } from './store.mjs';
import { createAccountsServer } from './server.mjs';

const USAGE = `Usage: node accounts/wotlane_accounts.mjs --data DIR [--port 7791] [--bind 127.0.0.1] [--origin https://playwotm.com] [--dev-identity]

  --data DIR        where accounts, saves and sessions are kept (created if missing)
  --port N          port to listen on (default 7791; 0 picks a free one)
  --bind ADDR       address to listen on (default 127.0.0.1)
  --origin URL      the site as players reach it (default https://playwotm.com); Google posts the sign-in to
                    <origin>/api/auth/google, which must be an authorized redirect URI of the OAuth client
  --dev-identity    test sign-in: POST /api/auth/dev signs in as any email, no Google. Only on a loopback address.

Environment:
  WOTLANE_GOOGLE_CLIENT_ID   the OAuth client id of Sign In With Google (public, no secret). Without it, and without
                             --dev-identity, the service has no way to sign in and refuses to start.

Logs go to stderr: one line per refused sign-in and per failure, never an email, a token or an address.
`;

function fail(message) {
  process.stderr.write(`wotlane_accounts: ${message}\n${USAGE}`);
  process.exit(2);
}

function parse(argv) {
  const opts = { port: 7791, bind: '127.0.0.1', origin: 'https://playwotm.com', data: null, devIdentity: false };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    const value = () => (i + 1 < argv.length ? argv[++i] : fail(`${a} needs a value`));
    if (a === '--help' || a === '-h') {
      process.stdout.write(USAGE);
      process.exit(0);
    } else if (a === '--data') opts.data = value();
    else if (a === '--port') {
      opts.port = Number(value());
      if (!Number.isInteger(opts.port) || opts.port < 0 || opts.port > 65535) fail('--port takes a number from 0 to 65535');
    } else if (a === '--bind') opts.bind = value();
    else if (a === '--origin') opts.origin = value().replace(/\/+$/, '');
    else if (a === '--dev-identity') opts.devIdentity = true;
    else fail(`unknown option ${a}`);
  }
  return opts;
}

const loopback = (addr) => addr === 'localhost' || addr === '::1' || (isIP(addr) === 4 && addr.startsWith('127.'));

const opts = parse(process.argv.slice(2));
const clientId = process.env.WOTLANE_GOOGLE_CLIENT_ID || null;
if (!opts.data) fail('--data is required');
if (!clientId && !opts.devIdentity) fail('set WOTLANE_GOOGLE_CLIENT_ID or pass --dev-identity');
if (opts.devIdentity && !loopback(opts.bind)) fail('--dev-identity lets anyone sign in as anyone: it only runs on a loopback address');
if (opts.devIdentity && !/^http:\/\/(localhost|127\.0\.0\.1)(:\d+)?$/.test(opts.origin)) fail('--dev-identity needs a local --origin (http://127.0.0.1:<port>): it must never sit behind the public site');

// one line per entry: control characters (a newline in text a client sent) never start a line of their own
const log = (line) => process.stderr.write(`${String(line).replace(/[\u0000-\u001f\u007f]+/g, ' ')}\n`);
process.on('unhandledRejection', (e) => log(`unhandled: ${e?.stack ?? e}`));
const store = new Store(opts.data);
const server = createAccountsServer({ store, keys: new GoogleKeys(), clientId, devIdentity: opts.devIdentity, origin: opts.origin, log });
server.listen(opts.port, opts.bind, () => {
  const { address, port } = server.address();
  log(`wotlane_accounts: listening on ${address}:${port}${clientId ? ', Google sign-in on' : ''}${opts.devIdentity ? ', dev identity on' : ''}`);
});
const sweep = () => store.sweepSessions().catch((e) => log(`session sweep failed: ${e.message}`));
sweep();
setInterval(sweep, 3600_000).unref();
