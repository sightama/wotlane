#!/bin/sh
# ABOUTME: Runs hidden, muted AI fights on one stage at several Grow sizes and counts the windows in which a living monster stood still (stuck in a
# ABOUTME: building), so the size a stage can take is measured, not guessed. Needs the native runtime built (sh tools/build_runtime.sh).
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/grow_stuck.sh --stage <n> [--sizes "1000 1500 2000 3000"] [--seconds <s>] [--monsters "1,2,5"] [--seed <n>] [--build <dir>]
  --stage     stage number (1 Midtown Park, 2 Gamblers Gulch, 4 Metro City, 7 Baytown, 9 Tsunopolis, 11 Capitol)
  --sizes     Grow sizes in thousandths, one run each (WOTM_GROW_MILLI; 1000 is the game's own size) (default "1000 1500 2000 3000")
  --seconds   game seconds per run (default 90)
  --monsters  the AI monsters (default "1,2,5": player 1 is monster 3, so 4 fighters; all on the AI)
  --seed      WOTM_SEED (default 7: the same fights at every size as far as the sizes allow)
  --build     build folder inside the runtime folder (default build_dev)
Each run is hidden (WOTM_BACKGROUND=2) and muted; its log is <runtime>/grow_stuck/stage<n>_seed<s>_<size>.log, and tools/grow_stuck.py prints its
slots and the total of stuck windows (a living monster within 50 units of one place for 5 s). Prints one summary line per size.
EOF
}

stage= sizes="1000 1500 2000 3000" seconds=90 monsters="1,2,5" seed=7 build=build_dev
while [ $# -gt 0 ]; do
    case $1 in --stage|--sizes|--seconds|--monsters|--seed|--build) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --stage) stage=$2; shift 2 ;;
        --sizes) sizes=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --monsters) monsters=$2; shift 2 ;;
        --seed) seed=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
[ -n "$stage" ] || { usage >&2; exit 2; }
rt=$(runtime_dir)
exe=$rt/$build/ps2xRuntime/wotm
[ -x "$exe" ] || fail "no $exe (sh tools/build_runtime.sh)"
elf=$rt/discroot/SCUS_971.97
[ -f "$elf" ] || fail "no $elf (sh tools/setup_runtime.sh)"
if [ -z "${PS2X_CD_IMAGE:-}" ]; then
    [ -f "$rt/.wotm_iso" ] || fail "no ISO: set PS2X_CD_IMAGE (or run sh tools/setup_runtime.sh)"
    PS2X_CD_IMAGE=$(cat "$rt/.wotm_iso")
fi
need timeout caffeinate
out=$rt/grow_stuck
mkdir -p "$out"
export PS2X_CD_IMAGE PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 PS2X_FMV=1
export WOTM_MATCH="3,$stage,$monsters" WOTM_FIXEDSTEP=1 WOTM_SEED=$seed WOTM_MUTE=1 WOTM_AIVSAI=1 WOTM_BACKGROUND=2
export WOTM_MODIFIERS=grow WOTM_POSLOG=30
for size in $sizes; do
    log=$out/stage${stage}_seed${seed}_$size.log
    (cd "$rt/discroot" && WOTM_GROW_MILLI=$size caffeinate -d timeout "$seconds" "$exe" "$elf" 2>"$log" >/dev/null) || true
    printf 'stage %s size %s: ' "$stage" "$size"
    python3 "$REPO/tools/grow_stuck.py" "$log" | grep -E '^(total|climbs|climb checks):' | tr '\n' ' '; echo
done
