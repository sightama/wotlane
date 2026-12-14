#!/bin/sh
# ABOUTME: Starts, stops and checks the GCP copy VM over the Compute Engine REST API using the VM metadata server's access token.
# ABOUTME: Enforces a monthly running-hours cap in a local ledger and optionally falls back to a spare VM after repeated start failures.
set -eu

usage() {
    cat <<'EOF'
usage: copy_vm.sh [--config <file>] start|stop|status|budget|enforce
  start    start the copy VM if under the monthly running-hours budget (no-op if already running)
  stop     stop the copy VM (and the fallback VM if configured; no-op if already stopped)
  status   print the VM status and current month's running hours
  budget   print the current month's running hours from the local ledger (no network call)
  enforce  reconcile running state against GCE and stop the copy VM if monthly budget is reached

Configuration via environment variables or key=value config file (default /etc/wotlane/copy-vm.conf;
environment variables override the file):
  COPY_VM_PROJECT         GCP project id (required)
  COPY_VM_ZONE            GCP zone of the copy VM, e.g. us-east1-b (required)
  COPY_VM_INSTANCE        GCP instance name of the copy VM (required)
  COPY_VM_BUDGET_HOURS    monthly cap in running hours (default 75)
  COPY_VM_STATE_DIR       directory for the monthly usage ledger (default /var/lib/wotlane/copy-vm)
  COPY_VM_FALLBACK        optional spare VM (<instance> or <zone>/<instance>) tried after failures
  COPY_VM_FALLBACK_AFTER  consecutive primary start failures before trying fallback (default 2)
  COPY_VM_SINCE           optional UTC time (YYYY-MM-DDTHH:MM:SSZ) the VM became the copy VM: running time before it never counts
                          (a VM adopted while already running: GCE reports its last start, from before the adoption)
  COPY_VM_CURL_TIMEOUT    max seconds per HTTP request (default 8)
  COPY_VM_METADATA_URL    metadata token endpoint (default GCE metadata server)
  COPY_VM_COMPUTE_URL     Compute Engine API base URL (default https://compute.googleapis.com/compute/v1)
EOF
}

die_usage() {
    printf 'copy_vm: %s\n' "$1" >&2
    exit 2
}

die() {
    printf '%s\n' "$1" >&2
    exit 1
}

# Parse CLI flags
cli_config=
while [ $# -gt 0 ]; do
    case $1 in
        -h|--help)
            usage
            exit 0
            ;;
        --config)
            [ $# -ge 2 ] || die_usage "--config requires a path"
            cli_config=$2
            shift 2
            ;;
        --)
            shift
            break
            ;;
        -*)
            die_usage "unknown option: $1"
            ;;
        *)
            break
            ;;
    esac
done

[ $# -eq 1 ] || die_usage "expected one command: start|stop|status|budget|enforce"
cmd=$1
case $cmd in
    start|stop|status|budget|enforce) ;;
    *) die_usage "unknown command: $cmd (expected start|stop|status|budget|enforce)" ;;
esac

# Remember which env vars were explicitly supplied so config file values do not overwrite them
env_project=${COPY_VM_PROJECT+set}
env_zone=${COPY_VM_ZONE+set}
env_instance=${COPY_VM_INSTANCE+set}
env_budget=${COPY_VM_BUDGET_HOURS+set}
env_state_dir=${COPY_VM_STATE_DIR+set}
env_metadata_url=${COPY_VM_METADATA_URL+set}
env_compute_url=${COPY_VM_COMPUTE_URL+set}
env_fallback=${COPY_VM_FALLBACK+set}
env_fallback_after=${COPY_VM_FALLBACK_AFTER+set}
env_curl_timeout=${COPY_VM_CURL_TIMEOUT+set}
env_since=${COPY_VM_SINCE+set}

config_file=${cli_config:-${COPY_VM_CONFIG:-/etc/wotlane/copy-vm.conf}}
if [ -n "$cli_config" ] && [ ! -r "$cli_config" ]; then
    die_usage "cannot read config file: $cli_config"
fi

# Safe key=value parser: never executes shell code in the config file
if [ -r "$config_file" ]; then
    while IFS= read -r raw_line || [ -n "$raw_line" ]; do
        # Strip leading/trailing whitespace and skip empty/comment lines
        line=$(printf '%s\n' "$raw_line" | awk '{ gsub(/^[ \t]+|[ \t\r]+$/, ""); print }')
        case $line in
            ''|'#'*) continue ;;
            *=*) ;;
            *) continue ;;
        esac
        key=${line%%=*}
        val=${line#*=}
        key=$(printf '%s\n' "$key" | awk '{ gsub(/[ \t]+$/, ""); print }')
        val=$(printf '%s\n' "$val" | awk '{ gsub(/^[ \t]+/, ""); print }')
        case $val in
            '"'*'"') val=${val#\"}; val=${val%\"} ;;
            "'"*"'") val=${val#\'}; val=${val%\'} ;;
        esac
        case $key in
            COPY_VM_PROJECT)        [ -n "$env_project" ]        || COPY_VM_PROJECT=$val ;;
            COPY_VM_ZONE)           [ -n "$env_zone" ]           || COPY_VM_ZONE=$val ;;
            COPY_VM_INSTANCE)       [ -n "$env_instance" ]       || COPY_VM_INSTANCE=$val ;;
            COPY_VM_BUDGET_HOURS)   [ -n "$env_budget" ]         || COPY_VM_BUDGET_HOURS=$val ;;
            COPY_VM_STATE_DIR)      [ -n "$env_state_dir" ]      || COPY_VM_STATE_DIR=$val ;;
            COPY_VM_METADATA_URL)   [ -n "$env_metadata_url" ]   || COPY_VM_METADATA_URL=$val ;;
            COPY_VM_COMPUTE_URL)    [ -n "$env_compute_url" ]    || COPY_VM_COMPUTE_URL=$val ;;
            COPY_VM_FALLBACK)       [ -n "$env_fallback" ]       || COPY_VM_FALLBACK=$val ;;
            COPY_VM_FALLBACK_AFTER) [ -n "$env_fallback_after" ] || COPY_VM_FALLBACK_AFTER=$val ;;
            COPY_VM_CURL_TIMEOUT)   [ -n "$env_curl_timeout" ]   || COPY_VM_CURL_TIMEOUT=$val ;;
            COPY_VM_SINCE)          [ -n "$env_since" ]         || COPY_VM_SINCE=$val ;;
        esac
    done <"$config_file"
fi

project=${COPY_VM_PROJECT:-}
zone=${COPY_VM_ZONE:-}
instance=${COPY_VM_INSTANCE:-}
budget_hours=${COPY_VM_BUDGET_HOURS:-75}
state_dir=${COPY_VM_STATE_DIR:-/var/lib/wotlane/copy-vm}
metadata_url=${COPY_VM_METADATA_URL:-http://metadata.google.internal/computeMetadata/v1/instance/service-accounts/default/token}
compute_url=${COPY_VM_COMPUTE_URL:-https://compute.googleapis.com/compute/v1}
fallback=${COPY_VM_FALLBACK:-}
fallback_after=${COPY_VM_FALLBACK_AFTER:-2}
since=${COPY_VM_SINCE:-}
curl_timeout=${COPY_VM_CURL_TIMEOUT:-8}
now=${COPY_VM_NOW:-$(date -u +%s)}

valid_gce_name() {
    printf '%s\n' "$1" | awk '/^[A-Za-z0-9][A-Za-z0-9-]*$/ { ok = 1 } END { exit(ok ? 0 : 1) }'
}

valid_uint() {
    printf '%s\n' "$1" | awk '/^[0-9]+$/ { ok = 1 } END { exit(ok ? 0 : 1) }'
}

[ -n "$project" ]  || die_usage "COPY_VM_PROJECT is required"
[ -n "$zone" ]     || die_usage "COPY_VM_ZONE is required"
[ -n "$instance" ] || die_usage "COPY_VM_INSTANCE is required"
valid_gce_name "$project"  || die_usage "invalid COPY_VM_PROJECT: $project"
valid_gce_name "$zone"     || die_usage "invalid COPY_VM_ZONE: $zone"
valid_gce_name "$instance" || die_usage "invalid COPY_VM_INSTANCE: $instance"
valid_uint "$budget_hours" || die_usage "invalid COPY_VM_BUDGET_HOURS: $budget_hours"
# a plain UTC time on one line, every field in range and the day in its month (leap years too): checked here because
# parse_rfc3339 checks only the shape and would roll 2026-04-31 over to May 1st
valid_since() {
    printf '%s\n' "$1" | awk -F'[-T:Z]' '
        NR == 1 && /^[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z$/ {
            y = $1 + 0; m = $2 + 0; d = $3 + 0
            leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0
            maxd = (m == 2) ? (leap ? 29 : 28) : (m == 4 || m == 6 || m == 9 || m == 11) ? 30 : 31
            ok = m >= 1 && m <= 12 && d >= 1 && d <= maxd && $4 + 0 < 24 && $5 + 0 < 60 && $6 + 0 < 60
        }
        END { exit(NR == 1 && ok ? 0 : 1) }'
}
[ -z "$since" ] || valid_since "$since" || die_usage "invalid COPY_VM_SINCE (a UTC time like 2026-12-14T02:44:26Z): $since"
valid_uint "$fallback_after" && [ "$fallback_after" -ge 1 ] || die_usage "invalid COPY_VM_FALLBACK_AFTER: $fallback_after"
valid_uint "$curl_timeout" && [ "$curl_timeout" -ge 1 ] || die_usage "invalid COPY_VM_CURL_TIMEOUT: $curl_timeout"
valid_uint "$now" || die_usage "invalid COPY_VM_NOW: $now"

fb_zone=
fb_instance=
if [ -n "$fallback" ]; then
    case $fallback in
        */*)
            fb_zone=${fallback%%/*}
            fb_instance=${fallback#*/}
            ;;
        *)
            fb_zone=$zone
            fb_instance=$fallback
            ;;
    esac
    valid_gce_name "$fb_zone"     || die_usage "invalid COPY_VM_FALLBACK zone: $fb_zone"
    valid_gce_name "$fb_instance" || die_usage "invalid COPY_VM_FALLBACK instance: $fb_instance"
fi

compute_url=${compute_url%/}
primary_key="$zone/$instance"
fb_key=
[ -n "$fb_instance" ] && fb_key="$fb_zone/$fb_instance"

mkdir -p "$state_dir"
ledger="$state_dir/ledger.log"
fail_file="$state_dir/primary_failures"
lock_dir="$state_dir/.lock"
reap_dir="$state_dir/.lock.reap"
look_lock="$state_dir/.lock.look.$$"        # touched at this run's look at a lock with no pid (abandoned)
look_reap="$state_dir/.lock.reap.look.$$"
lock_held=0
curl_pid=

cleanup() {
    # Every caller exits right after; ignoring INT and TERM (also in the rm below) keeps a second signal from cutting it short
    trap '' INT TERM
    if [ -n "$curl_pid" ]; then
        kill "$curl_pid" 2>/dev/null || true
        curl_pid=
    fi
    if [ "$lock_held" -eq 1 ]; then
        lock_held=0
        rm -rf "$lock_dir"
    fi
    rm -f "$look_lock" "$look_reap"
}
trap_signals_to_cleanup() {
    trap 'cleanup; exit 130' INT
    trap 'cleanup; exit 143' TERM
}
trap cleanup EXIT
trap_signals_to_cleanup

# One try at the lock. A TERM or INT that lands during the mkdir (it can come while the shell still waits for mkdir to exit) is held
# until lock_held records the outcome, so the trap never leaves behind a lock this run made. mkdir itself ignores them, so a signal to
# the whole process group cannot kill it after it made the lock and before it reported success
try_lock() {
    pending=
    trap 'pending=143' TERM
    trap 'pending=130' INT
    if (trap '' INT TERM; exec mkdir "$lock_dir") 2>/dev/null; then
        lock_held=1
    fi
    trap_signals_to_cleanup
    if [ -n "$pending" ]; then
        cleanup
        exit "$pending"
    fi
    [ "$lock_held" -eq 1 ]
}

# What a lock directory ($1) holds: pid:<holder> once its holder wrote its pid, nopid before that; empty when there is none or it could
# not be read (a cat killed by a signal to the whole process group reads as nothing, never as nopid)
lock_identity() {
    if holder=$(cat "$1/pid" 2>/dev/null); then
        if [ -n "$holder" ]; then
            printf 'pid:%s\n' "$holder"
        else
            echo nopid
        fi
    elif [ -d "$1" ] && [ ! -e "$1/pid" ]; then
        echo nopid
    fi
}

# Whether the lock directory $1 was left by a run that is gone. $2: what it held at this run's previous look, $3: a file touched then.
# A holder whose pid is not running is gone. A lock with no pid is gone when it had none at that look either and has not changed since
# (a holder killed with SIGKILL between its mkdir and its pid): a lock taken since, or one its holder is removing, is newer than that look.
# Leaves what it holds now in `id`
abandoned() {
    id=$(lock_identity "$1")
    case $id in
        pid:*) ! kill -0 "${id#pid:}" 2>/dev/null ;;
        nopid) [ "$2" = nopid ] && [ -e "$3" ] && newer=$(find "$1" -prune -newer "$3" 2>/dev/null) && [ -z "$newer" ] ;;
        *) return 1 ;;
    esac
}

# Removes the state lock if it still holds $1 and is still abandoned. Only a reaper removes another run's lock, one at a time under the
# reap lock, and it looks again under it, so two runs that judged the same lock abandoned can never remove a lock a third run took
# since. TERM and INT wait until the reap lock is gone again (its rm calls ignore them), so it is left behind only by SIGKILL or a
# signal to the whole process group in the instant before such an rm; a waiter then clears it the same way, once abandoned. That
# clearing has no lock above it, so two waiters clearing one left reap lock at once can still race (an OS lock such as flock would close
# it; macOS has no flock). False when another run holds the reap lock
reap_lock() {
    pending=
    trap 'pending=143' TERM
    trap 'pending=130' INT
    reaped=0
    if (trap '' INT TERM; exec mkdir "$reap_dir") 2>/dev/null; then
        reaped=1
        printf '%s\n' "$$" >"$reap_dir/pid"
        if [ "$(lock_identity "$lock_dir")" = "$1" ] && abandoned "$lock_dir" "$seen_lock" "$look_lock"; then
            (trap '' INT TERM; exec rm -rf "$lock_dir")
        fi
        (trap '' INT TERM; exec rm -rf "$reap_dir")
    elif abandoned "$reap_dir" "$seen_reap" "$look_reap"; then
        (trap '' INT TERM; exec rm -rf "$reap_dir")
        seen_reap=
    else
        seen_reap=$id
        touch "$look_reap"
    fi
    trap_signals_to_cleanup
    if [ -n "$pending" ]; then
        cleanup
        exit "$pending"
    fi
    [ "$reaped" -eq 1 ]
}

acquire_lock() {
    tries=0
    seen_lock=
    seen_reap=
    while ! try_lock; do
        # a lock left by a run that is gone (with any curl.cfg it left after a SIGKILL) is removed; any other is waited on
        if abandoned "$lock_dir" "$seen_lock" "$look_lock"; then
            reap_lock "$id" || sleep 1
            seen_lock=
        else
            seen_lock=$id
            touch "$look_lock"
            sleep 1
        fi
        tries=$((tries + 1))
        [ "$tries" -lt 10 ] || die "state-lock-busy"
    done
    # try_lock already set lock_held, so a signal during the setup below still removes the lock
    printf '%s\n' "$$" >"$lock_dir/pid"
    rm -f "$lock_dir/curl.cfg" "$lock_dir/curl.out"
    rm -f "$look_lock" "$look_reap"
}

# Pure POSIX awk calendar helpers + ledger usage computation for the UTC month of `now`
month_stats() {
    awk -v now="$now" -v ledger_path="$ledger" -v since="$since_epoch" '
    function floor_div(a, b) {
        return (a >= 0) ? int(a / b) : -int((-a + b - 1) / b)
    }
    function days_from_civil(y, m, d,   era, yoe, doy, doe) {
        if (m <= 2) y -= 1
        era = floor_div(y, 400)
        yoe = y - era * 400
        doy = int((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5) + d - 1
        doe = yoe * 365 + int(yoe / 4) - int(yoe / 100) + doy
        return era * 146097 + doe - 719468
    }
    function civil_ym(days,   z, era, doe, yoe, y, doy, mp, m) {
        z = days + 719468
        era = floor_div(z, 146097)
        doe = z - era * 146097
        yoe = int((doe - int(doe / 1460) + int(doe / 36524) - int(doe / 146096)) / 365)
        y = yoe + era * 400
        doy = doe - (365 * yoe + int(yoe / 4) - int(yoe / 100))
        mp = int((5 * doy + 2) / 153)
        m = mp + (mp < 10 ? 3 : -9)
        if (m <= 2) y += 1
        ym_y = y
        ym_m = m
    }
    function overlap(a, b, lo, hi,   s, e) {
        s = (a > lo) ? a : lo
        e = (b < hi) ? b : hi
        return (e > s) ? (e - s) : 0
    }
    BEGIN {
        days = floor_div(now, 86400)
        civil_ym(days)
        month_start = days_from_civil(ym_y, ym_m, 1) * 86400
        # COPY_VM_SINCE: nothing before the VM became the copy VM counts, however its sessions were recorded
        if (since + 0 > month_start) month_start = since + 0
        ym_str = sprintf("%04d-%02d", ym_y, ym_m)
        total = 0
        while ((getline line < ledger_path) > 0) {
            n = split(line, f, /[ \t]+/)
            if (n < 3) continue
            t = f[1] + 0
            ev = f[2]
            vm = f[3]
            if (ev == "start") {
                if (!(vm in open_start)) open_start[vm] = t
            } else if (ev == "stop") {
                if (vm in open_start) {
                    total += overlap(open_start[vm], t, month_start, now)
                    delete open_start[vm]
                }
            }
        }
        close(ledger_path)
        for (vm in open_start) {
            total += overlap(open_start[vm], now, month_start, now)
        }
        printf "%d %s\n", total, ym_str
    }'
}

ledger_open_start() {
    vm_target=$1
    [ -f "$ledger" ] || return 0
    awk -v target="$vm_target" '
    {
        if (NF < 3) next
        if ($3 != target) next
        if ($2 == "start") {
            if (!has) { has = 1; st = $1 }
        } else if ($2 == "stop") {
            has = 0; st = ""
        }
    }
    END { if (has) print st }
    ' "$ledger"
}

ledger_last_stop() {
    vm_target=$1
    [ -f "$ledger" ] || { printf '0\n'; return 0; }
    awk -v target="$vm_target" '
    BEGIN { last = 0 }
    {
        if (NF < 3) next
        if ($3 != target) next
        if ($2 == "stop" && ($1 + 0) > last) last = $1 + 0
    }
    END { printf "%.0f\n", last }
    ' "$ledger"
}

ledger_prune() {
    [ -f "$ledger" ] || return 0
    lines=$(wc -l <"$ledger" | awk '{ print $1 }')
    [ "$lines" -gt 200 ] || return 0
    awk -v now="$now" '
    function floor_div(a, b) {
        return (a >= 0) ? int(a / b) : -int((-a + b - 1) / b)
    }
    function days_from_civil(y, m, d,   era, yoe, doy, doe) {
        if (m <= 2) y -= 1
        era = floor_div(y, 400)
        yoe = y - era * 400
        doy = int((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5) + d - 1
        doe = yoe * 365 + int(yoe / 4) - int(yoe / 100) + doy
        return era * 146097 + doe - 719468
    }
    function civil_ym(days,   z, era, doe, yoe, y, doy, mp, m) {
        z = days + 719468
        era = floor_div(z, 146097)
        doe = z - era * 146097
        yoe = int((doe - int(doe / 1460) + int(doe / 36524) - int(doe / 146096)) / 365)
        y = yoe + era * 400
        doy = doe - (365 * yoe + int(yoe / 4) - int(yoe / 100))
        mp = int((5 * doy + 2) / 153)
        m = mp + (mp < 10 ? 3 : -9)
        if (m <= 2) y += 1
        ym_y = y
        ym_m = m
    }
    BEGIN {
        civil_ym(floor_div(now, 86400))
        month_start = days_from_civil(ym_y, ym_m, 1) * 86400
        n = 0
    }
    {
        if (NF < 3) next
        t = $1 + 0; ev = $2; vm = $3
        if (ev == "start") {
            if (!(vm in open_start)) open_start[vm] = t
        } else if (ev == "stop") {
            if (t > last_stop[vm]) last_stop[vm] = t
            if (vm in open_start) {
                if (t >= month_start) {
                    out[++n] = open_start[vm] " start " vm
                    out[++n] = t " stop " vm
                    kept_vm[vm] = 1
                }
                delete open_start[vm]
            }
        }
    }
    END {
        for (vm in last_stop) {
            if (!(vm in kept_vm) && !(vm in open_start)) {
                print last_stop[vm] " stop " vm
            }
        }
        for (i = 1; i <= n; i++) print out[i]
        for (vm in open_start) print open_start[vm] " start " vm
    }' "$ledger" >"$lock_dir/ledger.tmp"
    mv "$lock_dir/ledger.tmp" "$ledger"
}

ledger_append() {
    printf '%s %s %s\n' "$1" "$2" "$3" >>"$ledger"
    ledger_prune
}

parse_rfc3339() {
    awk -v ts="$1" '
    function floor_div(a, b) {
        return (a >= 0) ? int(a / b) : -int((-a + b - 1) / b)
    }
    function days_from_civil(y, m, d,   era, yoe, doy, doe) {
        if (m <= 2) y -= 1
        era = floor_div(y, 400)
        yoe = y - era * 400
        doy = int((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5) + d - 1
        doe = yoe * 365 + int(yoe / 4) - int(yoe / 100) + doy
        return era * 146097 + doe - 719468
    }
    BEGIN {
        if (ts !~ /^[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9](\.[0-9]+)?(Z|[+-][0-9][0-9]:[0-9][0-9])$/) {
            print -1
            exit
        }
        y = substr(ts, 1, 4) + 0
        m = substr(ts, 6, 2) + 0
        d = substr(ts, 9, 2) + 0
        H = substr(ts, 12, 2) + 0
        M = substr(ts, 15, 2) + 0
        S = substr(ts, 18, 2) + 0
        rest = substr(ts, 20)
        sub(/^\.[0-9]+/, "", rest)
        tz = 0
        if (rest != "Z") {
            sign = (substr(rest, 1, 1) == "+") ? 1 : -1
            tzh = substr(rest, 2, 2) + 0
            tzm = substr(rest, 5, 2) + 0
            tz = sign * (tzh * 3600 + tzm * 60)
        }
        epoch = days_from_civil(y, m, d) * 86400 + H * 3600 + M * 60 + S - tz
        printf "%.0f\n", epoch
    }'
}

json_extract() {
    # Extract the first string value for JSON key "$1" from stdin (simple flat/GCE JSON fields)
    awk -v key="$1" '
    { body = body $0 "\n" }
    END {
        pat = "\"" key "\""
        pos = index(body, pat)
        if (pos == 0) exit 0
        s = substr(body, pos + length(pat))
        sub(/^[ \t\r\n]*:[ \t\r\n]*/, "", s)
        if (substr(s, 1, 1) != "\"") exit 0
        s = substr(s, 2)
        out = ""
        n = length(s)
        for (i = 1; i <= n; i++) {
            ch = substr(s, i, 1)
            if (ch == "\\") {
                # Keep escaped char marker so caller can detect unexpected escapes in tokens
                out = out "\\" substr(s, i + 1, 1)
                i++
                continue
            }
            if (ch == "\"") break
            out = out ch
        }
        print out
    }'
}

gce_error_reason() {
    code=$1
    body=$2
    reason=$(printf '%s' "$body" | json_extract reason)
    if [ -z "$reason" ]; then
        reason=$(printf '%s' "$body" | json_extract message | awk '{ gsub(/[^A-Za-z0-9._-]+/, "_"); print substr($0, 1, 80) }')
    fi
    if [ -n "$reason" ]; then
        printf '%s' "$reason"
    else
        printf 'http-%s' "$code"
    fi
}

token=
fetch_token() {
    out_file="$lock_dir/curl.out"
    curl_rc=0
    curl -sS --connect-timeout 4 --max-time "$curl_timeout" \
        -H "Metadata-Flavor: Google" \
        -w '\n%{http_code}' \
        "$metadata_url" >"$out_file" 2>/dev/null &
    curl_pid=$!
    wait "$curl_pid" || curl_rc=$?
    curl_pid=
    [ "$curl_rc" -eq 0 ] || die "metadata-unreachable"
    http_code=$(tail -n 1 "$out_file")
    body=$(sed '$d' "$out_file")
    [ "$http_code" = "200" ] || die "metadata-http-$http_code"
    token=$(printf '%s' "$body" | json_extract access_token)
    [ -n "$token" ] || die "metadata-no-token"
    printf '%s\n' "$token" | awk '/^[A-Za-z0-9._~+\/-]+=*$/ { ok = 1 } END { exit(ok ? 0 : 1) }' \
        || die "metadata-bad-token"
}

gce_http_code=
gce_body=
gce_request() {
    method=$1
    url=$2
    out_file="$lock_dir/curl.out"
    cfg_file="$lock_dir/curl.cfg"
    # Pass the bearer token via a lock-scoped config file (chmod 600) so it never appears in ps / /proc/cmdline
    if [ "$method" = "POST" ]; then
        (umask 077; printf 'header = "Authorization: Bearer %s"\nheader = "Content-Length: 0"\n' "$token" >"$cfg_file")
        curl_rc=0
        curl -sS --connect-timeout 4 --max-time "$curl_timeout" -K "$cfg_file" -X POST -w '\n%{http_code}' "$url" >"$out_file" 2>/dev/null &
        curl_pid=$!
        wait "$curl_pid" || curl_rc=$?
        curl_pid=
    else
        (umask 077; printf 'header = "Authorization: Bearer %s"\n' "$token" >"$cfg_file")
        curl_rc=0
        curl -sS --connect-timeout 4 --max-time "$curl_timeout" -K "$cfg_file" -w '\n%{http_code}' "$url" >"$out_file" 2>/dev/null &
        curl_pid=$!
        wait "$curl_pid" || curl_rc=$?
        curl_pid=
    fi
    rm -f "$cfg_file"
    if [ "$curl_rc" -ne 0 ]; then
        gce_http_code=000
        gce_body=
        return 1
    fi
    gce_http_code=$(tail -n 1 "$out_file")
    gce_body=$(sed '$d' "$out_file")
    case $gce_http_code in
        2??) return 0 ;;
        *)   return 1 ;;
    esac
}

inst_url() {
    printf '%s/projects/%s/zones/%s/instances/%s' "$compute_url" "$project" "$1" "$2"
}

# Record a start in the ledger whenever GCE reports a VM running/booting/stopping with no open ledger start
# (covers starts from console/deploy or a previous copy_vm.sh killed after sending POST /start).
ensure_open_start() {
    vm_key=$1
    body=$2
    [ -z "$(ledger_open_start "$vm_key")" ] || return 0
    start_t=$now
    last_start=$(printf '%s' "$body" | json_extract lastStartTimestamp)
    if [ -n "$last_start" ]; then
        parsed=$(parse_rfc3339 "$last_start")
        if [ "$parsed" -gt 0 ] && [ "$parsed" -le "$now" ]; then
            last_stop=$(ledger_last_stop "$vm_key")
            if [ "$parsed" -ge "$last_stop" ]; then
                start_t=$parsed
            elif [ "$last_stop" -le "$now" ]; then
                start_t=$last_stop
            fi
        fi
    fi
    ledger_append "$start_t" start "$vm_key"
}

# Reconcile an open ledger entry (or an unrecorded completed session) when GCE reports TERMINATED/STOPPED.
# GCE /start is asynchronous and can leave status=TERMINATED for a few seconds with the previous run's lastStopTimestamp;
# ignore a stale TERMINATED right after start unless lastStopTimestamp is at or after open_t (or 60s have passed).
reconcile_stopped() {
    vm_key=$1
    body=$2
    open_t=$(ledger_open_start "$vm_key")
    last_stop_str=$(printf '%s' "$body" | json_extract lastStopTimestamp)
    if [ -n "$open_t" ]; then
        stop_t=$now
        if [ -n "$last_stop_str" ]; then
            parsed=$(parse_rfc3339 "$last_stop_str")
            if [ "$parsed" -ge "$open_t" ] && [ "$parsed" -le "$now" ]; then
                stop_t=$parsed
                ledger_append "$stop_t" stop "$vm_key"
                return 0
            fi
        fi
        if [ $((now - open_t)) -lt 60 ]; then
            return 0
        fi
        ledger_append "$stop_t" stop "$vm_key"
        return 0
    fi
    # No open start: check if a whole session ran and ended outside this script since our last recorded stop
    last_start_str=$(printf '%s' "$body" | json_extract lastStartTimestamp)
    if [ -n "$last_start_str" ] && [ -n "$last_stop_str" ]; then
        st_ep=$(parse_rfc3339 "$last_start_str")
        sp_ep=$(parse_rfc3339 "$last_stop_str")
        prev_stop=$(ledger_last_stop "$vm_key")
        if [ "$st_ep" -gt 0 ] && [ "$sp_ep" -ge "$st_ep" ] && [ "$sp_ep" -le "$now" ] && [ "$sp_ep" -gt "$prev_stop" ]; then
            [ "$st_ep" -ge "$prev_stop" ] || st_ep=$prev_stop
            ledger_append "$st_ep" start "$vm_key"
            ledger_append "$sp_ep" stop "$vm_key"
        fi
    fi
}

read_failures() {
    if [ -f "$fail_file" ]; then
        n=$(cat "$fail_file" 2>/dev/null || echo 0)
        valid_uint "$n" && printf '%s\n' "$n" && return 0
    fi
    printf '0\n'
}

write_failures() {
    printf '%s\n' "$1" >"$fail_file"
}

format_budget_line() {
    used_s=$1
    ym=$2
    budget_s=$((budget_hours * 3600))
    awk -v u="$used_s" -v b="$budget_s" -v bh="$budget_hours" -v ym="$ym" '
    BEGIN {
        rem = (b > u) ? (b - u) : 0
        printf "month=%s used=%.2fh (%ds) budget=%dh remaining=%.2fh\n", ym, u / 3600.0, u, bh, rem / 3600.0
    }'
}

try_start_vm() {
    z=$1
    inst=$2
    vm_key="$z/$inst"
    if ! gce_request GET "$(inst_url "$z" "$inst")"; then
        start_err=$(gce_error_reason "$gce_http_code" "$gce_body")
        return 1
    fi
    st=$(printf '%s' "$gce_body" | json_extract status)
    case $st in
        RUNNING|STAGING|PROVISIONING)
            ensure_open_start "$vm_key" "$gce_body"
            stats=$(month_stats)
            used_s=${stats%% *}
            budget_s=$((budget_hours * 3600))
            if [ "$used_s" -ge "$budget_s" ]; then
                stop_err=
                stop_note=
                try_stop_vm "$z" "$inst" || true
                start_err=$(awk -v u="$used_s" -v bh="$budget_hours" 'BEGIN { printf "budget-exhausted (used=%.2fh/%dh)", u / 3600.0, bh }')
                return 3
            fi
            start_note="already-running $vm_key ($st)"
            return 0
            ;;
        STOPPING)
            ensure_open_start "$vm_key" "$gce_body"
            start_err="instance-stopping"
            return 2
            ;;
        TERMINATED|STOPPED)
            reconcile_stopped "$vm_key" "$gce_body"
            ;;
    esac
    # Enforce monthly budget right before starting
    stats=$(month_stats)
    used_s=${stats%% *}
    budget_s=$((budget_hours * 3600))
    if [ "$used_s" -ge "$budget_s" ]; then
        start_err=$(awk -v u="$used_s" -v bh="$budget_hours" 'BEGIN { printf "budget-exhausted (used=%.2fh/%dh)", u / 3600.0, bh }')
        return 3
    fi
    if ! gce_request POST "$(inst_url "$z" "$inst")/start"; then
        start_err=$(gce_error_reason "$gce_http_code" "$gce_body")
        return 1
    fi
    if [ -z "$(ledger_open_start "$vm_key")" ]; then
        ledger_append "$now" start "$vm_key"
    fi
    start_note="started $vm_key"
    return 0
}

try_stop_vm() {
    z=$1
    inst=$2
    vm_key="$z/$inst"
    if ! gce_request GET "$(inst_url "$z" "$inst")"; then
        stop_err=$(gce_error_reason "$gce_http_code" "$gce_body")
        return 1
    fi
    st=$(printf '%s' "$gce_body" | json_extract status)
    case $st in
        TERMINATED|STOPPED)
            reconcile_stopped "$vm_key" "$gce_body"
            stop_note="already-stopped $vm_key"
            return 0
            ;;
        RUNNING|STAGING|PROVISIONING|STOPPING)
            ensure_open_start "$vm_key" "$gce_body"
            ;;
    esac
    if ! gce_request POST "$(inst_url "$z" "$inst")/stop"; then
        stop_err=$(gce_error_reason "$gce_http_code" "$gce_body")
        return 1
    fi
    if [ -n "$(ledger_open_start "$vm_key")" ]; then
        ledger_append "$now" stop "$vm_key"
    fi
    stop_note="stopped $vm_key"
    return 0
}

acquire_lock

since_epoch=0
[ -z "$since" ] || since_epoch=$(parse_rfc3339 "$since")
case $cmd in
    budget)
        stats=$(month_stats)
        used_s=${stats%% *}
        ym=${stats#* }
        format_budget_line "$used_s" "$ym"
        ;;
    status)
        fetch_token
        if ! gce_request GET "$(inst_url "$zone" "$instance")"; then
            die "$(gce_error_reason "$gce_http_code" "$gce_body")"
        fi
        st=$(printf '%s' "$gce_body" | json_extract status)
        case $st in
            TERMINATED|STOPPED) reconcile_stopped "$primary_key" "$gce_body" ;;
            RUNNING|STAGING|PROVISIONING|STOPPING) ensure_open_start "$primary_key" "$gce_body" ;;
        esac
        printf 'primary=%s status=%s\n' "$primary_key" "${st:-UNKNOWN}"
        if [ -n "$fb_instance" ]; then
            if gce_request GET "$(inst_url "$fb_zone" "$fb_instance")"; then
                fb_st=$(printf '%s' "$gce_body" | json_extract status)
                case $fb_st in
                    TERMINATED|STOPPED) reconcile_stopped "$fb_key" "$gce_body" ;;
                    RUNNING|STAGING|PROVISIONING|STOPPING) ensure_open_start "$fb_key" "$gce_body" ;;
                esac
                printf 'fallback=%s status=%s\n' "$fb_key" "${fb_st:-UNKNOWN}"
            fi
        fi
        stats=$(month_stats)
        format_budget_line "${stats%% *}" "${stats#* }"
        ;;
    enforce)
        fetch_token
        if ! gce_request GET "$(inst_url "$zone" "$instance")"; then
            die "$(gce_error_reason "$gce_http_code" "$gce_body")"
        fi
        st=$(printf '%s' "$gce_body" | json_extract status)
        case $st in
            TERMINATED|STOPPED) reconcile_stopped "$primary_key" "$gce_body" ;;
            RUNNING|STAGING|PROVISIONING|STOPPING) ensure_open_start "$primary_key" "$gce_body" ;;
        esac
        fb_st=
        if [ -n "$fb_instance" ]; then
            if gce_request GET "$(inst_url "$fb_zone" "$fb_instance")"; then
                fb_st=$(printf '%s' "$gce_body" | json_extract status)
                case $fb_st in
                    TERMINATED|STOPPED) reconcile_stopped "$fb_key" "$gce_body" ;;
                    RUNNING|STAGING|PROVISIONING|STOPPING) ensure_open_start "$fb_key" "$gce_body" ;;
                esac
            fi
        fi
        stats=$(month_stats)
        used_s=${stats%% *}
        ym=${stats#* }
        budget_s=$((budget_hours * 3600))
        if [ "$used_s" -ge "$budget_s" ]; then
            stop_err=
            stop_note=
            case $st in
                TERMINATED|STOPPED) ;;
                *) try_stop_vm "$zone" "$instance" || true ;;
            esac
            if [ -n "$fb_instance" ]; then
                case $fb_st in
                    TERMINATED|STOPPED|'') ;;
                    *) try_stop_vm "$fb_zone" "$fb_instance" || true ;;
                esac
            fi
            msg=$(awk -v u="$used_s" -v bh="$budget_hours" 'BEGIN { printf "budget-exhausted (used=%.2fh/%dh)", u / 3600.0, bh }')
            die "$msg"
        fi
        printf 'ok '
        format_budget_line "$used_s" "$ym"
        ;;
    start)
        fetch_token
        # If a fallback VM has an open start, reconcile it (or reuse it if still running so we never boot two VMs at once)
        if [ -n "$fb_instance" ] && [ -n "$(ledger_open_start "$fb_key")" ]; then
            if gce_request GET "$(inst_url "$fb_zone" "$fb_instance")"; then
                fb_st=$(printf '%s' "$gce_body" | json_extract status)
                case $fb_st in
                    TERMINATED|STOPPED) reconcile_stopped "$fb_key" "$gce_body" ;;
                    RUNNING|STAGING|PROVISIONING)
                        ensure_open_start "$fb_key" "$gce_body"
                        stats=$(month_stats)
                        used_s=${stats%% *}
                        budget_s=$((budget_hours * 3600))
                        if [ "$used_s" -ge "$budget_s" ]; then
                            stop_err=
                            stop_note=
                            try_stop_vm "$fb_zone" "$fb_instance" || true
                            msg=$(awk -v u="$used_s" -v bh="$budget_hours" 'BEGIN { printf "budget-exhausted (used=%.2fh/%dh)", u / 3600.0, bh }')
                            die "$msg"
                        fi
                        printf 'already-running %s (%s)\n' "$fb_key" "$fb_st"
                        exit 0
                        ;;
                esac
            fi
        fi
        start_err=
        start_note=
        rc=0
        try_start_vm "$zone" "$instance" || rc=$?
        if [ "$rc" -eq 0 ]; then
            write_failures 0
            printf '%s\n' "$start_note"
            exit 0
        fi
        if [ "$rc" -eq 3 ]; then
            # Budget cap applies across primary and fallback alike
            die "$start_err"
        fi
        if [ "$rc" -eq 2 ]; then
            # Transient STOPPING state
            die "$start_err"
        fi
        fails=$(($(read_failures) + 1))
        write_failures "$fails"
        primary_err=$start_err
        if [ -n "$fb_instance" ] && [ "$fails" -ge "$fallback_after" ]; then
            fb_rc=0
            try_start_vm "$fb_zone" "$fb_instance" || fb_rc=$?
            if [ "$fb_rc" -eq 0 ]; then
                printf '%s (fallback)\n' "$start_note"
                exit 0
            fi
            die "primary=$primary_err fallback=$start_err"
        fi
        die "$primary_err"
        ;;
    stop)
        fetch_token
        stop_err=
        stop_note=
        failed=0
        err_msg=
        if try_stop_vm "$zone" "$instance"; then
            printf '%s\n' "$stop_note"
        else
            failed=1
            err_msg=$stop_err
        fi
        if [ -n "$fb_instance" ]; then
            if try_stop_vm "$fb_zone" "$fb_instance"; then
                printf '%s\n' "$stop_note"
            else
                failed=1
                err_msg=${err_msg:+"$err_msg "}$stop_err
            fi
        fi
        [ "$failed" -eq 0 ] || die "$err_msg"
        ;;
esac
