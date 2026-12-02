#!/bin/sh
# ABOUTME: Makes a copy of a built web_dist with the wotm.js and wotm.wasm of another build folder (for example an ASYNCIFY relink of the same
# ABOUTME: sources) and the repo's current web/ page files, keeping the base's sim id, and writes the new wasm's SHA-256 into version.json. Used for A/B runs of the wasm.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/web_dist_variant.sh <base web_dist> <new dist folder> [build folder with ps2xRuntime/wotm.js and wotm.wasm]
  The third argument defaults to <runtime>/build_web. The new folder is replaced if it exists. The page id in version.json is kept (the
  copy is for local test servers, never for deploy_web.sh).
EOF
}
case ${1:-} in -h|--help) usage; exit 0 ;; esac
[ $# -ge 2 ] || { usage >&2; exit 2; }
base=$1
out=$2
rt=$(runtime_dir)
bdir=${3:-$rt/build_web}
[ -f "$base/version.json" ] || fail "$base is not a web_dist (no version.json)"
[ -f "$bdir/ps2xRuntime/wotm.wasm" ] || fail "no $bdir/ps2xRuntime/wotm.wasm"
rm -rf "$out"
cp -R "$base" "$out"
cp "$REPO"/web/*.html "$REPO"/web/*.js "$REPO"/web/*.json "$out/"   # the repo's page files as they are now
cp "$bdir/ps2xRuntime/wotm.js" "$bdir/ps2xRuntime/wotm.wasm" "$out/"
if command -v shasum >/dev/null 2>&1; then sha=$(shasum -a 256 "$out/wotm.wasm" | cut -d' ' -f1)
else sha=$(sha256sum "$out/wotm.wasm" | cut -d' ' -f1); fi
sed "s/\"wasm\": \"[0-9a-f]*\"/\"wasm\": \"$sha\"/" "$base/version.json" >"$out/version.json"
echo "$out: wasm $(wc -c <"$out/wotm.wasm" | tr -d ' ') bytes, sha $sha"
