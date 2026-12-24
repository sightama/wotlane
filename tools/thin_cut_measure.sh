#!/bin/sh
# ABOUTME: Measures a thin client's stream per seat with and without the area of interest (WOTM_THIN_AOI): the native round trip
# ABOUTME: (WOTM_THIN_SELFTEST) of an AI-only fight records every seat's frame as the server's copy does and packs it as the server does.
set -eu
. "$(dirname "$0")/posix_env.sh"

usage() {
    cat <<EOF
usage: sh tools/thin_cut_measure.sh [--seats <list>] [--aoi <list>] [--players <n>] [--seconds <s>] [--stage <n>] [--match <spec>] [--build <dir>]
                                   [--out <dir>] [--bytes-log] [--env VAR=VALUE]...
  --seats    comma list of fight sizes, each a world of that many seats, every one of them a monster (default 8,16)
  --aoi      comma list of area of interest radii in world units, 0 for none (default 0,1500)
  --players  the fight's players (WOTM_PLAYERS; default: every seat). 1 checks the sounds placed for seat 1 against the game's own mix,
             which is a single listener's only with one player (the [thin] sounds placed line)
  --seconds  length of each run (default 90; the report averages the 300-frame lines after the first)
  --stage    stage (WOTM_MATCH's last field, default 1: Central)
  --match    the fight's monsters, comma list without the stage (default the first <seats> of 3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7); past 16
             it needs WOTM_PAST16=1 and the 128 MB build (--env WOTM_PAST16=1 --build build_server)
  --build    native build folder (default build_dev)
  --out      folder for the logs and summary.txt (default <runtime>/thincut/<date_time>)
  --bytes-log  each run also writes every seat's frame, part by part, to <out>/<seats>s_aoi<radius>.bytes.csv (WOTM_THIN_BYTESLOG) and
             prints its median and 95th percentile (tools/thin_bytes.py)
  --env      a variable more for every run (repeatable; e.g. WOTM_THIN_QPALETTE=1); no spaces in it
Every run is AI only (WOTM_AIVSAI=1), WOTM_SEED=7, at 30 Hz (WOTM_FIXEDSTEP=2), headless and muted, with the copy's view (WOTM_LOCALPLAYER=1)
and every other seat recorded from its own view (WOTM_THIN_SEATS: seats 2 to 4 the game views, 5 to 16 the chase cameras). Per run the
summary gives seat 1's frame and the other seats' (KB raw and packed with zstd against that seat's frame before, as the server sends it to
a client following that seat) and what the area of interest left out. Mbit/s is at 30 frames a second. Run it in a heavy-run slot.
Full game logs: <out>/<seats>s_aoi<radius>.log.
EOF
}
seats=8,16 aoi=0,1500 players= seconds=90 stage=1 match= build=build_dev out= extra= byteslog=
while [ $# -gt 0 ]; do
    case $1 in --seats|--aoi|--players|--seconds|--stage|--match|--build|--out|--env) [ $# -ge 2 ] || { usage >&2; exit 2; } ;; esac
    case $1 in
        -h|--help) usage; exit 0 ;;
        --seats) seats=$2; shift 2 ;;
        --aoi) aoi=$2; shift 2 ;;
        --players) players=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --stage) stage=$2; shift 2 ;;
        --match) match=$2; shift 2 ;;
        --bytes-log) byteslog=1; shift ;;
        --build) build=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        --env)
            case $2 in *=*) ;; *) fail "--env takes VAR=VALUE, not $2" ;; esac
            case $2 in *' '*) fail "--env $2: no spaces" ;; esac
            extra="$extra $2"; shift 2 ;;
        *) usage >&2; exit 2 ;;
    esac
done
# a --match is one fight: every --seats must be its length
if [ -n "$match" ]; then
    count=$(printf '%s\n' "$match" | tr ',' '\n' | grep -c .)
    for n in $(printf '%s\n' "$seats" | tr ',' ' '); do
        [ "$n" = "$count" ] || fail "--match has $count monsters, but --seats asks for $n (give --seats $count)"
    done
fi
rt=$(runtime_dir)
exe=$rt/$build/ps2xRuntime/wotm
[ -x "$exe" ] || fail "no $exe (sh tools/build_runtime.sh)"
elf=$rt/discroot/SCUS_971.97
[ -f "$elf" ] || fail "no $elf (sh tools/setup_runtime.sh)"
[ -f "$rt/.wotm_iso" ] || fail "no ISO (sh tools/setup_runtime.sh)"
need gtimeout awk
[ -n "$out" ] || out=$rt/thincut/$(date +%Y%m%d_%H%M%S)
case $out in /*) ;; *) out=$PWD/$out ;; esac   # the game runs in discroot
mkdir -p "$out"
summary=$out/summary.txt
: >"$summary"

# the first n monsters of a fixed rotation (repeats get the next free costume), then the stage
match_for() {
    if [ -n "$match" ]; then printf '%s,%s\n' "$match" "$2"; return; fi
    printf '%s\n' "3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7" | cut -d, -f1-"$1" | sed "s/\$/,$2/"
}
# the mean of the numbers awk program `prog` takes from each matching line, past the first such line
mean_of() {
    awk -v re="$1" "$2"' END { if (n > 1) printf "%.1f", (s - first) / (n - 1); else printf "-" }' "$3"
}

for n in $(printf '%s\n' "$seats" | tr ',' ' '); do
    mask=$(awk -v n="$n" 'BEGIN { m = 0; for (i = 1; i < n; i++) m += 2 ^ i; printf "0x%X", m }')
    for r in $(printf '%s\n' "$aoi" | tr ',' ' '); do
        log=$out/${n}s_aoi$r.log
        echo "run: $n seats, area of interest $r${extra:+, with$extra}; log $log"
        # shellcheck disable=SC2086
        (cd "$rt/discroot" && env PS2X_CD_IMAGE="$(cat "$rt/.wotm_iso")" PS2X_NO_VU1=1 PS2X_NO_VIF1=1 PS2X_NO_GS=1 PS2X_SCENE=1 \
            PS2X_SKIP_MOVIES=1 PS2X_SKIP_CMOVIE=1 WOTM_MATCH="$(match_for "$n" "$stage")" WOTM_PLAYERS="${players:-$n}" WOTM_AIVSAI=1 WOTM_SEED=7 \
            WOTM_FIXEDSTEP=2 WOTM_LOCALPLAYER=1 WOTM_HEADLESS=1 WOTM_MUTE=1 WOTM_SETTINGS=0 WOTM_BACKGROUND=2 WOTM_THIN_SELFTEST=1 \
            WOTM_THIN_SEATS="$mask" WOTM_THIN_AOI="$r" WOTM_THIN_BYTESLOG="${byteslog:+$out/${n}s_aoi$r.bytes.csv}" $extra gtimeout "$seconds" "$exe" "$elf" 2>"$log" >/dev/null) || true
        seat1raw=$(mean_of 'round trip: 300 frames' '/round trip: 300 frames/ { match($0, /recorded, [0-9.]+ KB/); v = substr($0, RSTART + 10, RLENGTH - 13) + 0; if (!n++) first = v; s += v }' "$log")
        seat1packed=$(mean_of 'packed' '/round trip: 300 frames/ { match($0, /packed [0-9.]+ KB/); v = substr($0, RSTART + 7, RLENGTH - 10) + 0; if (!n++) first = v; s += v }' "$log")
        otherraw=$(mean_of 'other seats' '/\[thin\] other seats:/ { match($0, /and [0-9.]+ KB each/); v = substr($0, RSTART + 4, RLENGTH - 12) + 0; if (!n++) first = v; s += v }' "$log")
        otherpacked=$(mean_of 'other seats' '/\[thin\] other seats:/ { match($0, /\([0-9.]+ packed\)/); v = substr($0, RSTART + 1, RLENGTH - 9) + 0; if (!n++) first = v; s += v }' "$log")
        bad=$(awk '/that did not come back the same/ { match($0, /, [0-9]+ that did not/); s += substr($0, RSTART + 2, RLENGTH - 15) } END { print s + 0 }' "$log")
        cut=$(grep '\[thin\] area of interest' "$log" | tail -1 | sed 's/^\[thin\] //' || true)
        placed=$(grep '\[thin\] sounds placed' "$log" | tail -1 | sed 's/^\[thin\] //' || true)
        mbit() { awk -v k="$1" 'BEGIN { if (k == "-") print "-"; else printf "%.2f", k * 1024 * 8 * 30 / 1e6 }'; }
        {
            echo "$n seats, area of interest $r: seat 1 $seat1raw KB raw, $seat1packed KB packed ($(mbit "$seat1packed") Mbit/s);" \
                "other seats $otherraw KB raw, $otherpacked KB packed ($(mbit "$otherpacked") Mbit/s); round trip mismatches $bad"
            [ -n "$cut" ] && echo "  $cut"
            [ -n "$placed" ] && echo "  $placed"
        } | tee -a "$summary"
        [ -n "$byteslog" ] && python3 "$REPO/tools/thin_bytes.py" "$out/${n}s_aoi$r.bytes.csv" | tee -a "$summary"
    done
done
echo "summary: $summary"
