# Optional sign-in to keep saves on the server: a design note

Lane's ask (2026-12-06): a player who wants to play the campaign from anywhere can sign in (Google, or something as easy) and have their
progress kept for them. Signing in stays optional: a player who never signs in plays exactly as today.

This replaces the passphrase vault of `docs/investigacoes/2026-11-16/cloud_saves.md` (`git show <commit>:` once that note is deleted):
Lane chose accounts over a passphrase, which answers its decisions 1 and 2. Its findings about the file set, sizes and the game lock still hold
and are reused below.

## What exists today

- The browser keeps the game's `/save` in the origin's private file system (OPFS): `settings.ini`, `save.json`, the card folders `mc0/` and
  `mc1/`, `mods/`, `backups/` (`docs/passos/WEB.md`, "Saves and settings" and "Saves tab").
- The memory-card saves are `save.json` plus `mc0/` and `mc1/`. `web/saves.js` already reads them (`readSaves`), zips them (`backupZip`),
  validates a zip before anything is written (`readBackup`: allowlisted names, at most 40 files and 8 MB unpacked, `save.json` a real save),
  replaces them with rollback (`replaceSaves`) and keeps the newest 5 automatic backups in `backups/`.
- Online matches never read or write saves (they live in game memory and would make the PCs drift apart). Saves matter only for the
  offline game: the campaign (adventure slots), unlocks and battle tokens.
- A running game holds the Web Lock `wotlane-game` (`web/gamelock.js`); the page leaves saves alone while it is held, because the game writes
  them from its own memory.
- The server side is `wotm_server` (C++, one thread, lobby and match WebSockets on `127.0.0.1:7780`) behind Caddy behind Cloudflare. It keeps
  no per-player state on disk; the world K/D is counted inside each match (`web/kd_overlay.js`) and kept nowhere.
- Every page response carries `Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp` (the game's threads
  need `SharedArrayBuffer`). This matters for Google's sign-in below.

## Sign-in

**Google Sign-In with Google Identity Services (GIS), redirect mode.** The player presses "Sign in with Google" on a small sign-in page,
Google shows its own account picker, and Google POSTs a signed ID token (a JWT) to our endpoint. Our server checks it and starts a session.

- **Why a separate sign-in page.** The game page is cross-origin isolated (COOP `same-origin`, COEP `require-corp`). Google documents that
  its popup flow needs COOP `same-origin-allow-popups` when FedCM is off, and says nothing about COEP `require-corp` (its script and button
  iframe are cross-origin; today both send `Cross-Origin-Resource-Policy: cross-origin`, and the button frame its own COEP, so they would
  probably load, but nothing promises it). Rather than loosen the game page, the button lives on the accounts service's own page
  `/api/signin`, which Caddy serves without the isolation headers (`accounts/deploy/accounts.caddy`). The game page never loads a Google
  script, which also keeps Google's code away from the page the game runs in, and the page's address does not depend on which build is live.
- **Why redirect mode.** The credential arrives as a top-level form POST to `https://playwotm.com/api/auth/google`
  (`credential=<JWT>&g_csrf_token=<random>`, plus a `g_csrf_token` cookie set by Google's script). The server answers with the session
  cookie and a redirect back to the game page. No popup, so no COOP question at all, and it works the same in Chrome, Firefox and Safari.
- **What the server checks** (Google's "Verify the Google ID token on your server side"): the `g_csrf_token` field equals the cookie; the JWT's
  RS256 signature against Google's keys (`https://www.googleapis.com/oauth2/v3/certs`, cached as its `Cache-Control` says); `aud` is our
  client ID; `iss` is `accounts.google.com` or `https://accounts.google.com`; `exp` is in the future; `email_verified` is true.
- **The account key is `sub`**, Google's stable id for the account. Google says not to key on the email (an account's address can change).
  The email is kept only to show "Signed in as ...".
- **No client secret.** The ID-token flow checks the token against Google's public keys and our client ID; the client ID is public (it is in
  the sign-in page's HTML). Nothing secret goes in the repo or on the VM.
- **Later, if wanted:** a magic email link (needs an email sender, a real secret and abuse handling) or passkeys (WebAuthn; no third party,
  but players lose the account with the device unless they add a second one). Both fit the same session and storage below; neither is built.

## What is kept on the server

- **The saves**: `save.json`, `mc0/`, `mc1/` as one zip, the same bytes a Backup writes. `ICON.ICO` is 61,120 bytes per card and compresses
  well; a real set zips to well under 128 KB. Cap: 512 KB per upload (the 8 MB unpacked check of `readBackup` still runs on download).
- **The previous copy**: each upload keeps the one before it, so a bad upload can be undone from the server too.
- **The account**: `sub`, email, created and last-seen times.
- **Not kept:** `settings.ini` (resolution, keys and render scale belong to a device; a laptop's settings would be wrong on a phone), `mods/`
  and creations (a creation is a mod and online play compares mods), `backups/`. Settings could follow later as their own opt-in.
- **World stats** (kills and deaths across matches) are a separate feature: the match server would have to know which account each seat is,
  which means passing a session to the lobby. The account store has room for it (one more file per account); not in this build.

## Storage

Plain files on the VM's disk, one folder per account, written by one process:

```
/var/lib/wotlane-accounts/
  accounts/<sha256("google:" sub) hex>/account.json        {email, created, seen, gen, sessions}
  accounts/<sha256("google:" sub) hex>/saves-<version>.zip the newest saves and the version before them
  accounts/<sha256("google:" sub) hex>/saves.json          {version, size, hash, uploaded}
  sessions/<sha256(token) hex>.json                       {account, gen, created, renewed, expires}
```

Every write goes to a temporary file and is renamed over the old one, so a crash never leaves half a file. A new version's zip is written
before `saves.json` names it, and the one two versions back is removed after, so a crash mid-upload leaves the old version whole. One process and one request at a
time per account (an in-process queue) means no locks. A database (SQLite) buys nothing at this size: a few hundred players means a few
hundred folders and some tens of MB. Backups: a nightly `tar` of the folder kept 14 days on the VM (`wotlane-accounts-backup.timer`; guards
against a bug or a bad write), and a GCP snapshot schedule on the VM's disk with a retention of 14 days or less (guards against losing the
disk; one console setting). Both must stay at 14 days or less, because the privacy text promises that a deleted account leaves the backups
within 14 days. Restoring a backup would bring deleted accounts back: a restore must delete them again (the service logs each deletion).

## The service

A small HTTP service of its own, `wotlane-accounts`, in Node (built-in `node:http`, `node:crypto` for RS256 and `node:fs`; no packages), on
`127.0.0.1:7791`, with Caddy sending `/api/*` to it. It stays out of `wotm_server` on purpose: the match server is one C++ thread tuned for
lockstep timing and has no TLS or crypto library; verifying RSA signatures and writing files there would add OpenSSL and disk waits to the
loop every match runs in, and restarting it to change accounts would drop matches. Node is already what the page's tests run on, so the
service's tests run beside them with `node --test`. The VM's other helper, the password gate (`wotlane-gate`, Python stdlib), already
holds port 7790 and the cookie name `wl_session`, hence 7791 and `wl_account`; Python's standard library cannot check an RSA signature
without a package, which is why this one is Node.

Endpoints (JSON unless said):

| Method and path | Does |
| --- | --- |
| `GET /api/config` | `{google_client_id}`, or 404 when sign-in is off. The page shows the account section only when this answers. |
| `GET /api/signin` | the sign-in page: Google's button in redirect mode (or the dev email box), the reason a sign-in was refused, the privacy text (`#privacy`) |
| `POST /api/auth/google` | form POST from GIS; checks as above, creates the account on first sign-in, sets the session cookie, 303 to the game page |
| `POST /api/auth/dev` | test identity provider: `{email}` signs in as that address; exists only when the service starts with `--dev-identity`, which refuses to start unless it listens on 127.0.0.1 |
| `GET /api/me` | `{email, saves: {version, size, uploaded} or null}`, 401 when not signed in |
| `GET /api/saves` | the zip, with `ETag: "<version>"` |
| `PUT /api/saves` | body: the zip; header `If-Match: "<version the page last saw>"` (or `If-None-Match: *` for the first upload); 412 when the server has a newer version; answers the new version |
| `POST /api/auth/logout` | ends this session |
| `POST /api/auth/logout-everywhere` | ends every session of the account (a new `gen`); the saves stay |
| `DELETE /api/me` | deletes the account and its saves and sessions at once |

## Sync and conflicts

Per-account versions with compare-and-swap, never a silent overwrite of a different device's progress:

- The page keeps, per browser, the version it last agreed with the server and the SHA-256 of the local saves at that moment
  (`localStorage` `wotlane.cloudSaves`).
- **When it runs:** on the front panel only, and only while no tab runs the game (the `wotlane-game` lock): at page load (the page reloads
  after every game, so this is right after a play session) and when the player presses Sync now.
- **The four cases** (local changed = the local saves' hash differs from the remembered one; server changed = the server's version differs
  from the remembered one):
  - neither changed: nothing.
  - only local changed: upload with `If-Match` the remembered version.
  - only the server changed (played elsewhere): download, check with `readBackup`, keep the local saves as an automatic backup, replace.
  - both changed: ask. "This browser and your account both have newer progress" with the summary of each (`summarize`: slots, levels, tokens)
    and two buttons, Keep this browser's or Keep the account's. The side that loses is kept: as an automatic backup locally, or as
    the previous version on the server.
- A 412 on upload (another device uploaded in between) turns into the "both changed" question.
- **Never replace progress with nothing:** a page with no local saves (a fresh browser) that meets an account with saves takes the account's.
  An empty upload is refused by the server.
- **First sign-in on a browser with saves, account empty:** upload. Account with saves, browser with different saves: ask, as above.

## Privacy

- Kept: Google's `sub`, the email, timestamps, the save files. No name, no picture, no address, no IP in any file or log line.
- Scopes: GIS's default `openid`, `email` and `profile` (no sensitive scope); only the email is kept.
- Delete my data: a button in the account section (`DELETE /api/me`) removes the folder and every session at once, then signs out. The
  backups age out within 14 days (see Storage); the privacy text says so.
- No tracking: no analytics, no third-party script on the game page; Google's script loads only on `/api/signin` when the player chooses
  to sign in. The session cookie is first-party and used for nothing else.
- A short privacy section on the sign-in page says all this (Google's Branding page also asks for a privacy policy link).

## Security

- **Session:** 32 random bytes, sent as cookie `__Host-wl_account` with `HttpOnly; Secure; SameSite=Lax; Path=/`, 30 days, renewed
  (cookie included) when used a day after its last renewal, never past 90 days from its sign-in; at most 10 per account. A session counts
  only while it carries its account's random `gen`, so deletion and sign out everywhere end every session for good. The server keeps only the token's SHA-256, so a copy of the disk does not give anyone a working session.
- **CSRF:** `SameSite=Lax` already keeps the cookie off cross-site POST, PUT and DELETE; on top, every state-changing request except Google's
  own POST must send `X-Wotlane: 1` (a cross-site form cannot set a header, and a cross-site fetch with it needs a preflight that the
  service never grants). Google's POST is checked by the `g_csrf_token` double submit and by the nonce `/api/signin` keeps in
  `__Host-wl_nonce` and asks Google to put in the ID token (login CSRF: another site, or a sibling subdomain, cannot sign the player in
  to its own account).
- **Size caps:** 512 KB per saves upload (checked while reading the body, not after), 16 KB for every other body; a zip must start with a
  zip header.
- **Rate limits** (in memory, per client address from `CF-Connecting-IP` as Caddy passes it, and per account): sign-in 10 a minute per
  address; uploads 30 an hour per account; a cap on new accounts per address per day (20) and on total disk (refuse uploads past 2 GB, log it).
- **Caching:** every `/api` answer says `Cache-Control: no-store`, so Cloudflare and the browser keep nothing.
- **Run as:** the same systemd hardening as `wotlane-server` (`DynamicUser`, `ProtectSystem=strict`, a `StateDirectory`).

## Page

- An **Account** section on the Settings card's Saves tab: "Sign in with Google to keep your saves on the server and play your campaign from
  any browser" and a Sign in button (a link to `/api/signin`); once signed in, "Signed in as x@y", the last sync, Sync now, Sign out,
  Delete my account and saves.
- The section shows only when `GET /api/config` answers, so the page ships dark: no service, no section. That is the flag. For local tests
  the service runs with `--dev-identity`, and `/api/signin` then shows an email box instead of Google's button.

## What Lane does (no secret involved)

In the Google Cloud console, in the project that runs the VM (or a new one):

1. Open **Google Auth Platform** (https://console.cloud.google.com/auth/overview) and press **Get started** if it asks.
2. **Branding:** app name `wotlane`, user support email (yours), app home page `https://playwotm.com`, privacy policy
   `https://playwotm.com/api/signin#privacy`, authorized domain `playwotm.com`, developer contact email. Skip the logo: a logo makes Google
   review the branding before it shows.
3. **Audience:** user type **External**, then **Publish app** (move it from Testing to In production, otherwise only listed test users can
   sign in). With only the default scopes no verification is needed to publish; Google's page at
   https://support.google.com/cloud/answer/9110914 is the authority if it asks for one.
4. **Data access:** add nothing. The default `openid`, `email`, `profile` are enough.
5. **Clients**, **Create client**: application type **Web application**, name `playwotm`.
   - Authorized JavaScript origins: `https://playwotm.com`
   - Authorized redirect URIs: `https://playwotm.com/api/auth/google`
   - Create. Copy the **Client ID** (ends in `.apps.googleusercontent.com`). Ignore the client secret: this flow does not use it, and it
     never goes anywhere.
6. Give the Client ID to the deploy (it is public; it goes in `/etc/wotlane/accounts.env` as `WOTLANE_GOOGLE_CLIENT_ID`).

The deploy itself (owner's coord repo, not built here): install Node on the VM, a `wotlane-accounts.service`, the Caddy lines of
`accounts/deploy/accounts.caddy` (an `/api/*` route to `127.0.0.1:7791` and a matcher that leaves `/api/signin` out of the site's isolation
headers), the disk snapshot schedule (14 days). `accounts/deploy/install_vm.sh` does the VM part.

## Size

About 1,500 lines with tests: the service (sign-in check, sessions, storage, rate limits, HTTP) about 500 and its tests about 500; the page's
sync logic and account section about 300 and their tests about 250; the sign-in page 80; a `browser_mp_test` session that signs in with the
dev identity in two browser profiles and carries a save across. Three PRs: this note; the service; the page.
