#!/usr/bin/env bash
# child_faults.sh: kill or freeze one supervised child at a time and check
# the supervisor's restart and the log's integrity (SoakTargets.md C4;
# DESIGN.md Evaluation plan, "Fault isolation and restart (Mechanism E)",
# and Test tooling, "Fault injector").
#
# One campaign = one TARGET (storage, hub, light, soil or notify), one MODE and
# COUNT injections, on a log that starts empty:
#   kill  kill -9 the target (a crash; the supervisor logs cause=external)
#   stop  kill -STOP the target (a hang; the supervisor must log
#         heartbeat_timeout, SIGKILL it and log cause=supervisor)
#
# Each injection:
#   1. wait a random INJECT_GAP_MIN_S..INJECT_GAP_MAX_S (65-90 s): longer
#      than GT_SUP_HEALTHY_RESET_MS (60 s), so every injection meets a
#      failure count of 0 and gets the 1 s backoff the targets assume;
#   2. note the PIDs of the supervisor and all five children;
#   3. inject, and note the wall-clock time in us (the clock every log
#      line's first field uses, so the two can be subtracted);
#   4. within WAIT_S, find (matched by pid): stop mode only, the
#      supervisor's heartbeat_timeout; then child_exit (cause=external for
#      kill, cause=supervisor for stop); child_start with a new pid; and
#      child_ready for that pid (its first heartbeat);
#   5. containment: every other PID is unchanged, and no other child_exit
#      was logged in the window;
#   6. peer reconnect, where it can be timed (from the new child_start):
#      hub target: light's ipc_reconnect; storage target: the hub's
#      storage_reconnected. Light and soil targets: the hub's
#      sensor_restart lines are counted at the end instead.
# One CSV row per injection goes to $WORK/injections.csv.
#
# At the end the system is stopped in order and the data is checked:
#   - log_verify --sent 0..B, with B the last hub_stop's last_seq: PASS and
#     lost=0 (every seq the hubs sent is stored or covered by a GAP). The
#     log started empty, so 0 is the first seq.
#   - the last hub_stop has dropped=0.
#   - per sensor, from log_dump: *_stop counter= must equal DATA + GAP
#     readings, for every sensor that was never the target (a killed
#     sensor's counter starts over by design: SoakTargets.md path 4, the
#     C6 decision). If any GAP covers all sensors (a storage recovery_gap
#     uses sensor "all"), the two sensors are checked as one total; in a
#     light or soil campaign such a GAP is itself a failure. A missing
#     *_stop counter= line or a failed log_dump fails by name.
#   - light or soil target, Pi mode: one hub sensor_restart per injection.
#
# Targets checked (DESIGN.md): 100% detected; only the target's PID
# changes; kill -> child_ready p99 < 2000 ms; stop -> heartbeat_timeout
# max <= 6000 ms and heartbeat_timeout -> child_ready max < 2000 ms;
# light's / the hub's reconnect max <= 2000 ms (measured from child_start,
# so an upper bound on DESIGN.md's "from the new socket").
#
# Known losses that are NOT failures here (SoakTargets.md "Paths that
# still lose readings without a GAP"): path 4, readings in a killed
# sensor's ring (no GAP, by design); path 2, records in a killed hub's
# queue while storage is also down (doesn't arise with one target at a
# time). Either would show as a counter or lost= mismatch, so a failure
# names the path to look at.
#
# Two ways to run:
#   Pi mode (default): against the green-thumb service. Needs sudo (asked
#     once, then kept alive) for systemctl and, if the user can't read the
#     journal, journalctl. Stops the service, moves a non-empty
#     /var/lib/plantpi aside to /var/lib/plantpi.before-<time> (never
#     deletes it), starts the service, runs, stops it again. Run it as the
#     service's user from ~/The-Green-Thumb after make supervisor log_verify
#     log_dump.
#   --local BUILD_DIR: starts its own build/supervisor_main on scratch
#     directories, stderr to a file. For WSL, where there is no I2C: the
#     sensors run offline and send nothing, so the sensor checks and the
#     --sent check are skipped (said in the output). It still checks every
#     restart, containment and log_verify.
#
# Storm mode (DESIGN.md Evaluation plan, "No restart storm"; Failure-mode
# table, Supervisor rows "Child fails to start" and "Restart storm"):
#   storm TARGET SECONDS  the TARGET child fails every start for SECONDS
#         (600 = DESIGN.md's 10 min), counted from its first start.
# It never touches the service's unit, build directory or log: it starts
# its own supervisor_main with a scratch bin directory in $WORK/bin, where
# every other child is a symlink to the real binary and TARGET is:
#   STORM_FAIL=exit (default)  a stub script that exits 1 at once
#   STORM_FAIL=missing         left out, so execv fails and the child exits 127
# Both count as a failed start (exit within 1 s, or code 127), so the
# supervisor's backoff (gt_sup_backoff_ms, supervisor.h) should give:
#   failure k = 1..9  wait min(1 s x 2^(k-1), 30 s): restarts at about
#                     1, 3, 7, 15, 31, 61, 91, 121, 151 s;
#   failure 10        child_degraded failures=10, then one try per 5 min
#                     (451 s), so 10 restarts in 10 min.
# Checked, with one CSV row per TARGET start ($WORK/restarts.csv):
#   - restarts (TARGET starts inside the window, minus the first) <=
#     STORM_RESTART_MAX (25, DESIGN.md);
#   - every start has a child_exit (code 1, or 127 when missing) and a
#     child_start_failed; its restart_in_ms equals the policy's wait; the
#     next child_start came that long after the exit (-50 ms ..
#     +BACKOFF_TOL_MS, default 1000), and no restart due before the stop
#     is missing;
#   - exactly one child_degraded failures=10, at the 10th failure (none if
#     the window ends first: it needs about 152 s);
#   - unrelated processes stay up: the supervisor's and the other four
#     children's PIDs don't change, and none of them logs child_exit,
#     heartbeat_timeout or heartbeat_stalled before the stop;
#   - light or soil TARGET: the data checks above for the other sensor
#     (counter = DATA + GAP; log_verify --sent in Pi mode) and the
#     log_verify --cadence line for the jitter target. A hub or storage
#     TARGET breaks the data path by design, so those are skipped.
# Pi mode stops the green-thumb service for the run (the children need
# its I2C sensors and the run's sockets) and starts it again at the end
# if it was running. /var/lib/plantpi is not touched. Don't run it during
# a soak. --local works as above (offline sensors, data checks reduced).
#
# Disconnect mode (DESIGN.md Test tooling, the fault injector's "closes its
# socket (disconnect)"; Mechanism E rows "Process restarts must not require
# restarting peers" and "Failures are visible"; Failure-mode table rows
# Sensor -> hub and Hub -> storage):
#   disconnect light|soil|hub COUNT [--hold SECONDS]
#     light / soil  cut that sensor's connection to hub.sock (sensor -> hub)
#     hub           cut the hub's connection to storage.sock (hub -> storage)
#     --hold S      after the cut, refuse the client's reconnects for S s (a
#                   held outage); 0 (default) = a plain drop
# No process is killed. The cut is made inside the client by an LD_PRELOAD
# shim (tools/fault_shim/sock_fault_shim.c, built by make fault_shim): the
# script writes "ID HOLD_MS" to $WORK/sockfault/<program>, and at the
# client's next send / recv on that socket the shim shuts the connection
# down (the client sees EPIPE or end-of-file, the peer sees end-of-file)
# and logs "injected id=N ... t_us=" to $WORK/shim.log. Every timing below
# starts at that t_us, not at the write: soil only sends once a minute, so
# its cut can land up to 60 s after the write.
# Like storm mode it starts its own supervisor_main (with LD_PRELOAD set;
# the shim only acts in the target), on scratch directories. Pi mode stops
# the green-thumb service for the run and starts it again at the end if it
# was running; /var/lib/plantpi is not touched.
# Each injection (65-90 s apart, as above):
#   1. injected: the shim's injected line for this ID;
#   2. detected on both ends: the client's ipc_disconnect (sensor) or
#      storage_unreachable (hub), and the peer's sensor_disconnected (hub)
#      or hub_disconnected (storage);
#   3. reconnected: ipc_reconnect, or storage_reconnected then seq_resume,
#      timed from the end of the hold; target <= 2000 ms (DESIGN.md "Peer
#      reconnect", the client backoff cap); none during the hold;
#   4. contained: all five PIDs unchanged; no supervisor child_exit or
#      heartbeat fault (heartbeats use sup.sock, which the cut never
#      touches); no hub sensor_restart, sensor_seq_gap or ipc_duplicate (a
#      reconnect carries on counting); no sample_overrun; the other link
#      undisturbed (a sensor cut: no storage_unreachable, the other sensor
#      keeps its connection and no hub sensor_timeout for it; a hub cut: no
#      sensor disconnect and no hub sensor_timeout at all).
# One CSV row per injection goes to $WORK/disconnects.csv. At the end the
# same checks are made over the whole run, then the data checks above,
# with BOTH sensors' counters checked (nothing restarted, so nothing is
# lost by design) and any GAP for sensor "all" a failure, plus the missing
# data accounting:
#   - the target sensor's GAP readings = its *_stop refused= (every reading
#     its full ring refused during the hold is covered by one GAP);
#   - the ring (64 readings: 64 s of light, 64 min of soil) must overflow
#     when the hold is more than 5 s longer than it, and must not when it
#     is more than 5 s shorter (e.g. light --hold 90 overflows, --hold 30
#     doesn't); the other sensor refuses nothing;
#   - hub target: the hub refused nothing (hub_stop refused=0) and the log
#     holds no GAP (its 1024-record queue outlasts any short hold).
# --local runs only the hub target: offline sensors send nothing, so they
# would never reach the shim's send.
#
# On a pass the CSV is copied to ./child_faults-MODE-TARGET-<time>.csv and
# the work directory removed; KEEP=1 keeps it even when every check passes.
# Linux only. Needs bash 4.4 or later and GNU date (date +%s%6N).
#
# Usage: tools/child_faults.sh kill|stop storage|hub|light|soil|notify COUNT [--local BUILD_DIR]
#        tools/child_faults.sh storm storage|hub|light|soil|notify SECONDS [--local BUILD_DIR]
#        tools/child_faults.sh disconnect light|soil|hub COUNT [--hold SECONDS] [--local BUILD_DIR]
#   e.g. tools/child_faults.sh kill hub 10
#        tools/child_faults.sh stop storage 3 --local build
#        tools/child_faults.sh storm soil 600
#        STORM_FAIL=missing tools/child_faults.sh storm hub 600 --local build
#        tools/child_faults.sh disconnect light 5
#        tools/child_faults.sh disconnect light 3 --hold 90
#        tools/child_faults.sh disconnect hub 2 --hold 10 --local build
# Build first: make supervisor log_verify log_dump (disconnect: also make fault_shim).
set -u

INJECT_GAP_MIN_S="${INJECT_GAP_MIN_S:-65}"   # wait before each injection, at least
INJECT_GAP_MAX_S="${INJECT_GAP_MAX_S:-90}"   # ... and at most
WAIT_S=15                # per injection: time allowed for exit, start and ready
RECONNECT_WAIT_S=10      # then for the peer's reconnect line
SETTLE_S=70              # after the last injection: one more soil reading lands
SERVICE=green-thumb
PI_LOG_DIR=/var/lib/plantpi
RESTART_P99_MAX_MS=2000
DETECT_MAX_MS=6000
READY_AFTER_DETECT_MAX_MS=2000
RECONNECT_MAX_MS=2000
KEEP="${KEEP:-0}"
# Storm mode (see the header).
STORM_FAIL="${STORM_FAIL:-exit}"                 # exit: stub exits 1; missing: exec fails (127)
STORM_RESTART_MAX="${STORM_RESTART_MAX:-25}"     # DESIGN.md: <= 25 restarts in 10 min
BACKOFF_TOL_MS="${BACKOFF_TOL_MS:-1000}"         # a restart may come this much late
BACKOFF_EARLY_MS=50      # ... or this much early (log stamps vs. the supervisor's clock)
# gt_sup_backoff_ms's constants (include/supervisor/supervisor.h): keep in step.
SUP_BACKOFF_MIN_MS=1000
SUP_BACKOFF_MAX_MS=30000
SUP_DEGRADED_AFTER=10
SUP_DEGRADED_RETRY_MS=300000
# Disconnect mode (see the header).
SOIL_INJECT_WAIT_S=75    # soil sends once a minute, so its cut can take that long
RING_SLOTS=64            # GT_IPC_RING_SLOTS (include/common/ipc.h): keep in step
RING_MARGIN_S=5          # holds this close to the ring's length aren't judged

usage() {
    echo "usage: $0 kill|stop storage|hub|light|soil|notify COUNT [--local BUILD_DIR]" >&2
    echo "       $0 storm storage|hub|light|soil|notify SECONDS [--local BUILD_DIR]" >&2
    echo "       $0 disconnect light|soil|hub COUNT [--hold SECONDS] [--local BUILD_DIR]" >&2
    echo "  KEEP=1 keeps the work directory even when every check passes" >&2
    echo "  storm: STORM_FAIL=exit|missing, STORM_RESTART_MAX (25), BACKOFF_TOL_MS (1000)" >&2
    echo "  disconnect --local: hub target only (offline sensors send nothing)" >&2
    exit 2
}

MODE="${1:-}"
TARGET="${2:-}"
COUNT="${3:-}"           # storm mode: the window in seconds
LOCAL=0
BUILD=build
HOLD_S=0                 # disconnect mode: --hold
[[ "$MODE" =~ ^(kill|stop|storm|disconnect)$ ]] || usage
if [[ "$MODE" == "disconnect" ]]; then
    [[ "$TARGET" =~ ^(hub|light|soil)$ ]] || usage
else
    [[ "$TARGET" =~ ^(storage|hub|light|soil|notify)$ ]] || usage
fi
[[ "$COUNT" =~ ^[1-9][0-9]*$ ]] || usage
[[ "$STORM_FAIL" =~ ^(exit|missing)$ ]] || usage
[[ "$STORM_RESTART_MAX" =~ ^[0-9]+$ && "$BACKOFF_TOL_MS" =~ ^[0-9]+$ ]] || usage
set -- "${@:4}"
# Invariant: the options before $1 have been read.
while (( $# > 0 )); do
    case "$1" in
        --local)
            LOCAL=1
            if [[ -n "${2:-}" && "$2" != --* ]]; then
                BUILD="$2"
                shift
            fi
            ;;
        --hold)
            [[ "$MODE" == "disconnect" && "${2:-}" =~ ^[0-9]+$ ]] || usage
            HOLD_S="$2"
            shift
            ;;
        *) usage ;;
    esac
    shift
done
if [[ "$MODE" == "disconnect" && "$LOCAL" -eq 1 && "$TARGET" != "hub" ]]; then
    echo "$0: disconnect $TARGET needs the real sensors (Pi mode): offline sensors" >&2
    echo "  send nothing, so the shim never sees a send to cut. --local: hub only." >&2
    exit 2
fi
# OWN_SUP=1: this script starts supervisor_main itself, with stderr to a
# file (--local, and storm and disconnect mode on the Pi too); 0: the
# systemd service. LOCAL still means "no I2C": the sensors are offline.
OWN_SUP="$LOCAL"
[[ "$MODE" == "storm" || "$MODE" == "disconnect" ]] && OWN_SUP=1

# The program name of each child (supervisor_options.c), for pgrep -x.
# notify is plant_notify (supervisor_main -N): the service passes -N, and so
# does every supervisor this script starts itself (NOTIFY_DIR below).
declare -A PROGRAM=([storage]=storage_main [hub]=hub_main [light]=light_sensor [soil]=soil_sensor
                    [notify]=plant_notify)
CHILDREN=(storage hub light soil notify)

for tool in supervisor_main storage_main hub_main light_sensor soil_sensor plant_notify log_verify log_dump; do
    if [[ ! -x "$BUILD/$tool" ]]; then
        echo "$0: $BUILD/$tool not found; run: make supervisor log_verify log_dump" >&2
        exit 2
    fi
done
if [[ "$MODE" == "disconnect" && ! -f "$BUILD/sock_fault_shim.so" ]]; then
    echo "$0: $BUILD/sock_fault_shim.so not found; run: make fault_shim" >&2
    exit 2
fi

WORK="$(mktemp -d /tmp/gt-child-faults-XXXXXX)"
CSV="$WORK/injections.csv"
failures=0
injection="setup"        # named in fail() messages
sup_pid=""
sudo_keeper_pid=""
service_was_active=0     # storm mode, Pi: start the service again at the end
JOURNAL=(journalctl)     # becomes (sudo journalctl) if the user can't read it
if [[ "$OWN_SUP" -eq 1 ]]; then
    LOG_DIR="$WORK/log"
    NOTIFY_DIR="$WORK/notify"   # plant_notify's state (-N); no SMS settings: it only logs
    RUN_DIR="$WORK/run"
    SUP_LOG="$WORK/supervisor.log"
else
    LOG_DIR="$PI_LOG_DIR"
fi

# Print a failed check and count it.
fail() {
    echo "  FAIL $injection: $*"
    failures=$((failures + 1))
}

# On any exit: stop a supervisor this script started (its children get
# SIGTERM from PR_SET_PDEATHSIG) and wait for it, start the service again
# if storm or disconnect mode stopped it, then stop the sudo keep-alive. A kill/stop
# run's service is left as it is, so an aborted run can be looked at.
# shellcheck disable=SC2329  # called through trap cleanup EXIT below
cleanup() {
    if [[ -n "$sup_pid" && "$OWN_SUP" -eq 1 ]]; then
        kill -TERM "$sup_pid" 2>/dev/null
        wait "$sup_pid" 2>/dev/null
    fi
    if (( service_was_active )); then
        echo "child_faults: starting $SERVICE again"
        sudo systemctl start "$SERVICE"
    fi
    [[ -n "$sudo_keeper_pid" ]] && kill "$sudo_keeper_pid" 2>/dev/null
}
trap cleanup EXIT

now_us() {
    date +%s%6N
}

# Every gt_log line written since $1 (us), oldest first. Pi mode reads the
# journal (-o cat: the line as the process wrote it); local mode reads the
# supervisor's stderr file, which every child shares. Lines that don't
# start with a timestamp (e.g. usage text) are left out.
log_since() {
    local since_us="$1"
    if [[ "$OWN_SUP" -eq 1 ]]; then
        cat "$SUP_LOG" 2>/dev/null
    else
        "${JOURNAL[@]}" -u "$SERVICE" --no-pager -o cat --since "@$((since_us / 1000000))" 2>/dev/null
    fi | awk -v since="$since_us" '$1 ~ /^[0-9]+$/ && $1 >= since'
}

# Wait up to $3 s for the first line since $1 (us) that matches the
# extended regex $2; print it and return 0, or return 1 on timeout.
wait_line() {
    local since_us="$1" pattern="$2" deadline=$((SECONDS + $3)) line
    # Invariant: no line since since_us matched when last checked.
    while (( SECONDS <= deadline )); do
        line="$(log_since "$since_us" | grep -E -m 1 -- "$pattern")"
        if [[ -n "$line" ]]; then
            echo "$line"
            return 0
        fi
        sleep 0.2
    done
    return 1
}

# The value of key $1 in log line $2 (e.g. pid in "... child=hub pid=1001").
field() {
    echo "$2" | grep -oE "(^| )$1=[^ ]*" | head -n 1 | cut -d= -f2
}

# The supervisor's PID: the service's MainPID, or the local one.
supervisor_pid() {
    if [[ "$OWN_SUP" -eq 1 ]]; then
        echo "$sup_pid"
    else
        systemctl show -p MainPID --value "$SERVICE"
    fi
}

# "sup=P storage=P hub=P light=P soil=P": the supervisor and its children
# (only its own children, so a second copy elsewhere can't confuse it).
pid_snapshot() {
    local parent child snapshot
    parent="$(supervisor_pid)"
    snapshot="sup=$parent"
    for child in "${CHILDREN[@]}"; do
        snapshot+=" $child=$(pgrep -P "$parent" -x "${PROGRAM[$child]}" | head -n 1)"
    done
    echo "$snapshot"
}

# Start the system on an empty log and wait until every child has sent
# its first heartbeat (four child_ready lines). Sets campaign_start_us
# (after a Pi run's old service has stopped, so none of its lines count).
start_system() {
    campaign_start_us="$(now_us)"
    if [[ "$LOCAL" -eq 1 ]]; then
        mkdir -p "$LOG_DIR" "$NOTIFY_DIR"
        "$BUILD/supervisor_main" -N "$NOTIFY_DIR" "$BUILD" "$LOG_DIR" "$RUN_DIR" 2>"$SUP_LOG" &
        sup_pid=$!
    else
        if ! "${JOURNAL[@]}" -u "$SERVICE" --no-pager -o cat -n 1 2>/dev/null | grep -q .; then
            JOURNAL=(sudo journalctl)
        fi
        sudo systemctl stop "$SERVICE"
        campaign_start_us="$(now_us)"
        if [[ -n "$(ls -A "$PI_LOG_DIR" 2>/dev/null)" ]]; then
            local aside
            aside="$PI_LOG_DIR.before-$(date +%Y%m%d-%H%M%S)"
            echo "moving the old log aside: $aside"
            sudo mv "$PI_LOG_DIR" "$aside"
        fi
        sudo systemctl start "$SERVICE"
    fi
    local ready_count=0
    # Invariant: ready_count child_ready lines seen so far, from this start.
    for _ in $(seq 1 100); do
        ready_count="$(log_since "$campaign_start_us" | grep -c " supervisor child_ready ")"
        (( ready_count >= ${#CHILDREN[@]} )) && return 0
        sleep 0.2
    done
    fail "only $ready_count of ${#CHILDREN[@]} children sent a first heartbeat"
    return 1
}

# Stop the system in order (notify, soil, light, hub, storage) and wait for it.
stop_system() {
    if [[ "$OWN_SUP" -eq 1 ]]; then
        kill -TERM "$sup_pid" 2>/dev/null
        wait "$sup_pid" 2>/dev/null
        sup_pid=""
    else
        sudo systemctl stop "$SERVICE"
    fi
}

# Print "p50=X p99=Y max=Z n=N" (nearest rank) for the whole numbers given
# as arguments, or "n=0" for none.
percentiles() {
    local sorted
    mapfile -t sorted < <(printf '%s\n' "$@" | grep -E '^[0-9]+$' | sort -n)
    local total=${#sorted[@]}
    if (( total == 0 )); then
        echo "n=0"
        return
    fi
    local p50_rank=$(( (total * 50 + 99) / 100 )) p99_rank=$(( (total * 99 + 99) / 100 ))
    echo "p50=${sorted[p50_rank - 1]} p99=${sorted[p99_rank - 1]} max=${sorted[total - 1]} n=$total"
}

# One value (p99 or max) out of a percentiles line.
pick() {
    echo "$2" | grep -oE "$1=[0-9]+" | cut -d= -f2
}

# One injection (steps 2-6 of the header). Appends a CSV row and the
# timings to the arrays the summary reads.
inject_once() {
    local before after old_pid inject_us exit_line detect_line="" start_line ready_line
    local exit_ms="" detect_ms="" ready_ms="" fork_to_ready_ms="" reconnect_ms="" contained=1 reconnected=""
    before="$(pid_snapshot)"
    old_pid="$(field "$TARGET" "$before")"
    if [[ -z "$old_pid" ]]; then
        fail "$TARGET is not running before the injection ($before)"
        return
    fi

    inject_us="$(now_us)"
    if [[ "$MODE" == "kill" ]]; then
        kill -KILL "$old_pid"
    else
        kill -STOP "$old_pid"
        if ! detect_line="$(wait_line "$inject_us" \
                " supervisor heartbeat_timeout child=$TARGET pid=$old_pid( |$)" "$WAIT_S")"; then
            fail "no heartbeat_timeout for $TARGET pid $old_pid within $WAIT_S s"
            kill -KILL "$old_pid" 2>/dev/null   # don't leave it frozen
            return
        fi
        detect_ms=$(( (${detect_line%% *} - inject_us) / 1000 ))
    fi

    local cause=external
    [[ "$MODE" == "stop" ]] && cause=supervisor
    if ! exit_line="$(wait_line "$inject_us" \
            " supervisor child_exit child=$TARGET pid=$old_pid .*cause=$cause" "$WAIT_S")"; then
        fail "no child_exit cause=$cause for $TARGET pid $old_pid within $WAIT_S s"
        return
    fi
    exit_ms=$(( (${exit_line%% *} - inject_us) / 1000 ))

    if ! start_line="$(wait_line "${exit_line%% *}" \
            " supervisor child_start child=$TARGET pid=" "$WAIT_S")"; then
        fail "$TARGET was not restarted within $WAIT_S s"
        return
    fi
    local new_pid
    new_pid="$(field pid "$start_line")"
    if ! ready_line="$(wait_line "${start_line%% *}" \
            " supervisor child_ready child=$TARGET pid=$new_pid( |$)" "$WAIT_S")"; then
        fail "new $TARGET pid $new_pid sent no first heartbeat within $WAIT_S s"
        return
    fi
    if [[ "$MODE" == "kill" ]]; then
        ready_ms=$(( (${ready_line%% *} - inject_us) / 1000 ))
    else
        ready_ms=$(( (${ready_line%% *} - ${detect_line%% *}) / 1000 ))
    fi
    # The child's own share of ready_ms: its fork to its first heartbeat, as
    # the supervisor measured it. The rest is detection plus backoff.
    fork_to_ready_ms="$(field since_start_ms "$ready_line")"

    # Containment: only the target's PID changed, no other child exited.
    after="$(pid_snapshot)"
    local child
    for child in sup "${CHILDREN[@]}"; do
        [[ "$child" == "$TARGET" ]] && continue
        if [[ "$(field "$child" "$before")" != "$(field "$child" "$after")" ]]; then
            fail "containment: $child changed ($before -> $after)"
            contained=0
        fi
    done
    if log_since "$inject_us" | grep -E " supervisor child_exit " | grep -vq "child=$TARGET "; then
        fail "containment: another child exited: $(log_since "$inject_us" \
            | grep " supervisor child_exit " | grep -v "child=$TARGET " | head -n 1)"
        contained=0
    fi

    # Peer reconnect, timed from the new child_start.
    local reconnect_pattern=""
    case "$TARGET" in
        hub)     reconnect_pattern=" light ipc_reconnect" ;;
        storage) reconnect_pattern=" hub storage_reconnected" ;;
    esac
    if [[ -n "$reconnect_pattern" && "$LOCAL" -eq 1 && "$TARGET" == "hub" ]]; then
        reconnect_pattern=""   # offline light sends nothing, so never reconnects
    fi
    if [[ -n "$reconnect_pattern" ]]; then
        local reconnect_line
        if reconnect_line="$(wait_line "${start_line%% *}" "$reconnect_pattern" "$RECONNECT_WAIT_S")"; then
            reconnect_ms=$(( (${reconnect_line%% *} - ${start_line%% *}) / 1000 ))
            reconnected=1
        else
            fail "no '${reconnect_pattern# }' within $RECONNECT_WAIT_S s of the new $TARGET"
            reconnected=0
        fi
    fi

    echo "$injection,$TARGET,$MODE,$inject_us,$old_pid,$new_pid,$exit_ms,$detect_ms,$ready_ms,$fork_to_ready_ms,$reconnect_ms,$contained,$reconnected" >>"$CSV"
    exit_times+=("$exit_ms")
    detect_times+=("$detect_ms")
    ready_times+=("$ready_ms")
    fork_to_ready_times+=("$fork_to_ready_ms")
    reconnect_times+=("$reconnect_ms")
    echo "  $injection: pid $old_pid -> $new_pid exit=${exit_ms}ms${detect_ms:+ detect=${detect_ms}ms} ready=${ready_ms}ms (fork->ready ${fork_to_ready_ms}ms)${reconnect_ms:+ reconnect=${reconnect_ms}ms}"
}

# The data checks after the system has stopped (the header's list).
# $1: the campaign's start time in us.
check_data() {
    injection="data"
    local campaign_log="$WORK/campaign.log"
    log_since "$1" >"$campaign_log"

    local hub_stop last_seq dropped
    hub_stop="$(grep " hub hub_stop " "$campaign_log" | tail -n 1)"
    last_seq="$(field last_seq "$hub_stop")"
    dropped="$(field dropped "$hub_stop")"
    [[ -n "$hub_stop" ]] || fail "no hub_stop line (see $campaign_log)"
    [[ -z "$hub_stop" || "$dropped" == "0" ]] || fail "the last hub dropped $dropped queued records"

    local verify_out verify_status
    if [[ "$last_seq" =~ ^[0-9]+$ ]]; then
        verify_out="$("$BUILD/log_verify" --sent "0..$last_seq" "$LOG_DIR")"
        verify_status=$?
    else
        [[ "$LOCAL" -eq 1 ]] || fail "the hub sent nothing (hub_stop: $hub_stop)"
        echo "  (no data sent: offline sensors in --local mode, so no --sent check)"
        verify_out="$("$BUILD/log_verify" "$LOG_DIR")"
        verify_status=$?
    fi
    echo "$verify_out" | sed 's/^/  /'
    [[ "$verify_status" -eq 0 ]] || fail "log_verify did not PASS"
    if [[ "$last_seq" =~ ^[0-9]+$ ]] && ! echo "$verify_out" | grep -q " lost=0 "; then
        fail "log_verify reports lost readings"
    fi

    if [[ "$LOCAL" -eq 1 ]]; then
        echo "  (sensor counter checks skipped: offline sensors in --local mode)"
        return
    fi

    # Per sensor: DATA records and GAP readings from log_dump's CSV
    # (segment,seq,type,sensor,timestamp_us,value). The dump goes to a file
    # first so a log_dump failure is seen, not tallied as an empty log.
    local dump="$WORK/log_dump.csv" tally
    if ! "$BUILD/log_dump" "$LOG_DIR" >"$dump" 2>"$WORK/log_dump.err"; then
        fail "log_dump failed, so no sensor counter checks (see $WORK/log_dump.err)"
        return
    fi
    tally="$(awk -F, '
        NR > 1 && $3 == "DATA" { data[$4]++ }
        NR > 1 && $3 == "GAP"  { gap[$4] += $6 }
        END { printf "light=%d soil=%d all=%d\n", data["light"] + gap["light"],
                     data["soil"] + gap["soil"], gap["all"] }' "$dump")"
    local light_counter soil_counter
    light_counter="$(field counter "$(grep " light light_stop " "$campaign_log" | tail -n 1)")"
    soil_counter="$(field counter "$(grep " soil_sensor soil_stop " "$campaign_log" | tail -n 1)")"
    echo "  stored (DATA + GAP readings): $tally; counters: light=${light_counter:-none} soil=${soil_counter:-none}"

    # A missing stop line leaves its counter empty, which bash would compare
    # as "" or count as 0; name it instead, and skip comparisons that need it.
    # In storm mode the target is a stub that never writes one.
    local light_counter_ok=1 soil_counter_ok=1
    if [[ ! "$light_counter" =~ ^[0-9]+$ ]]; then
        [[ "$MODE" == "storm" && "$TARGET" == "light" ]] \
            || fail "no 'light light_stop counter=' line in the campaign log ($campaign_log)"
        light_counter_ok=0
    fi
    if [[ ! "$soil_counter" =~ ^[0-9]+$ ]]; then
        [[ "$MODE" == "storm" && "$TARGET" == "soil" ]] \
            || fail "no 'soil_sensor soil_stop counter=' line in the campaign log ($campaign_log)"
        soil_counter_ok=0
    fi

    local stored_light stored_soil stored_all
    stored_light="$(field light "$tally")"
    stored_soil="$(field soil "$tally")"
    stored_all="$(field all "$tally")"
    # Disconnect mode restarts nothing, so both sensors are checked (below).
    if [[ ( "$TARGET" == "light" || "$TARGET" == "soil" ) && "$MODE" != "disconnect" ]]; then
        local other=soil other_counter="$soil_counter" other_stored="$stored_soil"
        local other_counter_ok="$soil_counter_ok"
        [[ "$TARGET" == "soil" ]] && { other=light; other_counter="$light_counter";
                                       other_stored="$stored_light"; other_counter_ok="$light_counter_ok"; }
        if (( stored_all > 0 )); then
            # Only a storage restart writes a GAP for sensor "all", and storage
            # is never the target here: a containment problem, not a skip.
            fail "unexpected storage recovery GAP (sensor all, $stored_all readings) during a $TARGET campaign"
        elif (( other_counter_ok )) && [[ "$other_counter" != "$other_stored" ]]; then
            fail "$other: counter=$other_counter but stored $other_stored (DATA + GAP)"
        fi
        if [[ "$MODE" != "storm" ]]; then   # a storm stub never connects to the hub
            local restarts
            restarts="$(grep -c " hub sensor_restart" "$campaign_log")"
            (( restarts == COUNT )) || fail "$restarts hub sensor_restart lines for $COUNT injections"
        fi
        "$BUILD/log_verify" --cadence "$LOG_DIR" | grep "^cadence" | sed 's/^/  /'
    elif (( ! light_counter_ok || ! soil_counter_ok )); then
        echo "  (counter vs. stored comparison skipped: a stop line is missing, see above)"
    elif [[ "$MODE" == "disconnect" ]] && (( stored_all > 0 )); then
        # Only a storage restart writes a GAP for sensor "all"; nothing restarts here.
        fail "unexpected storage recovery GAP (sensor all, $stored_all readings) during a disconnect campaign"
    elif (( stored_all > 0 )); then
        local counter_total=$(( light_counter + soil_counter ))
        local stored_total=$(( stored_light + stored_soil + stored_all ))
        (( counter_total == stored_total )) \
            || fail "counters total $counter_total but stored $stored_total (DATA + GAP, all sensors)"
    else
        [[ "$light_counter" == "$stored_light" ]] \
            || fail "light: counter=$light_counter but stored $stored_light (DATA + GAP)"
        [[ "$soil_counter" == "$stored_soil" ]] \
            || fail "soil: counter=$soil_counter but stored $stored_soil (DATA + GAP)"
    fi
}

# The summary against DESIGN.md's targets, then exit.
finish() {
    injection="summary"
    local exit_stats detect_stats ready_stats fork_to_ready_stats reconnect_stats
    exit_stats="$(percentiles "${exit_times[@]}")"
    detect_stats="$(percentiles "${detect_times[@]}")"
    ready_stats="$(percentiles "${ready_times[@]}")"
    fork_to_ready_stats="$(percentiles "${fork_to_ready_times[@]}")"
    reconnect_stats="$(percentiles "${reconnect_times[@]}")"
    local detected="${#ready_times[@]}"
    echo "detected and restarted: $detected/$COUNT"
    echo "inject -> child_exit ms:     $exit_stats"
    if [[ "$MODE" == "kill" ]]; then
        echo "kill -> child_ready ms:      $ready_stats (target p99 < $RESTART_P99_MAX_MS)"
        [[ "$ready_stats" == "n=0" ]] || (( $(pick p99 "$ready_stats") < RESTART_P99_MAX_MS )) \
            || fail "restart p99 $(pick p99 "$ready_stats") ms >= $RESTART_P99_MAX_MS"
    else
        echo "stop -> heartbeat_timeout ms: $detect_stats (target max <= $DETECT_MAX_MS)"
        echo "timeout -> child_ready ms:   $ready_stats (target max < $READY_AFTER_DETECT_MAX_MS)"
        [[ "$detect_stats" == "n=0" ]] || (( $(pick max "$detect_stats") <= DETECT_MAX_MS )) \
            || fail "detection max $(pick max "$detect_stats") ms > $DETECT_MAX_MS"
        [[ "$ready_stats" == "n=0" ]] || (( $(pick max "$ready_stats") < READY_AFTER_DETECT_MAX_MS )) \
            || fail "healthy-again max $(pick max "$ready_stats") ms >= $READY_AFTER_DETECT_MAX_MS"
    fi
    # No target of its own: it shows whether a slow restart was the child
    # starting up or the supervisor (detection + backoff) before the fork.
    echo "fork -> first heartbeat ms:  $fork_to_ready_stats (child startup, information only)"
    if [[ "$reconnect_stats" != "n=0" ]]; then
        echo "child_start -> peer reconnect ms: $reconnect_stats (target max <= $RECONNECT_MAX_MS)"
        (( $(pick max "$reconnect_stats") <= RECONNECT_MAX_MS )) \
            || fail "reconnect max $(pick max "$reconnect_stats") ms > $RECONNECT_MAX_MS"
    fi
    (( detected == COUNT )) || fail "only $detected of $COUNT injections detected and restarted"

    echo "child_faults: $MODE $TARGET x$COUNT, $failures failed checks (CSV: $CSV)"
    if [[ "$failures" -eq 0 && "$KEEP" != "1" ]]; then
        cp "$CSV" "./child_faults-$MODE-$TARGET-$(date +%Y%m%d-%H%M%S).csv"
        rm -rf "$WORK"
        exit 0
    fi
    echo "child_faults: kept $WORK"
    [[ "$failures" -eq 0 ]] && exit 0
    exit 1
}

# ---- storm mode (see the header) ----

# The wait gt_sup_backoff_ms (src/supervisor/supervisor_watch.c) gives
# before the next start of a child that has failed $1 times in a row.
backoff_ms() {
    local failures="$1" wait_ms="$SUP_BACKOFF_MIN_MS" doubled_for=1
    if (( failures == 0 )); then
        echo 0
        return
    fi
    if (( failures >= SUP_DEGRADED_AFTER )); then
        echo "$SUP_DEGRADED_RETRY_MS"
        return
    fi
    # Invariant: wait_ms is the minimum doubled (doubled_for - 1) times.
    while (( doubled_for < failures && wait_ms < SUP_BACKOFF_MAX_MS )); do
        wait_ms=$(( wait_ms * 2 ))
        doubled_for=$(( doubled_for + 1 ))
    done
    echo $(( wait_ms < SUP_BACKOFF_MAX_MS ? wait_ms : SUP_BACKOFF_MAX_MS ))
}

# How many restarts the policy gives in a window of $1 ms when every
# start fails at once (information for the summary).
policy_restarts() {
    local window_ms="$1" elapsed_ms=0 restarts=0 wait_ms
    # Invariant: `restarts` restarts fall within the first elapsed_ms.
    while :; do
        wait_ms="$(backoff_ms $(( restarts + 1 )))"
        (( elapsed_ms + wait_ms < window_ms )) || break
        elapsed_ms=$(( elapsed_ms + wait_ms ))
        restarts=$(( restarts + 1 ))
    done
    echo "$restarts"
}

# Build $WORK/bin: a symlink to the real binary for every child but the
# target; the target is a stub that exits 1 (STORM_FAIL=exit) or is left
# out (missing). The stub is run once here, so a noexec /tmp shows up as
# a setup failure instead of as exit code 126 in every row.
make_storm_bin() {
    local build_abs child program stub_status
    build_abs="$(cd "$BUILD" && pwd)"
    STORM_BIN="$WORK/bin"
    mkdir -p "$STORM_BIN"
    for child in "${CHILDREN[@]}"; do
        program="${PROGRAM[$child]}"
        if [[ "$child" != "$TARGET" ]]; then
            ln -s "$build_abs/$program" "$STORM_BIN/$program"
        elif [[ "$STORM_FAIL" == "exit" ]]; then
            printf '#!/bin/sh\n# child_faults.sh storm stub: every start fails at once.\nexit 1\n' \
                >"$STORM_BIN/$program"
            chmod +x "$STORM_BIN/$program"
            "$STORM_BIN/$program"
            stub_status=$?
            if (( stub_status != 1 )); then
                fail "the $program stub exited $stub_status, not 1 (is $WORK on a noexec mount?)"
                return 1
            fi
        fi
    done
}

# Stop the service (Pi mode), start our own supervisor on $WORK/bin, wait
# for the target's first start (the window starts there: storm_first_us)
# and for the other four children's first heartbeats. A target that never
# beats still lets the next child start after the supervisor's 5 s.
start_storm_system() {
    if [[ "$LOCAL" -eq 0 ]]; then
        if systemctl is-active --quiet "$SERVICE"; then
            service_was_active=1
        fi
        sudo systemctl stop "$SERVICE"
    fi
    make_storm_bin || return 1
    mkdir -p "$LOG_DIR" "$RUN_DIR" "$NOTIFY_DIR"
    campaign_start_us="$(now_us)"
    "$BUILD/supervisor_main" -N "$NOTIFY_DIR" "$STORM_BIN" "$LOG_DIR" "$RUN_DIR" 2>"$SUP_LOG" &
    sup_pid=$!

    local first_start
    if ! first_start="$(wait_line "$campaign_start_us" \
            " supervisor child_start child=$TARGET pid=" 30)"; then
        fail "the supervisor never started $TARGET (see $SUP_LOG)"
        return 1
    fi
    storm_first_us="${first_start%% *}"

    local ready_count=0 others=$(( ${#CHILDREN[@]} - 1 ))
    # Invariant: ready_count other children had sent a first heartbeat when last checked.
    for _ in $(seq 1 150); do
        ready_count="$(log_since "$campaign_start_us" | grep " supervisor child_ready " \
                       | grep -vc "child=$TARGET ")"
        (( ready_count >= others )) && return 0
        sleep 0.2
    done
    fail "only $ready_count of $others other children sent a first heartbeat"
    return 1
}

# Let the storm run until storm_first_us + COUNT s, printing progress once
# a minute, then note the PIDs and the stop time and stop the system.
run_storm() {
    window_end_us=$(( storm_first_us + COUNT * 1000000 ))
    storm_before="$(pid_snapshot)"
    echo "  before: $storm_before"
    local now remaining_s starts
    # Invariant: the window had not ended at the last now_us.
    while :; do
        now="$(now_us)"
        (( now < window_end_us )) || break
        remaining_s=$(( (window_end_us - now + 999999) / 1000000 ))
        sleep $(( remaining_s < 60 ? remaining_s : 60 ))
        starts="$(log_since "$storm_first_us" | grep -c " supervisor child_start child=$TARGET ")"
        echo "  t=$(( ($(now_us) - storm_first_us) / 1000000 ))s: $TARGET started $starts times"
    done
    storm_after="$(pid_snapshot)"
    echo "  after:  $storm_after"
    storm_stop_us="$(now_us)"
    stop_system
}

# Check the storm from the supervisor's lines before the stop (header
# list) and write one CSV row per target start. Sets the storm_* values
# storm_finish prints; each group's status is PASS when it added no failure.
check_storm() {
    injection="storm"
    local storm_log="$WORK/storm.log"
    log_since "$campaign_start_us" | awk -v stop="$storm_stop_us" '$1 < stop' >"$storm_log"
    echo "start,start_us,pid,exit_us,exit_code,uptime_ms,failures,restart_in_ms,expected_ms,actual_gap_ms,in_window,ok" \
        >"$STORM_CSV"
    local expected_code=1
    [[ "$STORM_FAIL" == "missing" ]] && expected_code=127

    local start_lines
    mapfile -t start_lines < <(grep -E " supervisor child_start child=$TARGET pid=" "$storm_log")
    storm_starts=${#start_lines[@]}
    local in_window=0 index exit10_us="" failures_before="$failures"
    storm_policy_ok=0
    # Invariant: starts 1..index each have one CSV row, and their checks are done.
    for (( index = 0; index < storm_starts; index++ )); do
        local number=$(( index + 1 )) start_line="${start_lines[index]}"
        local start_us="${start_line%% *}" pid expected exit_line
        local exit_us="" code="" restart_in="" uptime_ms="" gap_ms="" window_flag=0 row_ok=1
        pid="$(field pid "$start_line")"
        expected="$(backoff_ms "$number")"   # start n fails: that is failure n in a row
        if (( start_us < window_end_us )); then
            window_flag=1
            in_window=$(( in_window + 1 ))
        fi
        exit_line="$(grep -E -m 1 " supervisor child_exit child=$TARGET pid=$pid( |$)" "$storm_log")"
        if [[ -z "$exit_line" ]]; then
            fail "start #$number (pid $pid) has no child_exit before the stop"
            row_ok=0
        else
            exit_us="${exit_line%% *}"
            code="$(field code "$exit_line")"
            restart_in="$(field restart_in_ms "$exit_line")"
            uptime_ms=$(( (exit_us - start_us) / 1000 ))
            if [[ "$code" != "$expected_code" ]]; then
                fail "start #$number (pid $pid) exited with code $code, expected $expected_code"
                row_ok=0
            fi
            if ! grep -Eq " supervisor child_start_failed child=$TARGET pid=$pid( |$)" "$storm_log"; then
                fail "start #$number (pid $pid): no child_start_failed"
                row_ok=0
            fi
            if [[ "$restart_in" != "$expected" ]]; then
                fail "failure #$number: restart_in_ms=$restart_in, the policy says $expected"
                row_ok=0
            fi
            if (( index + 1 < storm_starts )); then
                local next_us="${start_lines[index + 1]%% *}"
                gap_ms=$(( (next_us - exit_us) / 1000 ))
                if (( gap_ms < expected - BACKOFF_EARLY_MS || gap_ms > expected + BACKOFF_TOL_MS )); then
                    fail "failure #$number: restarted after $gap_ms ms, the policy says $expected ms"
                    row_ok=0
                fi
            elif (( exit_us / 1000 + expected + BACKOFF_TOL_MS < storm_stop_us / 1000 )); then
                fail "failure #$number: the restart due $expected ms after it never came"
                row_ok=0
            fi
            (( number == SUP_DEGRADED_AFTER )) && exit10_us="$exit_us"
        fi
        storm_policy_ok=$(( storm_policy_ok + row_ok ))
        echo "$number,$start_us,$pid,$exit_us,$code,$uptime_ms,$number,$restart_in,$expected,$gap_ms,$window_flag,$row_ok" \
            >>"$STORM_CSV"
    done
    (( storm_starts > 0 )) || fail "no child_start for $TARGET before the stop"
    backoff_status=PASS
    (( failures == failures_before )) || backoff_status=FAIL

    # The restart count against DESIGN.md's limit.
    failures_before="$failures"
    storm_restarts=$(( in_window > 0 ? in_window - 1 : 0 ))
    storm_policy="$(policy_restarts $(( COUNT * 1000 )))"
    (( storm_restarts <= STORM_RESTART_MAX )) \
        || fail "$storm_restarts restarts in ${COUNT}s, more than $STORM_RESTART_MAX"
    restart_status=PASS
    (( failures == failures_before )) || restart_status=FAIL

    # child_degraded: once, at the 10th failure in a row, or not at all.
    failures_before="$failures"
    local degraded_lines
    mapfile -t degraded_lines < <(grep -E " supervisor child_degraded child=$TARGET( |$)" "$storm_log")
    if [[ -n "$exit10_us" ]]; then
        if (( ${#degraded_lines[@]} != 1 )); then
            fail "${#degraded_lines[@]} child_degraded lines for $TARGET, expected 1"
        else
            local degraded_us="${degraded_lines[0]%% *}" degraded_failures
            degraded_failures="$(field failures "${degraded_lines[0]}")"
            local apart_us=$(( degraded_us > exit10_us ? degraded_us - exit10_us : exit10_us - degraded_us ))
            [[ "$degraded_failures" == "$SUP_DEGRADED_AFTER" ]] \
                || fail "child_degraded says failures=$degraded_failures, expected $SUP_DEGRADED_AFTER"
            (( apart_us <= 1000000 )) \
                || fail "child_degraded is $(( apart_us / 1000 )) ms from the 10th failure's exit"
        fi
        degraded_text="logged once at failure $SUP_DEGRADED_AFTER (t=$(( (exit10_us - storm_first_us) / 1000000 ))s)"
    else
        (( ${#degraded_lines[@]} == 0 )) || fail "child_degraded before the 10th failure"
        degraded_text="not reached: the window ended before failure $SUP_DEGRADED_AFTER (needs about 152 s)"
    fi
    degraded_status=PASS
    (( failures == failures_before )) || degraded_status=FAIL

    # Unrelated processes: same PIDs, no exit or heartbeat fault before the stop.
    failures_before="$failures"
    local child before_pid after_pid other_faults
    storm_others=""
    for child in sup "${CHILDREN[@]}"; do
        [[ "$child" == "$TARGET" ]] && continue
        before_pid="$(field "$child" "$storm_before")"
        after_pid="$(field "$child" "$storm_after")"
        if [[ -z "$before_pid" || "$before_pid" != "$after_pid" ]]; then
            fail "unrelated: $child pid ${before_pid:-none} -> ${after_pid:-none}"
        fi
        storm_others+=" $child"
    done
    other_faults="$(grep -E " supervisor (child_exit|heartbeat_timeout|heartbeat_stalled) " "$storm_log" \
                    | grep -v "child=$TARGET ")"
    storm_other_faults=0
    if [[ -n "$other_faults" ]]; then
        storm_other_faults="$(echo "$other_faults" | wc -l)"
        fail "unrelated: $storm_other_faults exits or heartbeat faults, first: $(echo "$other_faults" | head -n 1)"
    fi
    unrelated_status=PASS
    (( failures == failures_before )) || unrelated_status=FAIL
}

# The storm summary (one line per group, header list), then exit 0 when
# every check passed, else 1.
storm_finish() {
    injection="summary"
    echo "storm $TARGET (STORM_FAIL=$STORM_FAIL) ${COUNT}s: starts=$storm_starts restarts=$storm_restarts (max $STORM_RESTART_MAX; policy gives $storm_policy)  $restart_status"
    echo "backoff: $storm_policy_ok/$storm_starts starts within policy (+${BACKOFF_TOL_MS} ms)  $backoff_status"
    echo "degraded: $degraded_text  $degraded_status"
    echo "unrelated:$storm_others unchanged, $storm_other_faults exits/heartbeat faults  $unrelated_status"
    echo "data: $data_text  $data_status"
    echo "child_faults: storm $TARGET x${COUNT}s, $failures failed checks (CSV: $STORM_CSV)"
    if [[ "$failures" -eq 0 && "$KEEP" != "1" ]]; then
        cp "$STORM_CSV" "./child_faults-storm-$TARGET-$(date +%Y%m%d-%H%M%S).csv"
        rm -rf "$WORK"
        exit 0
    fi
    echo "child_faults: kept $WORK"
    [[ "$failures" -eq 0 ]] && exit 0
    exit 1
}

# The whole storm campaign; never returns.
run_storm_campaign() {
    STORM_CSV="$WORK/restarts.csv"
    storm_starts=0; storm_restarts=0; storm_policy="?"; storm_policy_ok=0
    storm_others=""; storm_other_faults=0; degraded_text="not checked"
    restart_status="NOT RUN"; backoff_status="NOT RUN"; degraded_status="NOT RUN"
    unrelated_status="NOT RUN"; data_status="NOT RUN"; data_text="not checked"
    echo "child_faults: storm $TARGET for ${COUNT}s, STORM_FAIL=$STORM_FAIL ($([[ "$LOCAL" -eq 1 ]] \
        && echo "local, $WORK" || echo "Pi, own supervisor in $WORK"))"
    if [[ "$LOCAL" -eq 0 ]]; then
        echo "  this stops the $SERVICE service for about $(( COUNT / 60 + 1 )) min (started again at the end"
        echo "  if it is running now). Don't run it during a soak. Ctrl-C within 10 s to cancel."
        sleep 10
    fi
    if ! start_storm_system; then
        stop_system
        storm_finish
    fi
    run_storm
    check_storm
    if [[ "$TARGET" == "light" || "$TARGET" == "soil" ]]; then
        local failures_before="$failures"
        check_data "$campaign_start_us"
        data_text="the other sensor's data checked (see above)"
        [[ "$LOCAL" -eq 1 ]] && data_text="log_verify only (offline sensors in --local mode)"
        data_status=PASS
        (( failures == failures_before )) || data_status=FAIL
    else
        data_text="skipped: the data path goes through the $TARGET"
        data_status="-"
    fi
    storm_finish
}

# ---- disconnect mode (see the header) ----

# Per target: the socket the shim cuts, and the log lines (extended
# regexes) that show the cut and the reconnect from each end.
declare -A CUT_SOCKET=([light]=hub.sock [soil]=hub.sock [hub]=storage.sock)
declare -A CLIENT_DOWN=([light]=" light ipc_disconnect( |$)"
                        [soil]=" soil_sensor ipc_disconnect( |$)"
                        [hub]=" hub storage_unreachable( |$)")
declare -A PEER_DOWN=([light]=" hub sensor_disconnected sensor=light( |$)"
                      [soil]=" hub sensor_disconnected sensor=soil( |$)"
                      [hub]=" storage hub_disconnected( |$)")
declare -A CLIENT_UP=([light]=" light ipc_reconnect( |$)"
                      [soil]=" soil_sensor ipc_reconnect( |$)"
                      [hub]=" hub storage_reconnected( |$)")
declare -A OVERFLOW_LINE=([light]=" light ipc_overflow( |$)"
                          [soil]=" soil_sensor ipc_overflow( |$)"
                          [hub]=" hub hub_queue_full( |$)")
# Lines no disconnect run may have (header, step 4), for any target; then
# the ones that would show the cut reaching the link that wasn't cut.
NEVER_LINES=" supervisor (child_exit|heartbeat_timeout|heartbeat_stalled) | hub (sensor_restart|sensor_seq_gap|ipc_duplicate)( |$)| (light|soil_sensor) sample_overrun( |$)"
declare -A UNRELATED_LINES=(
    [light]=" soil_sensor ipc_disconnect( |$)| hub sensor_timeout sensor=soil( |$)| hub storage_unreachable( |$)| storage hub_disconnected( |$)"
    [soil]=" light ipc_disconnect( |$)| hub sensor_timeout sensor=light( |$)| hub storage_unreachable( |$)| storage hub_disconnected( |$)"
    [hub]=" (light|soil_sensor) ipc_disconnect( |$)| hub sensor_timeout( |$)")
# --local: offline sensors go quiet on their own, so the hub logs
# sensor_timeout with or without a cut; on the Pi it stays a failure.
if [[ "$LOCAL" -eq 1 ]]; then
    UNRELATED_LINES[hub]=" (light|soil_sensor) ipc_disconnect( |$)"
fi

# Wait up to $2 s for the first line of the shim's log matching the
# extended regex $1; print it and return 0, or return 1 on timeout.
wait_shim_line() {
    local pattern="$1" deadline=$((SECONDS + $2)) line
    # Invariant: no shim line matched when last checked.
    while (( SECONDS <= deadline )); do
        line="$(grep -E -m 1 -- "$pattern" "$SHIM_LOG" 2>/dev/null)"
        if [[ -n "$line" ]]; then
            echo "$line"
            return 0
        fi
        sleep 0.2
    done
    return 1
}

# Stop the service (Pi mode), then start our own supervisor on the real
# binaries with the shim preloaded, and wait for all five children's first
# heartbeats. The target's control file exists from the start ("0 0": ID 0
# is never an injection), so the target's shim_start line says control=yes.
start_disconnect_system() {
    if [[ "$LOCAL" -eq 0 ]]; then
        if systemctl is-active --quiet "$SERVICE"; then
            service_was_active=1
        fi
        sudo systemctl stop "$SERVICE"
    fi
    local build_abs program="${PROGRAM[$TARGET]}"
    build_abs="$(cd "$BUILD" && pwd)"
    mkdir -p "$LOG_DIR" "$RUN_DIR" "$SOCK_FAULT_DIR" "$NOTIFY_DIR"
    echo "0 0" >"$SOCK_FAULT_DIR/$program"
    campaign_start_us="$(now_us)"
    LD_PRELOAD="$build_abs/sock_fault_shim.so" GT_SOCK_FAULT_DIR="$SOCK_FAULT_DIR" \
        GT_FAULT_LOG="$SHIM_LOG" "$BUILD/supervisor_main" -N "$NOTIFY_DIR" "$BUILD" "$LOG_DIR" \
        "$RUN_DIR" 2>"$SUP_LOG" &
    sup_pid=$!

    local ready_count=0
    # Invariant: ready_count child_ready lines seen so far, from this start.
    for _ in $(seq 1 100); do
        ready_count="$(log_since "$campaign_start_us" | grep -c " supervisor child_ready ")"
        (( ready_count >= ${#CHILDREN[@]} )) && break
        sleep 0.2
    done
    if (( ready_count < ${#CHILDREN[@]} )); then
        fail "only $ready_count of ${#CHILDREN[@]} children sent a first heartbeat (see $SUP_LOG)"
        return 1
    fi
    if ! grep -q "^shim_start proc=$program control=yes " "$SHIM_LOG" 2>/dev/null; then
        fail "the shim is not active in $program (no 'shim_start proc=$program control=yes' in $SHIM_LOG)"
        return 1
    fi
}

# One disconnect injection (header, steps 1-4). Appends a CSV row and the
# timings to the arrays the summary reads.
disconnect_once() {
    local program="${PROGRAM[$TARGET]}" before after trigger_us inject_line inject_us hold_end_us
    local inject_after_ms="" detect_ms="" peer_detect_ms="" reconnect_ms="" overflow_lines=0
    local contained=1 reconnected=0 inject_wait_s="$WAIT_S"
    before="$(pid_snapshot)"
    if [[ -z "$(field "$TARGET" "$before")" ]]; then
        fail "$TARGET is not running before the injection ($before)"
        return
    fi

    # 1. Injected: write the new ID (rename, so the shim never reads half a
    # line), then wait for the shim to make the cut at the next send / recv.
    trigger_us="$(now_us)"
    echo "$injection_number $(( HOLD_S * 1000 ))" >"$SOCK_FAULT_DIR/$program.new"
    mv -f "$SOCK_FAULT_DIR/$program.new" "$SOCK_FAULT_DIR/$program"
    [[ "$TARGET" == "soil" ]] && inject_wait_s="$SOIL_INJECT_WAIT_S"
    if ! inject_line="$(wait_shim_line "^injected id=$injection_number " "$inject_wait_s")"; then
        fail "the shim did not cut $program's ${CUT_SOCKET[$TARGET]} within $inject_wait_s s"
        return
    fi
    injected_count=$(( injected_count + 1 ))
    inject_us="$(field t_us "$inject_line")"
    hold_end_us=$(( inject_us + HOLD_S * 1000000 ))
    inject_after_ms=$(( (inject_us - trigger_us) / 1000 ))
    # The log window starts at the earlier of the trigger and the cut: a
    # wall-clock step between the two (seen in WSL: the cut stamped 846 ms
    # before the trigger) would otherwise hide the lines the cut caused.
    local since_us=$(( inject_us < trigger_us ? inject_us : trigger_us ))

    # 2. Detected on both ends.
    local client_line peer_line detected=1
    if client_line="$(wait_line "$since_us" "${CLIENT_DOWN[$TARGET]}" "$WAIT_S")"; then
        detect_ms=$(( (${client_line%% *} - inject_us) / 1000 ))
    else
        fail "no '${CLIENT_DOWN[$TARGET]%%(*}' within $WAIT_S s of the cut"
        detected=0
    fi
    if peer_line="$(wait_line "$since_us" "${PEER_DOWN[$TARGET]}" "$WAIT_S")"; then
        peer_detect_ms=$(( (${peer_line%% *} - inject_us) / 1000 ))
    else
        fail "no '${PEER_DOWN[$TARGET]%%(*}' within $WAIT_S s of the cut"
        detected=0
    fi
    detected_count=$(( detected_count + detected ))

    # 3. Reconnected, timed from the end of the hold (the cut itself when
    # --hold is 0). A reconnect during the hold means the hold didn't work.
    local reconnect_line resume_line
    if reconnect_line="$(wait_line "$since_us" "${CLIENT_UP[$TARGET]}" \
            $(( HOLD_S + RECONNECT_WAIT_S )))"; then
        if (( ${reconnect_line%% *} < hold_end_us )); then
            fail "reconnected $(( (hold_end_us - ${reconnect_line%% *}) / 1000 )) ms before the ${HOLD_S}s hold ended"
        else
            reconnect_ms=$(( (${reconnect_line%% *} - hold_end_us) / 1000 ))
            reconnected=1
        fi
        if [[ "$TARGET" == "hub" ]] && ! resume_line="$(wait_line "${reconnect_line%% *}" \
                " hub seq_resume( |$)" "$RECONNECT_WAIT_S")"; then
            fail "storage_reconnected but no seq_resume within $RECONNECT_WAIT_S s"
            reconnected=0
        fi
    else
        fail "no '${CLIENT_UP[$TARGET]%%(*}' within $(( HOLD_S + RECONNECT_WAIT_S )) s of the cut"
    fi
    reconnected_count=$(( reconnected_count + reconnected ))
    overflow_lines="$(log_since "$since_us" | grep -cE -- "${OVERFLOW_LINE[$TARGET]}")"

    # 4. Contained: no PID changed, and nothing outside the cut link noticed.
    after="$(pid_snapshot)"
    if [[ "$before" != "$after" ]]; then
        fail "containment: PIDs changed ($before -> $after)"
        contained=0
    fi
    local unexpected
    unexpected="$(log_since "$since_us" | grep -E -- "$NEVER_LINES|${UNRELATED_LINES[$TARGET]}")"
    if [[ -n "$unexpected" ]]; then
        fail "containment: $(echo "$unexpected" | wc -l) unexpected lines, first: $(echo "$unexpected" | head -n 1)"
        contained=0
    fi
    contained_count=$(( contained_count + contained ))

    echo "$injection,$TARGET,$HOLD_S,$trigger_us,$inject_us,$inject_after_ms,$detect_ms,$peer_detect_ms,$reconnect_ms,$overflow_lines,$contained,$reconnected" >>"$CSV"
    detect_times+=("$detect_ms")
    peer_detect_times+=("$peer_detect_ms")
    reconnect_times+=("$reconnect_ms")
    echo "  $injection: cut ${inject_after_ms}ms after the trigger; detected client=${detect_ms:-?}ms peer=${peer_detect_ms:-?}ms; reconnect=${reconnect_ms:-?}ms after the hold; overflow lines=$overflow_lines; contained=$contained"
}

# Whole-run containment, before the ordered stop (whose own child_exit
# lines would otherwise count): the PIDs at the start and now, every line
# since all four children were ready, and the shim's own log (every cut
# was one this script counted, and only in the target).
check_disconnect_run() {
    injection="run"
    local run_after unexpected program="${PROGRAM[$TARGET]}" shim_cuts other_cuts
    run_after="$(pid_snapshot)"
    [[ "$run_after" == "$run_before" ]] \
        || fail "containment: PIDs changed over the run ($run_before -> $run_after)"
    unexpected="$(log_since "$run_start_us" | grep -E -- "$NEVER_LINES|${UNRELATED_LINES[$TARGET]}")"
    if [[ -n "$unexpected" ]]; then
        fail "containment: $(echo "$unexpected" | wc -l) unexpected lines over the run, first: $(echo "$unexpected" | head -n 1)"
    fi
    shim_cuts="$(grep -c "^injected " "$SHIM_LOG")"
    other_cuts="$(grep "^injected " "$SHIM_LOG" | grep -vc " proc=$program ")"
    (( shim_cuts == injected_count )) \
        || fail "the shim made $shim_cuts cuts, $injected_count seen in time (a late cut?)"
    (( other_cuts == 0 )) || fail "the shim cut $other_cuts connections outside $program"
    echo "  run: $run_after; $shim_cuts cuts, all in $program"
}

# The missing-data accounting (header list), after check_data has written
# campaign.log and log_dump.csv.
check_accounting() {
    injection="accounting"
    local campaign_log="$WORK/campaign.log" dump="$WORK/log_dump.csv" hub_refused
    hub_refused="$(field refused "$(grep " hub hub_stop " "$campaign_log" | tail -n 1)")"
    echo "  hub: refused=${hub_refused:-none}"
    [[ "$hub_refused" == "0" ]] \
        || fail "the hub refused ${hub_refused:-?} records (hub_stop refused=); its queue should outlast the cut"
    if [[ "$LOCAL" -eq 1 ]]; then
        echo "  (sensor accounting skipped: offline sensors in --local mode)"
        return
    fi
    if [[ ! -s "$dump" ]]; then
        fail "no log_dump CSV, so no sensor accounting"
        return
    fi

    local sensor stop_line refused gap_readings period_s ring_s
    # Invariant: every sensor before $sensor has had its GAP = refused check.
    for sensor in light soil; do
        if [[ "$sensor" == "light" ]]; then
            stop_line="$(grep " light light_stop " "$campaign_log" | tail -n 1)"
            period_s=1
        else
            stop_line="$(grep " soil_sensor soil_stop " "$campaign_log" | tail -n 1)"
            period_s=60
        fi
        refused="$(field refused "$stop_line")"
        gap_readings="$(awk -F, -v name="$sensor" \
            'NR > 1 && $3 == "GAP" && $4 == name { readings += $6 } END { print readings + 0 }' "$dump")"
        echo "  $sensor: refused=${refused:-none} GAP readings=$gap_readings"
        if [[ ! "$refused" =~ ^[0-9]+$ ]]; then
            fail "no refused= in $sensor's stop line, so no GAP = refused check"
            continue
        fi
        (( gap_readings == refused )) || fail "$sensor: $gap_readings GAP readings but refused=$refused" \
            "(i2c_read_error / sensor_offline lines add GAPs of their own: look for them)"
        if [[ "$sensor" != "$TARGET" ]]; then
            (( refused == 0 )) || fail "$sensor refused $refused readings, but its link was never cut"
            continue
        fi
        ring_s=$(( RING_SLOTS * period_s ))
        if (( HOLD_S > ring_s + RING_MARGIN_S )); then
            (( refused > 0 )) || fail "a ${HOLD_S}s hold outlasts $sensor's ${ring_s}s ring, but it refused nothing"
        elif (( HOLD_S + RING_MARGIN_S < ring_s )); then
            (( refused == 0 )) || fail "$sensor refused $refused readings in a ${HOLD_S}s hold, shorter than its ${ring_s}s ring"
        else
            echo "  ($sensor: a ${HOLD_S}s hold is within ${RING_MARGIN_S}s of the ${ring_s}s ring: overflow not judged)"
        fi
    done
    if [[ "$TARGET" == "hub" ]]; then
        local gap_records
        gap_records="$(awk -F, 'NR > 1 && $3 == "GAP"' "$dump" | wc -l)"
        (( gap_records == 0 )) || fail "$gap_records GAP records after a hub -> storage cut (expected none)"
    fi
}

# PASS if the failure count is still $1, else FAIL.
status_since() {
    if (( failures == $1 )); then echo PASS; else echo FAIL; fi
}

# The disconnect summary (one line per group), then exit 0 when every
# check passed, else 1.
disconnect_finish() {
    injection="summary"
    local detect_stats peer_stats reconnect_stats failures_before="$failures"
    detect_stats="$(percentiles "${detect_times[@]}")"
    peer_stats="$(percentiles "${peer_detect_times[@]}")"
    reconnect_stats="$(percentiles "${reconnect_times[@]}")"
    if [[ "$reconnect_stats" != "n=0" ]] && (( $(pick max "$reconnect_stats") > RECONNECT_MAX_MS )); then
        fail "reconnect max $(pick max "$reconnect_stats") ms > $RECONNECT_MAX_MS"
    fi
    local reconnect_status=PASS injected_status=PASS detected_status=PASS contained_status=PASS
    (( failures == failures_before && reconnected_count == COUNT )) || reconnect_status=FAIL
    (( injected_count == COUNT )) || injected_status=FAIL
    (( detected_count == COUNT )) || detected_status=FAIL
    [[ "$contained_count" -eq "$COUNT" && "$run_status" == "PASS" ]] || contained_status=FAIL

    echo "injected: $injected_count/$COUNT cuts of ${PROGRAM[$TARGET]}'s ${CUT_SOCKET[$TARGET]}, hold ${HOLD_S}s  $injected_status"
    echo "detected (both ends): $detected_count/$COUNT; client ms: $detect_stats; peer ms: $peer_stats  $detected_status"
    echo "reconnected: $reconnected_count/$COUNT; hold end -> reconnect ms: $reconnect_stats (target max <= $RECONNECT_MAX_MS)  $reconnect_status"
    echo "contained: $contained_count/$COUNT injections, whole run $run_status (no PID changed, no restart or heartbeat fault, other link undisturbed)  $contained_status"
    echo "data: $data_text  $data_status"
    echo "accounting: $accounting_text  $accounting_status"
    echo "child_faults: disconnect $TARGET x$COUNT (hold ${HOLD_S}s), $failures failed checks (CSV: $CSV)"
    if [[ "$failures" -eq 0 && "$KEEP" != "1" ]]; then
        cp "$CSV" "./child_faults-disconnect-$TARGET-$(date +%Y%m%d-%H%M%S).csv"
        rm -rf "$WORK"
        exit 0
    fi
    echo "child_faults: kept $WORK"
    [[ "$failures" -eq 0 ]] && exit 0
    exit 1
}

# The whole disconnect campaign; never returns.
run_disconnect_campaign() {
    CSV="$WORK/disconnects.csv"
    SHIM_LOG="$WORK/shim.log"
    SOCK_FAULT_DIR="$WORK/sockfault"
    echo "injection,target,hold_s,trigger_us,inject_us,inject_after_ms,detect_ms,peer_detect_ms,reconnect_ms,overflow_lines,contained,reconnected" >"$CSV"
    detect_times=(); peer_detect_times=(); reconnect_times=()
    injected_count=0; detected_count=0; reconnected_count=0; contained_count=0
    run_status="NOT RUN"; data_status="NOT RUN"; accounting_status="NOT RUN"
    data_text="not checked"; accounting_text="not checked"
    echo "child_faults: disconnect $TARGET x$COUNT, hold ${HOLD_S}s ($([[ "$LOCAL" -eq 1 ]] \
        && echo "local, $WORK" || echo "Pi, own supervisor in $WORK"))"
    if [[ "$LOCAL" -eq 0 ]]; then
        echo "  this stops the $SERVICE service for about $(( COUNT * (INJECT_GAP_MAX_S + HOLD_S) / 60 + 3 )) min at most (started"
        echo "  again at the end if it is running now). Don't run it during a soak. Ctrl-C within 10 s to cancel."
        sleep 10
    fi
    if ! start_disconnect_system; then
        stop_system
        disconnect_finish
    fi
    run_before="$(pid_snapshot)"
    run_start_us="$(now_us)"
    echo "  before: $run_before"

    # Invariant: injections 1..injection_number-1 are done and recorded.
    for injection_number in $(seq 1 "$COUNT"); do
        injection="#$injection_number"
        gap_s=$(( INJECT_GAP_MIN_S + RANDOM % (INJECT_GAP_MAX_S - INJECT_GAP_MIN_S + 1) ))
        echo "  $injection: waiting ${gap_s}s"
        sleep "$gap_s"
        disconnect_once
    done

    echo "  settling ${SETTLE_S}s, then stopping"
    sleep "$SETTLE_S"
    local failures_before="$failures"
    check_disconnect_run
    run_status="$(status_since "$failures_before")"
    stop_system

    failures_before="$failures"
    check_data "$campaign_start_us"
    data_status="$(status_since "$failures_before")"
    data_text="log_verify --sent PASS lost=0, dropped=0, both counters = DATA + GAP, no 'all' GAP"
    [[ "$LOCAL" -eq 1 ]] && data_text="log_verify only (offline sensors in --local mode)"

    failures_before="$failures"
    check_accounting
    accounting_status="$(status_since "$failures_before")"
    accounting_text="GAP readings = refused per sensor; ring overflow as the hold predicts; hub refused nothing"
    [[ "$LOCAL" -eq 1 ]] && accounting_text="hub refused nothing (sensor accounting needs the Pi)"
    disconnect_finish
}

# ---- main ----
if [[ "$LOCAL" -eq 0 ]]; then
    sudo -v || exit 2
    # Keep sudo's timestamp fresh for the whole run (about an hour per 50).
    ( while sleep 60; do sudo -n true; done ) &
    sudo_keeper_pid=$!
fi

[[ "$MODE" == "storm" ]] && run_storm_campaign
[[ "$MODE" == "disconnect" ]] && run_disconnect_campaign

echo "injection,target,mode,inject_us,old_pid,new_pid,exit_ms,detect_ms,ready_ms,fork_to_ready_ms,reconnect_ms,contained,reconnected" >"$CSV"
exit_times=()
detect_times=()
ready_times=()
fork_to_ready_times=()
reconnect_times=()

campaign_start_us=""
echo "child_faults: $MODE $TARGET x$COUNT ($([[ "$LOCAL" -eq 1 ]] && echo "local, $WORK" || echo "service $SERVICE"))"
if ! start_system; then
    stop_system
    finish
fi

# Invariant: injections 1..injection_number-1 are done and recorded.
for injection_number in $(seq 1 "$COUNT"); do
    injection="#$injection_number"
    gap_s=$(( INJECT_GAP_MIN_S + RANDOM % (INJECT_GAP_MAX_S - INJECT_GAP_MIN_S + 1) ))
    echo "  $injection: waiting ${gap_s}s"
    sleep "$gap_s"
    inject_once
done

echo "  settling ${SETTLE_S}s, then stopping"
sleep "$SETTLE_S"
stop_system
check_data "$campaign_start_us"
finish
