# Server sizing: where the work stands (paused for usage budget)

Raw outputs of the runs are in this folder (`run_*.txt`). All runs: local build of `origin/wip/browser` plus the visitor counter, bots over
the WebSocket (`tools/load_server.sh --ws`), loopback, `heavy-run --exclusive`, one match of 60 s per room.

| Run | Server CPU time | Share of one core over about 62 s | Peak resident memory |
|---|---|---|---|
| idle, no clients, 65 s | 0.03 s | 0.05% | 1.3 MB |
| 1 room x 8 players | 2.24 s | about 3.6% | 2 MB |
| 4 rooms x 8 players | 5.31 s | about 8.5% | 3 MB |
| 8 rooms x 8 players | 11.36 s | about 18% | 3 MB |

Frame wait stayed at p99 0.1 ms or less and max 6.6 ms in all runs, and every match finished with no failures.

## First reading (not final)
- CPU is about 1.4 to 2.2% of one core per 8-player room on loopback, close to linear. A real VM adds Caddy and Cloudflare per message
  (not measured here).
- Memory after 60 s is 2 to 3 MB in total, so the "15 to 18 MB per 5-minute room" estimate for the input history looks wrong:
  `Server::tickMatches` calls `InputTimeline::discardBefore` with the oldest acknowledged frame, so the map stays short. Still to do: one
  300 s run for 1 room and for 4 rooms to confirm memory stays flat. If it does, the flat ring buffer is not needed and item 3 closes with
  that evidence (no code).

## Done
- Commit `1d0aedb6`: visitor counter (journal), 3 unit tests, `tools/server_vm_probe.sh` (read-only, tested in a Linux container).
- Full net suite: 2035 checks, 0 failures.

## Next
1. `heavy-run --exclusive -- sh tools/load_server.sh --groups 1 --bots 8 --seconds 300 --ws`, then 4 rooms x 300 s (each under 15 minutes).
2. Optional: the same with `--world`, and ENet (without `--ws`) for the native clients.
3. Decide the ring buffer from the 300 s memory numbers.
4. Write `README.md` here: numbers above, e2-micro sizing (e2-micro is shared-core: 2 vCPU at a 25% sustained share, so about 0.25 of a core
   sustained; verify against current GCP docs and pricing before quoting), when to upgrade and the cost, the VM probe procedure for the deploy
   owner, the analytics step 1 description (what it counts, what it cannot).
5. Push the branch, open the PR(s) against `wip/browser`, ask the coordinator for the Neon xhigh review.
