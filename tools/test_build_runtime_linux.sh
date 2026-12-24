#!/bin/sh
# ABOUTME: Checks tools/build_runtime_linux.sh's container call with a fake docker: CMAKE_BUILD_PARALLEL_LEVEL, when set, goes into the
# ABOUTME: container (its ninja would use every CPU the VM has otherwise), and nothing is added when it is not set. Usage: sh tools/test_build_runtime_linux.sh
set -eu
case ${1:-} in -h|--help) echo "usage: sh tools/test_build_runtime_linux.sh"; exit 0 ;; esac
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fails=0
check() { if [ "$2" = "$3" ]; then echo "ok     $1"; else echo "FAILED $1: got \"$2\", wanted \"$3\""; fails=$((fails + 1)); fi; }

# a repo of its own (the script takes its repo from where it lies): the script, posix_env.sh, a translated game, a git folder
repo=$tmp/repo
mkdir -p "$repo/tools" "$repo/recomp/retail" "$tmp/rt" "$tmp/bin"
cp "$here/build_runtime_linux.sh" "$here/posix_env.sh" "$repo/tools/"
: >"$repo/recomp/retail/register_functions.cpp"
git -C "$repo" init -q
# docker: `build` succeeds, `run` writes its arguments one per line
cat >"$tmp/bin/docker" <<EOF
#!/bin/sh
[ "\$1" = run ] && printf '%s\n' "\$@" >"$tmp/run_args"
exit 0
EOF
chmod +x "$tmp/bin/docker"
run() { rm -f "$tmp/run_args"; PATH="$tmp/bin:$PATH" WOTM_RECOMP_DIR="$tmp/rt" "$@" sh "$repo/tools/build_runtime_linux.sh" >"$tmp/out" 2>&1; }

run env CMAKE_BUILD_PARALLEL_LEVEL=3
check "CMAKE_BUILD_PARALLEL_LEVEL=3 goes into the container" "$(grep -c '^CMAKE_BUILD_PARALLEL_LEVEL=3$' "$tmp/run_args" 2>/dev/null || true)" 1
run env -u CMAKE_BUILD_PARALLEL_LEVEL
check "unset: the run has no CMAKE_BUILD_PARALLEL_LEVEL" "$(grep -c 'CMAKE_BUILD_PARALLEL_LEVEL' "$tmp/run_args" 2>/dev/null || true)" 0
check "unset: the container still runs" "$([ -f "$tmp/run_args" ] && echo ran)" ran

[ "$fails" -eq 0 ] && echo "all ok" || { echo "$fails FAILED"; exit 1; }
