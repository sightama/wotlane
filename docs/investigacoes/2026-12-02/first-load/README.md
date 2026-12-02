# First-visit load (limitation 4.5): work in progress

Status at the usage pause (nothing measured yet).

## Built (committed on sightama/wotlane-first-load)
- `tools/browser_mp_test/lib/throttle_proxy.mjs`: shared download cap and delay for any browser (tested).
- `tools/browser_mp_test/lib/prod_site.mjs`: local copy of the public site, Caddy with the deploy owner's Caddyfile (tested).
- `tools/browser_mp_test/load_probe.mjs`: cold, warm and after-deploy visits to the title or a fight; `--help` has the options.
- `web/wasm_cache.js` (7 tests) wired into `web/boot.js`: the wasm kept under its content hash in the Cache API.
- `tools/build_web.sh`: WOTM_ASSEMBLE_ONLY, WOTM_WEB_SRC, WOTM_DIST_OUT.

## State of the worktree
- `runtime/` is set up from the deploy owner's clone; the wasm is built (`runtime/build_web`).
- `runtime/dist_base`: page files of origin/wip/browser 0bb77c7f on the new wasm (the "before"). `runtime/dist_new`: this branch's page.
  Same wasm and simulation id, different page id.
- `runtime/prod_site/data`: the disc split into chunk files; brotli copies (q11) of every chunk the game's pages ask for.

## Next
1. Baseline: `heavy-run --exclusive -- node tools/browser_mp_test/load_probe.mjs --dist runtime/dist_base --browser chrome|firefox
   --kind title|fight --visits cold,warm,deploy` (20 Mbit/s, 30 ms round trip), pieces of 15 minutes or less.
2. Same with `--dist runtime/dist_new`. Check that the warm visit is no slower with the wasm served from the Cache API
   (the HTTP cache path may carry V8's code cache; if it does, keep the HTTP cache for a same-build revisit).
3. Candidates by data: overlap wasm compile with the chunk download (needs in-flight sharing in `disc_cache.js`, not in Firefox's
   helper), preload of the wasm in the page head on a cold visit, ordering the whole-game prefetch by the remembered monster and stage.
4. README with before/after numbers; PR to wip/browser; ask the coordinator for the Neon review; hand to the deploy owner.
