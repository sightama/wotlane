#!/bin/sh
# ABOUTME: Preprocesses the translation unit that compiles native/runtime/wotm_live.inc (ps2_runtime.cpp of the wotm target) without
# ABOUTME: line markers, so two trees' outputs can be diffed: a pure move between included files gives the same text.
# Usage: sh preprocess_tu.sh <build folder, e.g. runtime/build_dev> <output file>
# Reads the compile command from <build>/compile_commands.json (configure the build folder first: tools/setup_runtime.sh --skip-build).
set -e
build=$1; out=$2
[ -n "$build" ] && [ -n "$out" ] || { echo "usage: sh preprocess_tu.sh <build folder> <output file>" >&2; exit 2; }
db=$build/compile_commands.json
[ -f "$db" ] || { echo "no $db: configure the build folder first" >&2; exit 1; }
cmd=$(jq -r '[.[] | select((.file | endswith("/src/lib/ps2_runtime.cpp")) and (.command | contains("ps2_runtime_game.dir")))][0].command // empty' "$db")
[ -n "$cmd" ] || { echo "no ps2_runtime.cpp (ps2_runtime_game) entry in $db" >&2; exit 1; }
# compile only to preprocessed text: drop the object and dependency outputs, add -E -P
cmd=$(printf '%s' "$cmd" | sed -e 's/ -o [^ ]*//' -e 's/ -MD//' -e 's/ -MT [^ ]*//' -e 's/ -MF [^ ]*//' -e 's/ -c / -E -P /')
eval "$cmd" > "$out"
echo "$out: $(wc -l < "$out") lines"
