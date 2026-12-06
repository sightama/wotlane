# What watchers cost the server (2026-12-05)

Question from the spectate review (PR #301): how much CPU and memory does `wotm_server` spend on watchers, and do the members wait more?

Run: `sh tools/load_server.sh --groups 4 --bots 8 --watchers W --seconds 30 --ws` on Lane's Mac (loopback, WebSocket match path as the site
uses), W = 0 and 4 alternated twice, under `heavy-run`. Each lobby is a private 30 Hz fight of 8 bots; the watchers join before the start
and get every frame, sending acks only. The Mac was shared with other agents' runs (load average 14 to 28), so read the CPU figures as
relative.

| Watchers per lobby (total) | Server CPU over the run | Peak memory | Member frame wait p99 / max | Rate |
|---|---|---|---|---|
| 0 | 2.77 s, 2.92 s | 3 MB | 0.0 / 3.3 ms | 30.0 of 30.0 Hz |
| 4 (16) | 5.02 s, 4.99 s | 3 MB | 0.0 / 2.2 and 3.4 ms | 30.0 of 30.0 Hz |

Reading: 32 members cost about 2.85 s of CPU in 30 s (about 0.09 ms per member frame); 16 watchers add about 2.15 s (about 0.15 ms per
watcher frame, since each watcher gets all 8 seats' inputs). A watcher costs the server about one and a half members. Memory does not
move at this scale. The members' frame waits are the same with and without watchers.

Not measured here: the state upload a mid-fight watcher triggers (its cost lands on the donors, bounded by the kept state, see `ONLINE.md`
"Watching a fight") and a run against the VM through Caddy (`tools/load_wss.sh`).
