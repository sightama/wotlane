#!/bin/sh
# ABOUTME: Proof runs for level patches: stock fights hash the same as a base build, a patch applies natively, survives the rollback
# ABOUTME: synctest, and a world fight with it (Chromium, Firefox, a native member, the server's copy) shows no desync. Exit 0 if all pass.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/levelpatch_proof.sh --base <build dir> --mods <folder> [--out <folder>] [--seconds <s>] [--no-world]
  --base      a build folder inside the runtime folder, built from the base commit (copy its ps2xRuntime/wotm, wotm.buildid and
              wotm.fullid into <runtime>/<dir>/ps2xRuntime): stock fights must hash the same on it and on build_dev
  --mods      a mods folder with one mod holding levels/CENTRAL.json (tools/levelpatch_golden.py --keep DIR makes patches)
  --out       where logs and hashes go (default: a temporary folder)
  --seconds   length of each headless fight (default 45)
  --no-world  skip the browser world runs (they need runtime/web_dist from sh tools/build_web.sh, and take a heavy-run slot)
  --copy-exe  the server's copy in the world runs (default build_dev's wotm; runtime/build_server/ps2xRuntime/wotm: the 128 MB copy)
Checks, in order:
  1. stock, native: an 8-monster, a CENTRAL 1 v 1 and a 16-monster CENTRAL fight (WOTM_SEED=7) hash the same on --base and build_dev
     on every frame both reach (tools/statediff.py);
  2. patched, native: the CENTRAL fight logs "[levels] CENTRAL <- <mod>", also at 16 monsters;
  3. rollback: WOTM_SYNCTEST=4 and WOTM_ROLLBACK_VERIFY=1 on the patched fight: no MISMATCH, no VERIFY line;
  4. world (unless --no-world): tools/browser_mp_test/server_copy.mjs on CENTRAL with 2 browser members (one in Firefox), a native
     member and the server's copy, first with the mod (in <runtime>/discroot/mods and a web_dist copy), then without it.
Run it under heavy-run. Every game runs headless and muted.
EOF
}
base='' mods='' out='' seconds=45 world=1 copy=''
while [ $# -gt 0 ]; do
    case $1 in --base|--mods|--out|--seconds|--copy-exe) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --base) base=$2; shift 2 ;;
        --mods) mods=$(cd "$2" && pwd); shift 2 ;;
        --out) out=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --no-world) world=0; shift ;;
        --copy-exe) copy=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
[ -n "$base" ] && [ -n "$mods" ] || { usage >&2; exit 2; }
rt=$(runtime_dir)
for b in "$base" build_dev; do [ -x "$rt/$b/ps2xRuntime/wotm" ] || fail "no $rt/$b/ps2xRuntime/wotm"; done
mod=$(ls "$mods" | head -1)
[ -f "$mods/$mod/levels/CENTRAL.json" ] || fail "$mods/$mod/levels/CENTRAL.json missing"
[ -n "$out" ] || out=$(mktemp -d "${TMPDIR:-/tmp}/levelpatch_proof.XXXXXX")
mkdir -p "$out"
out=$(cd "$out" && pwd)
bad=0
check() { if [ "$1" = ok ]; then echo "ok      $2"; else echo "FAILED  $2"; bad=$((bad + 1)); fi; }
fight() {   # fight <exe> <match> <players> <log> [VAR=value...]
    exe=$1 match=$2 players=$3 log=$4
    shift 4
    gtimeout 900 sh "$REPO/tools/headless_cost.sh" --exe "$exe" --match "$match" --players "$players" --seconds "$seconds" --log "$log" "$@" >/dev/null 2>&1 || true
}

for f in m8:3,1,2,4,5,7,8,10,9:8 c2:3,1,1:2 m16:3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7,1:4; do
    n=${f%%:*} rest=${f#*:}
    match=${rest%%:*} players=${rest#*:}
    for b in "$base" build_dev; do
        fight "$rt/$b/ps2xRuntime/wotm" "$match" "$players" "$out/stock.$b.$n.err.log" "WOTM_STATEHASH=$out/stock.$b.$n.hash"
    done
    r=$(python3 "$REPO/tools/statediff.py" "$out/stock.$base.$n.hash" "$out/stock.build_dev.$n.hash" 2>&1 | tail -1)
    case $r in identical*) check ok "stock $n: $r" ;; *) check bad "stock $n: $r" ;; esac
done

for f in c2:3,1,1:2 m16:3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7,1:4; do
    n=${f%%:*} rest=${f#*:}
    match=${rest%%:*} players=${rest#*:}
    fight "$rt/build_dev/ps2xRuntime/wotm" "$match" "$players" "$out/patched.$n.err.log" "WOTM_MODS=$mods"
    if grep -q "^\[levels\] CENTRAL <- $mod" "$out/patched.$n.err.log"; then check ok "patched $n: applied"
    else check bad "patched $n: $(grep '^\[levels\]' "$out/patched.$n.err.log" | head -1)"; fi
done

fight "$rt/build_dev/ps2xRuntime/wotm" 3,1,1 2 "$out/synctest.err.log" "WOTM_MODS=$mods" WOTM_SYNCTEST=4 WOTM_ROLLBACK_VERIFY=1
mis=$(grep -c 'MISMATCH' "$out/synctest.err.log" || true)
ver=$(grep -c 'VERIFY:' "$out/synctest.err.log" || true)
frames=$(grep -c '^\[synctest\] frame ' "$out/synctest.err.log" || true)
if [ "$mis" = 0 ] && [ "$ver" = 0 ] && [ "$frames" -gt 0 ] && grep -q "^\[levels\] CENTRAL <- $mod" "$out/synctest.err.log"; then
    check ok "synctest on the patched stage: $frames reports, no mismatch, no unmarked write"
else
    check bad "synctest on the patched stage: $mis mismatch(es), $ver verify line(s), $frames reports (see $out/synctest.err.log)"
fi

if [ "$world" = 1 ]; then
    [ -d "$rt/web_dist" ] || fail "no $rt/web_dist (sh tools/build_web.sh), or pass --no-world"
    site=$rt/web_dist_levelpatch_proof
    rm -rf "$site" "$out/mods_web"
    cp -R "$REPO/mods" "$out/mods_web"
    cp -R "$mods/$mod" "$out/mods_web/"
    cp -c -R "$rt/web_dist" "$site" 2>/dev/null || cp -R "$rt/web_dist" "$site"
    python3 "$REPO/tools/web_mods.py" "$out/mods_web" "$site/mods" >/dev/null
    rm -rf "$rt/discroot/mods/$mod"
    cp -R "$mods/$mod" "$rt/discroot/mods/"
    world_run() {   # world_run <name> <site>
        gtimeout 1800 node "$REPO/tools/browser_mp_test/server_copy.mjs" --site "$2" --data "$rt/web_data" --runtime "$rt" --members 2 \
            --firefox 1 --native --join-after 20 --run 40 --server-arg=--world-stages --server-arg=1,4 ${copy:+--copy-exe "$copy"} --out "$out/$1" >"$out/$1.log" 2>&1
    }
    if world_run world_patched "$site"; then check ok "world fight on the patched stage: $(tail -1 "$out/world_patched.log")"
    else check bad "world fight on the patched stage: $(grep -E '^FAILED' "$out/world_patched.log" | head -3 | tr '\n' ' ')"; fi
    # every game: the two members (M1 Chromium, M2 Firefox), the native member (N1) and the copy; the joiner gets its state from the copy
    got=$(grep -rl "\[levels\] CENTRAL <- $mod" "$out/world_patched" 2>/dev/null | xargs -n1 basename 2>/dev/null | sort | tr '\n' ' ')
    case $got in *M1.log*M2.log*N1.err.log*copy*) check ok "world fight: the patch applied in $got" ;;
        *) check bad "world fight: the patch applied only in: ${got:-none}" ;; esac
    rm -rf "$rt/discroot/mods/$mod" "$site"
    if world_run world_stock "$rt/web_dist"; then check ok "world fight on the stock stage: $(tail -1 "$out/world_stock.log")"
    else check bad "world fight on the stock stage: $(grep -E '^FAILED' "$out/world_stock.log" | head -3 | tr '\n' ' ')"; fi
fi
echo "$bad failed (logs: $out)"
[ "$bad" = 0 ]
