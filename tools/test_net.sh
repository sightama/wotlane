#!/bin/sh
# ABOUTME: macOS/Linux counterpart of tools\build_net.bat: builds the netcode without the game (native/net: wotm_server and
# ABOUTME: wotm_net_test) in native/net/build and runs the tests (in WOTM_NET_TEST_SHARDS processes, default 1). Exit 0 when all pass.
set -eu
. "$(dirname "$0")/posix_env.sh"

case ${1-} in
    -h|--help) echo "usage: sh tools/test_net.sh [notest | <part of a test name>]   (logs: native/net/build/build.log, test.log or test.<K>.log;"
               echo "  WOTM_NET_TEST_SHARDS=N runs the tests in N processes side by side: tools/net_test_shards.sh)"; exit 0 ;;
esac

build=$REPO/native/net/build
if [ ! -f "$build/build.ninja" ]; then
    cmake -S "$REPO/native/net" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null || fail "configure failed"
fi
start=$(date +%s)
cmake --build "$build" >"$build/build.log" 2>&1 || {
    grep -E 'error|warning' "$build/build.log" | head -10 >&2
    fail "build failed; full log: $build/build.log"
}
grep -E 'warning' "$build/build.log" | head -5 >&2 || true
echo "build took $(($(date +%s) - start)) s"
[ "${1-}" = notest ] && exit 0
exec sh "$REPO/tools/net_test_shards.sh" "$build/wotm_net_test" "$build" ${1+"$1"}
