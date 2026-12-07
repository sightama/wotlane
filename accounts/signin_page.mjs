// ABOUTME: The sign-in page the accounts service serves at /api/signin: Google's button in redirect mode (or, for local tests, an email box
// ABOUTME: for the dev identity), the reason a sign-in was refused, and the privacy text Google's Branding page links to (#privacy).

const ERRORS = {
  busy: 'Too many sign-ins from your connection. Wait a minute and try again.',
  csrf: 'The sign-in could not be checked. Please try again.',
  refused: 'Google did not confirm that sign-in. Please try again.',
};

const escape = (s) => String(s).replace(/[&<>"']/g, (c) => `&#${c.charCodeAt(0)};`);

// The page's own security headers: no other site may frame it, only Google's sign-in script runs (plus the dev email box's inline script
// when that is on), forms post only here or to Google, and a window it opens (Google's) cannot reach back. Google's script and button
// URLs are the ones its Sign In With Google CSP guide lists
export function signinHeaders({ devIdentity }) {
  const csp = [
    "default-src 'none'",
    `script-src ${devIdentity ? "'unsafe-inline' " : ''}https://accounts.google.com/gsi/client`,
    "style-src 'unsafe-inline' https://accounts.google.com/gsi/style",
    'frame-src https://accounts.google.com/gsi/',
    `connect-src ${devIdentity ? "'self' " : ''}https://accounts.google.com/gsi/`,
    "form-action 'self' https://accounts.google.com",
    "frame-ancestors 'none'",
    "base-uri 'none'",
  ];
  return {
    'content-security-policy': csp.join('; '),
    'x-frame-options': 'DENY',
    'cross-origin-opener-policy': 'same-origin-allow-popups',
    'referrer-policy': 'strict-origin-when-cross-origin',
    'x-content-type-options': 'nosniff',
  };
}

// `clientId`: Google's OAuth client id (null: no Google button); `loginUri`: where Google posts the token (it must be the redirect URI
// registered on the client); `devIdentity`: the test email box; `error`: a key of ERRORS (anything else shows nothing); `nonce`: what
// Google puts in the token, checked against this browser's cookie when the token comes back
export function signinPage({ clientId, loginUri, devIdentity, error, nonce }) {
  const message = Object.hasOwn(ERRORS, error ?? '') ? `<p class="error" role="alert">${ERRORS[error]}</p>` : '';
  const google = clientId ? `
  <script src="https://accounts.google.com/gsi/client" async></script>
  <div id="g_id_onload" data-client_id="${escape(clientId)}" data-ux_mode="redirect" data-login_uri="${escape(loginUri)}"
    data-nonce="${escape(nonce)}" data-auto_prompt="false"></div>
  <div class="g_id_signin" data-type="standard" data-theme="filled_black" data-size="large" data-text="signin_with"></div>` : '';
  const dev = devIdentity ? `
  <form id="devForm">
    <p>Test sign-in (this server runs with --dev-identity): any email signs in as that account, no Google.</p>
    <input id="devEmail" type="email" required placeholder="you@example.com" aria-label="Email"> <button>Sign in</button>
  </form>
  <script>
    document.getElementById('devForm').addEventListener('submit', async (e) => {
      e.preventDefault();
      const res = await fetch('/api/auth/dev', { method: 'POST', headers: { 'content-type': 'application/json', 'x-wotlane': '1' },
        body: JSON.stringify({ email: document.getElementById('devEmail').value }) });
      if (res.ok) location.href = '/';
      else document.getElementById('devForm').append(Object.assign(document.createElement('p'), { className: 'error', textContent: 'Refused.' }));
    });
  </script>` : '';
  return `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Sign in to wotlane</title>
<style>
  :root { color-scheme: dark; --bg: #0b0b0d; --panel: #16161a; --fg: #d8d8dc; --dim: #8b8b94; --accent: #e0592a; --bad: #f85149; --line: #2a2a30; }
  body { margin: 0; background: var(--bg); color: var(--fg); font: 15px/1.5 system-ui, sans-serif; }
  main { max-width: 34rem; margin: 0 auto; padding: 24px 16px; }
  .card { background: var(--panel); border: 1px solid var(--line); border-radius: 8px; padding: 16px; margin-bottom: 16px; }
  h1 { font-size: 20px; margin: 0 0 8px; } h2 { font-size: 16px; margin: 0 0 8px; }
  a { color: var(--accent); } .dim { color: var(--dim); } .error { color: var(--bad); }
  input, button { font: inherit; }
</style>
</head>
<body>
<main>
  <div class="card">
    <h1>Sign in to keep your saves</h1>
    <p>Signing in is optional. Once signed in, your campaign progress, unlocks and battle tokens are kept on the server, so you can carry
      on from any browser. Your settings and mods stay on each device.</p>
    ${message}${google}${dev}
    <p><a href="/">Back to the game</a></p>
  </div>
  <div class="card" id="privacy">
    <h2>Privacy</h2>
    <p>What is kept: the email address of your Google account and Google's id for it (to know it is you), when you signed up and last
      signed in, and your memory-card saves. Nothing else: no name, no picture, no address, no tracking, no ads.</p>
    <p>Google's sign-in script loads only on this page, when you choose to sign in. The game page loads nothing from Google.</p>
    <p>Signed in, the game's Settings, Saves tab has <b>Delete my account and saves</b>: it removes everything above at once. Server
      backups that still hold it are gone within 14 days.</p>
    <p class="dim">Questions: <a href="mailto:legal@playwotm.com">legal@playwotm.com</a></p>
  </div>
</main>
</body>
</html>
`;
}
