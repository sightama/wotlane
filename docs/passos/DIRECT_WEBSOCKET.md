# The direct WebSocket hostname (skipping Cloudflare for the lobby and match)

The site is proxied by Cloudflare (orange cloud) for its files. The lobby and match WebSockets can instead go to a second hostname,
`ws.playwotm.com`, that is DNS only (grey cloud) and points at the VM, so the connection does not pass through a Cloudflare edge.
Measured from Florida the proxy adds about 8 ms to every round trip (45.2 ms against 37.4 ms to the origin address, median of 100 WebSocket pings;
`docs/investigacoes/2026-12-01/online-latency/README.md`), which is about half a frame of input delay. Argo Smart Routing does not apply to WebSockets,
so the Free plan cannot remove it any other way. Whether the direct path is better for a player far from the VM is not known: that is what the A/B measures.

## What the page does (`web/server_path.js`)

- Each browser is given an **arm** once and keeps it (`localStorage` key `wotlane.path`): `direct` for a share `DIRECT_SHARE` of browsers (0.5), else `proxied`.
  `?path=direct` or `?path=proxied` in the page address forces one for that load. A host with no direct hostname (a local page, the old
  sslip.io address, `www.`) is always `proxied`.
- A `direct` page opens the direct hostname's `/lobby` once when it loads (it must open within 3 s) and reads its country from `/cdn-cgi/trace`
  (answered by the Cloudflare edge for the page's own host; the address in that text is never read). If the probe fails the page uses the proxied
  site for the rest of the session, and the stored arm is left as it was so the A/B groups stay what they were.
- The lobby connection that is lost before the server welcomes it is tried once more on the proxied site. Before a match starts the direct
  hostname is probed again; if it no longer answers, the match WebSocket goes through the proxied site (the lobby's server is the same one).
- The HELLO says `path=direct|proxied` and, on the direct path (no Cloudflare header there), `country=<XX>`. The page's diagnostics carry `path=`.
- A page served from this computer can point at servers of its own: `?server=ws://host:port` is the proxied base and `?direct=ws://host:port` the direct one.
  A public page's link cannot move its players: those two parameters are read only on `localhost` and `127.0.0.1`.

## What the server does

- `HELLO ... path=direct|proxied country=<XX>`: the path is kept for the join event and the match summary (`via=`), the country is used only when the connection
  carries no `CF-IPCountry` header (Cloudflare's header wins). Anything else in those two fields is dropped.
- `tools/diag_summary.py <folder> --split-path` compares `direct` and `proxied` within each country: median ping, delay, lag and waits.

## Setting it up (the deploy owner, once)

1. **DNS.** In the Cloudflare dashboard for `playwotm.com`: DNS, Records, Add record. Type `A`, Name `ws`, IPv4 address `35.185.58.174` (the VM),
   Proxy status **DNS only** (the grey cloud, not the orange one), TTL Auto, Save. Through the API (a token with DNS Edit on the zone, as
   `scripts/cloudflare_site.sh` uses): `POST /zones/<zone>/dns_records` with `{"type":"A","name":"ws","content":"35.185.58.174","proxied":false,"ttl":1}`.
2. **Caddy** (`web/Caddyfile` of the coord repo, next to the `{$WOTLANE_HOST}` block). Caddy gets the hostname's certificate from Let's Encrypt on
   its own once the record resolves; it needs port 443 (TLS-ALPN-01) or 80 (HTTP-01) reachable from the internet, the way the apex's certificate
needs them (check the VM's firewall rule if issuance fails: `journalctl -u caddy` names the challenge):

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
   			header_up CF-Connecting-IP {client_ip}
   			header_up -CF-IPCountry
   			stream_close_delay 10m
   		}
   	}
   	handle {
   		respond "wotlane game server" 404
   	}
   }
   ```

   The global `client_ip_headers CF-Connecting-IP` with Cloudflare's addresses as the only trusted proxies makes `{client_ip}` the peer itself for a direct
   connection, so the owner's bans by address work there too. `header_up -CF-IPCountry` stops a direct client from claiming a country through Cloudflare's header.
   Apply it with `scripts/deploy_caddy.sh` (a reload leaves open lobbies and matches alone for `stream_close_delay`).
3. **Check**, from any machine: `curl -sI https://ws.playwotm.com/` answers 404 with a valid certificate;
   `python3 tools/ws_ping.py wss://ws.playwotm.com/lobby --secs 20` and the same for `wss://playwotm.com/lobby` give the two round trips.
4. **Order of deploys.** The server first (it knows the new HELLO fields; an older server ignores unknown HELLO keys), then the page. Until the page ships nobody uses the hostname.
5. **Reading it.** After a few days: `python3 tools/diag_summary.py <copy of /var/log/wotlane> --days 14 --split-path`. The direct path pays when its ping median is lower
   for the same country and its `wait %` is no higher.

## Turning it off

Set `DIRECT_SHARE` to 0 in `web/server_path.js` and deploy the page, or delete the `ws` DNS record: a direct page whose probe fails falls back by itself within 3 s.

## Costs and risks

- No cost: the record is free and Caddy's certificate is free. The match WebSocket loses Cloudflare's DDoS cover on that hostname; the origin address is already public.
- A browser or network that blocks the hostname falls back to the proxied path (checked by `tools/browser_mp_test/direct_path.mjs`).
