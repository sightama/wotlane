#!/bin/sh
# ABOUTME: Makes a copy of a built web_dist with the wotm.js and wotm.wasm of another build folder (for example an ASYNCIFY relink of the same
# ABOUTME: sources) and the repo's current web/ page files, keeping the base's sim id, and writes the new wasm's SHA-256 into version.json. Used for A/B runs of the wasm.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/web_dist_variant.sh [--sync-main-reads] <base web_dist> <new dist folder> [folder with wotm.js and wotm.wasm]
  The third argument is a build folder (<folder>/ps2xRuntime/wotm.wasm) or a dist folder (<folder>/wotm.wasm); it defaults to
  <runtime>/build_web. The new folder is replaced if it exists. The page id in version.json is kept (the copy is for local test
  servers, never for deploy_web.sh).
  --sync-main-reads  for an ASYNCIFY wasm that does not instrument the disc read chain: the main thread's range reads (the ELF at
                     boot) use the synchronous XHR the other threads use, so nothing has to unwind there.
EOF
}
sync_reads=0
case ${1:-} in -h|--help) usage; exit 0 ;; --sync-main-reads) sync_reads=1; shift ;; esac
[ $# -ge 2 ] || { usage >&2; exit 2; }
base=$1
out=$2
rt=$(runtime_dir)
bdir=${3:-$rt/build_web}
[ -f "$bdir/ps2xRuntime/wotm.wasm" ] && bdir=$bdir/ps2xRuntime
[ -f "$base/version.json" ] || fail "$base is not a web_dist (no version.json)"
[ -f "$bdir/wotm.wasm" ] || fail "no wotm.wasm in $bdir"
rm -rf "$out"
cp -R "$base" "$out"
cp "$REPO"/web/*.html "$REPO"/web/*.js "$REPO"/web/*.json "$out/"   # the repo's page files as they are now
cp "$bdir/wotm.js" "$bdir/wotm.wasm" "$out/"
if [ "$sync_reads" = 1 ]; then
    sed -i.bak 's|web_range_async(url,start,end,dst){return Asyncify.handleAsync|web_range_async(url,start,end,dst){return wotmMainRangeSync(url,start,end,dst);return Asyncify.handleAsync|' "$out/wotm.js"
    rm "$out/wotm.js.bak"
    grep -q 'return wotmMainRangeSync(url,start,end,dst);return Asyncify' "$out/wotm.js" || fail "wotm.js has no web_range_async to change"
    printf '\n' >>"$out/wotm.js"
    cat "$REPO/tools/web_main_range_sync.js" >>"$out/wotm.js"   # a function declaration: the script's scope sees it wherever it sits
fi
if command -v shasum >/dev/null 2>&1; then sha=$(shasum -a 256 "$out/wotm.wasm" | cut -d' ' -f1)
else sha=$(sha256sum "$out/wotm.wasm" | cut -d' ' -f1); fi
sed "s/\"wasm\": \"[0-9a-f]*\"/\"wasm\": \"$sha\"/" "$base/version.json" >"$out/version.json"
echo "$out: wasm $(wc -c <"$out/wotm.wasm" | tr -d ' ') bytes, sha $sha"
