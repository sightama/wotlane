# The direct WebSocket hostname (skipping Cloudflare for the lobby and match)

The site is proxied by Cloudflare (orange cloud) for its files. The lobby and match WebSockets can instead go to a second hostname,
`ws.playwotm.com`, that is DNS only (grey cloud) and points at the VM, so the connection does not pass through a Cloudflare edge.
Measured from Florida the proxy adds about 8 ms to every round trip (45.2 ms against 37.4 ms to the origin address, median of 100 WebSocket pings;
`docs/investigacoes/2026-12-01/online-latency/README.md`), which is about half a frame of input delay. Argo Smart Routing does not apply to WebSockets,
so the Free plan cannot remove it any other way. Whether the direct path is better for a player far from the VM is not known: that is what the A/B measures.

## What the page does (`web/server_path.js`)

- Each browser is given an **arm** once and keeps it (`localStorage` key `wotlane.path`): `direct` for a share `DIRECT_SHARE` of browsers (0.5), else `proxied`.
  `DIRECT_SHARE` at 0 or 1 settles the arm for everybody whatever a browser remembers (0 is the off switch, 1 puts everyone on the direct path), and a browser
  keeps its remembered arm untouched meanwhile, so going back to 0.5 restores the same groups. `?path=direct` or `?path=proxied` in the page address forces one
  for that load. A host with no direct hostname (a local page, the old sslip.io address, `www.`) is always `proxied`.
- A `direct` page opens the direct hostname's `/lobby` once when it loads (it must open within 3 s of the page's thread being free: a busy main thread while the
  page loads does not count against the hostname, a hidden tab's throttled timers count in full, and the wait never passes four times the timeout, ten seconds at least) and reads its country from `/cdn-cgi/trace` (answered by the Cloudflare edge for the page's own host; the
  address in that text is never read). If the probe fails the page uses the proxied site for the rest of the session, and the stored arm is left as it was so the
  A/B groups stay what they were.
- Every lobby connection (the open-lobbies list, Host and Join, the report) goes through one helper: a direct connection that is lost before the server welcomes
  it, or says nothing for 3 s, is tried once more on the proxied site; a connection the page closes itself, a refusal from the server and a loss on the proxied
  path are not retried. Before a match starts the direct hostname is probed again at `/match`, just before the game is given its address; if it no longer answers,
  the match WebSocket goes through the proxied site (the lobby's server is the same one). The game then asks the page for its match socket
  (`globalThis.wotmMatchSocket`, `web/server_path.js` `openMatchSocket`): one that does not open within `MATCH_OPEN_TIMEOUT_MS` (10 s; the page's own thread
  stalls do not count), or fails first, is dropped and tried once on the other path, direct or proxied; when that one does not open either, the game hears one
  close and says so, instead of waiting for the server's 90 s. Each try is a page log line (`[net] match connection: ...`). The game sends its Join only on the
  socket that opened, so a retry is the same member, never a second seat; a page with one host only (a local page without `?direct=`) gets a plain WebSocket.
  A match that only opened on the proxied site leaves the direct hostname for the session, as a failed probe does. `node tools/browser_mp_test/match_open_retry.mjs`
  checks it on a local world with a direct host that holds the game's `/match`.
- The HELLO says `path=direct|proxied|fallback` (`fallback`: the direct hostname failed and the proxied site took over) and, on the direct path (no
  Cloudflare header there), `country=<XX>`. The page's diagnostics carry `path=`.
- A page served from this computer can point at servers of its own: `?server=ws://host:port` is the proxied base and `?direct=ws://host:port` the direct one.
  A public page's link cannot move its players: those two parameters are read only on `localhost` and `127.0.0.1`.

## What the server does

- `via=` in the join event and the match summary is what the connection shows, not what the page says: one that carries Cloudflare's `CF-IPCountry` header came
  through Cloudflare (`proxied`, or `fallback` when the page said direct or fallback), else a request for the `ws.` hostname is `direct`, and only without either (a
  local test, where `?direct=` and `?server=` are the same host) does the page's `HELLO path=` count. A native client has no path. The match WebSocket decides its own `via=` when it joins, so a match that fell back after the lobby was direct is not
  counted as direct.
- `HELLO ... country=<XX>`: used only when the connection carries no `CF-IPCountry` header (Cloudflare's header wins). Anything else in those two fields is dropped.
- `tools/diag_summary.py <folder> --split-path` compares `direct`, `proxied` and `fallback` within each country: median ping, delay, lag and waits. A rising
  `fallback` share is the direct hostname failing for players (a network that blocks it, IPv6 only, a slow link).

## Setting it up (the deploy owner, once)

1. **DNS.** In the Cloudflare dashboard for `playwotm.com`: DNS, Records, Add record. Type `A`, Name `ws`, IPv4 address `35.185.58.174` (the VM),
   Proxy status **DNS only** (the grey cloud, not the orange one), TTL Auto, Save. Before reloading Caddy, `dig +short ws.playwotm.com @1.1.1.1` must answer the VM's
   address (reloading earlier can cache the missing name and delay the certificate), and `dig CAA playwotm.com` must be empty or list `letsencrypt.org`. Through the API (a token with DNS Edit on the zone, as
   `scripts/cloudflare_site.sh` uses): `POST /zones/<zone>/dns_records` with `{"type":"A","name":"ws","content":"35.185.58.174","proxied":false,"ttl":1}`.
2. **Caddy** (`web/Caddyfile` of the coord repo, next to the `{$WOTLANE_HOST}` block). Caddy gets the hostname's certificate from Let's Encrypt on
   its own once the record resolves; it needs port 443 (TLS-ALPN-01) or 80 (HTTP-01) reachable from the internet, the way the apex's certificate
   needs them (check the VM's firewall rule if issuance fails: `journalctl -u caddy` names the challenge). The page is at `https://playwotm.com`, so
   first look at the `{$WOTLANE_HOST}` block for a `Content-Security-Policy` header: if it has `connect-src` (or `default-src`) without `wss://ws.playwotm.com`, add
   it there, or every direct connection is blocked by the browser and the pages fall back silently:

   ```
   ws.{$WOTLANE_HOST} {
   	header {
   		Strict-Transport-Security "max-age=2592000"
   		X-Content-Type-Options nosniff
   		-Server
   	}
   	@sockets path /lobby /match
   	handle @sockets {
   		reverse_proxy 127.0.0.1:7780 {
   			header_up CF-Connecting-IP {remote_host}
   			header_up -CF-IPCountry
   			stream_close_delay 10m
   		}
   	}
   	handle {
   		respond "wotlane game server" 404
   	}
   }
   ```

   This hostname is never behind Cloudflare, so the client address is always the peer's own: `{remote_host}`, not `{client_ip}` (which follows headers a request
   from a Cloudflare address could forge), and the owner's bans by address work there too. `header_up -CF-IPCountry` stops a direct client from claiming a country through Cloudflare's header.
   Apply it with `scripts/deploy_caddy.sh` (a reload leaves open lobbies and matches alone for `stream_close_delay`).
3. **Check**, from any machine: `curl -sI https://ws.playwotm.com/` answers 404 with a valid certificate;
   `python3 tools/ws_ping.py wss://ws.playwotm.com/lobby --secs 20` and the same for `wss://playwotm.com/lobby` give the two round trips, and the same for `/match`
   (the connection opens and stays open until you stop it: the route exists). Then open `https://playwotm.com/?path=direct` in a real browser with the developer
   console open: no blocked-by-CSP or certificate error, and the lobby list appears. Do this before the page with `DIRECT_SHARE` 0.5 ships.
4. **Order of deploys.** The server first (it knows the new HELLO fields; an older server ignores unknown HELLO keys), then the page. Until the page ships nobody uses the hostname.
5. **Reading it.** After a few days: `python3 tools/diag_summary.py <copy of /var/log/wotlane> --days 14 --split-path`. The direct path pays when its ping median is lower
   for the same country and its `wait %` is no higher.

## Turning it off

Set `DIRECT_SHARE` to 0 in `web/server_path.js` and deploy the page: every browser is on the proxied site from its next load, remembered arm or not. Deleting the
`ws` DNS record (or the Caddy block) does the same within 3 s per page, by each page's own fallback, and costs those players a failed probe on every load until
the page is deployed.

## Costs and risks

- No cost: the record is free and Caddy's certificate is free. The lobby and the match WebSocket lose Cloudflare's DDoS cover on that hostname; the origin address is already public.
- A browser or network that blocks the hostname falls back to the proxied path (checked by `tools/browser_mp_test/direct_path.mjs`).
