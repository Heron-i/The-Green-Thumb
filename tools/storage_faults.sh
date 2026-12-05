#!/usr/bin/env bash
# storage_faults.sh: automated fault rounds against the real storage
# process (DESIGN.md Evaluation plan: "50 random kill -9s on storage: 0
# corrupt records" and "20 SIGTERM restarts: 0 records lost").
#
# One storage_feed -r runs for the whole run, as a hub that keeps running
# while storage restarts: it keeps its own seq counter, so seqs a kill -9
# lost leave a hole that storage must cover with a GAP (PF-03).
#
# Each round:
#   1. start storage_main on a scratch log directory, and wait for its
#      storage_start line (logged once recovery is done);
#   2. check it did not log unclean_shutdown (every start follows a clean stop);
#   3. wait for the feed to reconnect, and check its seq_resume reply equals
#      the last seq the verifier saw on disk after the previous round (no
#      record committed and then lost, none stored twice);
#   4. stop storage at a random moment while the feed sends (kill -9 after
#      1.0-2.9 s, or SIGTERM after 0.1-0.9 s), and wait for the feed to notice;
#   5. kill9 only: pause the feed, start storage once more so it recovers
#      (it must log unclean_shutdown), then SIGTERM it (PF-05);
#   6. run log_verify: it must PASS (every record whole, seq strictly
#      increasing, every hole covered by a GAP), cover no more seqs than
#      the feed sent, and, for sigterm, hold no GAP.
# Then a settle phase: start storage once more so the last hole gets its
# GAP, stop the feed (its last line gives N records sent, seqs A..B), stop
# storage, and check the Evaluation plan's formula with
# log_verify --sent A..B (sent - committed - GAP-covered = 0, nothing
# stored past B), plus N = B - A + 1 (no seq reused) and the log starting
# at A.
# Any failed check is counted and printed; the scratch directory is kept
# for inspection if anything failed, and removed otherwise.
#
# In kill9 mode it also counts the recovery passes that cut a torn tail
# (records_removed > 0), the PF-05 evidence that recovery did real work.
#
# Three more modes cover the rest of SoakTargets.md C1:
#   inject write|fsync ROUNDS: like sigterm, but storage runs under the
#     LD_PRELOAD fault shim (tools/fault_shim/storage_fault_shim.c), which
#     fails every FAULT_EVERY-th segment write (torn: half the bytes land)
#     or fsync. With -t 1 a failed pass is retried within a second. Each
#     round: log for INJECT_RUN_S s, pause the feed, wait for the backlog
#     to drain, SIGTERM. Checks: every injected failure has its own
#     storage_write_error / fsync_error line, every storage_degraded
#     (reason=write_failed) ends in storage_recovered, the stop is clean,
#     and the log holds no GAP (nothing was lost, so nothing to cover).
#     The settle check then needs sent = committed: "100% logged, 0 silent
#     losses".
#   outage CAP SECONDS: one storage_main -c CAP -t 1 under the shim, the
#     feed at OUTAGE_RATE/s. After 2 s every segment write fails for
#     SECONDS (the shim's GT_FAULT_FILE exists), then works again. Checks:
#     storage_backlog at 50, 75 and 90%, one storage_degraded
#     reason=queue_full, storage_recovered, and in the log exactly one GAP
#     whose count equals storage_stop's refused=R, data = sent - R, and
#     log_verify --sent lost=0: "0 accepted readings lost; GAP count =
#     refused count". SECONDS must be long enough to fill CAP
#     (SECONDS * OUTAGE_RATE > CAP), or the run fails as too short.
#   recovery ROUNDS: fill one segment with RECOVERY_RECORDS records (about
#     a day of light + soil, 2.1 MB), then each round: remove the
#     clean_shutdown marker and cut the last 10 bytes (a torn tail after a
#     crash), start a storage_feed -r that waits for storage, start
#     storage, and read storage_start's recover_ms and first_accept's
#     since_scan_ms. Checks: unclean_shutdown, recovery_event
#     records_removed=1, recover_ms < 1000 and since_scan_ms < 1000
#     (DESIGN.md Recovery time); prints p50 and max of both.
#
# KEEP=1 keeps the work directory even when every check passes.
#
# Linux only (WSL or the Pi): storage uses SOCK_SEQPACKET sockets, and the
# shim needs LD_PRELOAD and /proc. Needs bash 4.4 or later (empty arrays
# under set -u).
#
# Usage: tools/storage_faults.sh kill9|sigterm ROUNDS [BUILD_DIR]
#        tools/storage_faults.sh inject write|fsync ROUNDS [BUILD_DIR]
#        tools/storage_faults.sh outage CAP SECONDS [BUILD_DIR]
#        tools/storage_faults.sh recovery ROUNDS [BUILD_DIR]
#   e.g. make storage_main storage_feed log_verify fault_shim
#        tools/storage_faults.sh kill9 50
#        tools/storage_faults.sh outage 200 15
set -u

MODE="${1:-}"
FEED_RATE=200            # records per second, for the one feed that runs across all rounds
FAULT_EVERY=3            # inject: fail every 3rd segment write / fsync (>= 2, see the shim)
INJECT_RUN_S=3           # inject: seconds of logging, with failures, per round
INJECT_DRAIN_S=4         # inject: wait for the backlog to commit (-t 1; a failed pass retries)
OUTAGE_RATE=50           # outage: records per second
RECOVERY_RECORDS=88000   # recovery: about a day of light (86400) plus soil (1440)
KEEP="${KEEP:-0}"

usage() {
    echo "usage: $0 kill9|sigterm ROUNDS [BUILD_DIR]" >&2
    echo "       $0 inject write|fsync ROUNDS [BUILD_DIR]" >&2
    echo "       $0 outage CAP SECONDS [BUILD_DIR]" >&2
    echo "       $0 recovery ROUNDS [BUILD_DIR]" >&2
    echo "  KEEP=1 keeps the work directory even when every check passes" >&2
    exit 2
}

# 0 (true) if $1 is a whole number of at least 1.
is_count() {
    [[ "$1" =~ ^[1-9][0-9]*$ ]]
}

ROUNDS=""
FAULT_OP=""
CAP=""
OUTAGE_S=""
case "$MODE" in
    kill9|sigterm|recovery)
        ROUNDS="${2:-}"
        BUILD="${3:-build}"
        is_count "$ROUNDS" || usage
        ;;
    inject)
        FAULT_OP="${2:-}"
        ROUNDS="${3:-}"
        BUILD="${4:-build}"
        { [[ "$FAULT_OP" == "write" || "$FAULT_OP" == "fsync" ]] && is_count "$ROUNDS"; } || usage
        ;;
    outage)
        CAP="${2:-}"
        OUTAGE_S="${3:-}"
        BUILD="${4:-build}"
        { is_count "$CAP" && is_count "$OUTAGE_S"; } || usage
        ;;
    *)
        usage
        ;;
esac
tools=(storage_main storage_feed log_verify)
[[ "$MODE" == "inject" || "$MODE" == "outage" ]] && tools+=(storage_fault_shim.so)
for tool in "${tools[@]}"; do
    if [[ ! -e "$BUILD/$tool" ]]; then
        echo "$0: $BUILD/$tool not found; run: make storage_main storage_feed log_verify fault_shim" >&2
        exit 2
    fi
done
# LD_PRELOAD wants a path that works from any directory.
SHIM="$(cd "$BUILD" && pwd)/storage_fault_shim.so"

SIGNAL="-KILL"
[[ "$MODE" == "sigterm" ]] && SIGNAL="-TERM"

WORK="$(mktemp -d /tmp/gt-faults-XXXXXX)"
LOG_DIR="$WORK/log"
SOCK="$WORK/storage.sock"
FEED_OUT="$WORK/feed.out"
failures=0
expected_resume="none"   # what the next seq_resume must say: "none" or a seq
storage_pid=""
feed_pid=""
round="setup"            # named in fail() messages
torn_cuts=0              # kill9: recovery passes that cut a torn tail (PF-05)
STORAGE_OPTS=()          # extra storage_main options, e.g. (-c 200 -t 1)
STORAGE_ENV=()           # extra environment for storage_main, e.g. the shim's

# Print a failed check and count it.
fail() {
    echo "  FAIL round $round: $*"
    failures=$((failures + 1))
}

# On any exit, kill whatever is still running, so an aborted run doesn't
# leave the feed (which has no record limit) behind.
# shellcheck disable=SC2329  # called through trap cleanup EXIT below
cleanup() {
    [[ -n "$feed_pid" ]] && kill -KILL "$feed_pid" 2>/dev/null
    [[ -n "$storage_pid" ]] && kill -KILL "$storage_pid" 2>/dev/null
}
trap cleanup EXIT

# Start storage_main, logging to $1, and wait up to 5 s for its
# storage_start line, which it logs once recovery is done. The socket file
# alone can't be trusted: a kill -9 leaves the old one behind. Returns 1
# if the line never appears or storage_main exits first. STORAGE_OPTS and
# STORAGE_ENV are added to its command line and environment; env execs
# storage_main, so $! is still storage's own PID.
start_storage() {
    env "${STORAGE_ENV[@]}" "$BUILD/storage_main" "${STORAGE_OPTS[@]}" "$LOG_DIR" "$SOCK" 2>"$1" &
    storage_pid=$!
    for _ in $(seq 1 50); do
        grep -q " storage_start " "$1" && return 0
        kill -0 "$storage_pid" 2>/dev/null || return 1
        sleep 0.1
    done
    return 1
}

# Send signal $1 to storage and wait for it to exit. After -TERM, its log
# $2 must hold a clean storage_stop.
stop_storage() {
    kill "$1" "$storage_pid" 2>/dev/null
    wait "$storage_pid" 2>/dev/null
    storage_pid=""
    if [[ "$1" == "-TERM" ]] && ! grep -q " storage_stop .*clean=1" "$2"; then
        fail "no clean storage_stop after SIGTERM (see $2)"
    fi
}

# Wait up to 5 s until the feed's output has at least $2 lines starting
# with $1. Returns 1 on timeout.
wait_feed_lines() {
    for _ in $(seq 1 50); do
        [[ "$(grep -c "^$1" "$FEED_OUT")" -ge "$2" ]] && return 0
        sleep 0.1
    done
    return 1
}

# Print field $1 (e.g. last_seq) of the summary line in $verify_out.
verify_field() {
    echo "$verify_out" | grep -o "$1=[0-9a-z]*" | cut -d= -f2
}

# Check the feed's newest seq_resume reply continues exactly after what
# the verifier last saw on disk ($expected_resume: "none" or a seq).
check_resume() {
    local reply
    reply="$(grep "^seq_resume:" "$FEED_OUT" | tail -n 1)"
    if [[ "$expected_resume" == "none" ]]; then
        [[ "$reply" == "seq_resume: empty log"* ]] || fail "expected an empty-log reply, got: $reply"
    else
        [[ "$reply" == "seq_resume: last=$expected_resume,"* ]] \
            || fail "expected seq_resume last=$expected_resume, got: $reply"
    fi
}

# Print how many lines of file $2 hold event $1 as a whole word.
count_event() {
    grep -cE " $1( |$)" "$2"
}

# Settle: start storage once more (never under the shim) so the last
# round's hole gets its GAP, stop the feed first (nothing left in flight),
# then storage, and check the Evaluation plan's formula: sent - committed
# - GAP-covered = 0. $1 is how many seq_resume lines the feed must have
# printed by then. Sets sent_total, sent_first, sent_last and verify_out
# for the caller. Returns 1 if a check could not be made.
settle() {
    round="settle"
    STORAGE_ENV=()
    local settle_log="$WORK/settle.log"
    if ! start_storage "$settle_log"; then
        fail "storage_main did not start (see $settle_log)"
        return 1
    fi
    if ! wait_feed_lines "seq_resume:" "$1"; then
        fail "no seq_resume line from the feed (see $FEED_OUT)"
        return 1
    fi
    sleep 0.5   # the feed sends again, so storage writes the last GAP
    kill -TERM "$feed_pid"
    wait "$feed_pid"
    local feed_status=$?
    feed_pid=""
    stop_storage -TERM "$settle_log"
    [[ "$feed_status" -eq 0 ]] || fail "storage_feed exited $feed_status"
    # The feed's final line: "sent N records, seq A..B".
    local sent_line
    sent_line="$(grep "^sent " "$FEED_OUT" | tail -n 1)"
    if [[ ! "$sent_line" =~ ^sent\ ([0-9]+)\ records,\ seq\ ([0-9]+)\.\.([0-9]+)$ ]]; then
        fail "no 'sent N records, seq A..B' line from the feed"
        return 1
    fi
    sent_total="${BASH_REMATCH[1]}"
    sent_first="${BASH_REMATCH[2]}"
    sent_last="${BASH_REMATCH[3]}"
    # --sent checks every seq in A..B is committed or GAP-covered and
    # nothing past B is stored (PF-12). It allows seqs before A (earlier
    # hub runs), but this run's log started empty, so the first seq is
    # checked here too.
    if ! verify_out="$("$BUILD/log_verify" --sent "$sent_first..$sent_last" "$LOG_DIR")"; then
        fail "log_verify --sent: $(echo "$verify_out" | tr '\n' ' ')"
        return 1
    fi
    (( sent_total == sent_last - sent_first + 1 )) \
        || fail "the feed reused seqs: $sent_total records in $sent_first..$sent_last"
    [[ "$(verify_field first_seq)" == "$sent_first" ]] \
        || fail "log starts at $(verify_field first_seq), the feed at $sent_first"
    echo "settle: $sent_line; $(echo "$verify_out" | sed -n 2p)"
}

# Print the summary line, then remove the work directory (unless a check
# failed or KEEP=1) and exit: 0 if every check passed, 1 otherwise.
finish() {
    echo "storage_faults: $1, $failures failed checks"
    if [[ "$failures" -eq 0 && "$KEEP" != "1" ]]; then
        rm -rf "$WORK"
        exit 0
    fi
    echo "storage_faults: kept $WORK"
    [[ "$failures" -eq 0 ]] && exit 0
    exit 1
}

# Print "p50=X max=Y" for the whole numbers given as arguments (p50 is
# the lower median).
p50_max() {
    local sorted
    mapfile -t sorted < <(printf '%s\n' "$@" | sort -n)
    echo "p50=${sorted[$(( (${#sorted[@]} - 1) / 2 ))]} max=${sorted[$(( ${#sorted[@]} - 1 ))]}"
}

# inject write|fsync ROUNDS (see the header).
run_inject() {
    local error_event="storage_write_error"
    [[ "$FAULT_OP" == "fsync" ]] && error_event="fsync_error"
    local injected_total=0 logged_total=0
    STORAGE_OPTS=(-t 1)
    echo "storage_faults: $ROUNDS inject $FAULT_OP rounds (every $FAULT_EVERY) in $WORK"
    "$BUILD/storage_feed" -r "$SOCK" 0 "$FEED_RATE" >"$FEED_OUT" 2>&1 &
    feed_pid=$!
    for round in $(seq 1 "$ROUNDS"); do
        local round_log="$WORK/round-$round.log"
        local fault_log="$WORK/faults-$round.log"
        STORAGE_ENV=(LD_PRELOAD="$SHIM" GT_FAULT_MODE="$FAULT_OP" GT_FAULT_EVERY="$FAULT_EVERY"
                     GT_FAULT_TORN=1 GT_FAULT_LOG="$fault_log")
        if ! start_storage "$round_log"; then
            fail "storage_main did not start (see $round_log)"
            return
        fi
        if ! grep -q "^shim_start mode=$FAULT_OP " "$fault_log" 2>/dev/null; then
            fail "the fault shim did not load (see $fault_log)"
            return
        fi
        if ! wait_feed_lines "seq_resume:" "$round"; then
            fail "no seq_resume line from the feed (see $FEED_OUT)"
            return
        fi
        check_resume

        # Log with failures, then pause the feed and let everything
        # pending commit, so the shutdown flush has nothing to write.
        sleep "$INJECT_RUN_S"
        kill -STOP "$feed_pid"
        sleep "$INJECT_DRAIN_S"
        stop_storage -TERM "$round_log"

        local injected logged degraded recovered
        injected="$(grep -c "^injected op=$FAULT_OP " "$fault_log")"
        logged="$(count_event "$error_event" "$round_log")"
        degraded="$(grep -c " storage_degraded reason=write_failed" "$round_log")"
        recovered="$(count_event storage_recovered "$round_log")"
        (( injected > 0 )) || fail "no failure was injected this round"
        (( logged == injected )) || fail "$injected injected, but $logged $error_event lines"
        (( degraded >= 1 && degraded == recovered )) \
            || fail "storage_degraded=$degraded but storage_recovered=$recovered"
        injected_total=$((injected_total + injected))
        logged_total=$((logged_total + logged))

        # Nothing may be lost: the log passes and holds no GAP.
        if ! verify_out="$("$BUILD/log_verify" "$LOG_DIR")"; then
            fail "log_verify: $(echo "$verify_out" | tr '\n' ' ')"
        elif [[ "$(verify_field gap_readings)" -ne 0 ]]; then
            fail "gap_readings=$(verify_field gap_readings): records were lost"
        fi
        expected_resume="$(verify_field last_seq)"
        echo "round $round: injected=$injected $error_event=$logged degraded=$degraded" \
             "recovered=$recovered; $(echo "$verify_out" | sed -n 2p)"

        # The feed notices storage is gone once it sends again.
        kill -CONT "$feed_pid"
        if ! wait_feed_lines "storage gone" "$round"; then
            fail "the feed did not notice storage stop (see $FEED_OUT)"
            return
        fi
    done
    settle $((ROUNDS + 1)) || return
    [[ "$(verify_field gap_readings)" -eq 0 ]] \
        || fail "gap_readings=$(verify_field gap_readings) after the settle"
    [[ "$(verify_field data)" -eq "$sent_total" ]] \
        || fail "committed $(verify_field data) of $sent_total records sent"
    echo "inject $FAULT_OP: $injected_total failures injected, $logged_total $error_event lines"
}

# outage CAP SECONDS (see the header).
run_outage() {
    round="outage"
    local outage_flag="$WORK/outage.on"
    local fault_log="$WORK/faults.log"
    local storage_log="$WORK/outage.log"
    local batch_n=$(( CAP < 64 ? CAP : 64 ))   # -n may not be larger than -c
    STORAGE_OPTS=(-c "$CAP" -n "$batch_n" -t 1)
    STORAGE_ENV=(LD_PRELOAD="$SHIM" GT_FAULT_FILE="$outage_flag" GT_FAULT_LOG="$fault_log")
    echo "storage_faults: outage of ${OUTAGE_S} s, cap $CAP, feed at $OUTAGE_RATE/s, in $WORK"
    "$BUILD/storage_feed" -r "$SOCK" 0 "$OUTAGE_RATE" >"$FEED_OUT" 2>&1 &
    feed_pid=$!
    if ! start_storage "$storage_log"; then
        fail "storage_main did not start (see $storage_log)"
        return
    fi
    grep -q " storage_start .* cap=$CAP " "$storage_log" || fail "storage_start does not show cap=$CAP"
    if ! wait_feed_lines "seq_resume:" 1; then
        fail "no seq_resume line from the feed (see $FEED_OUT)"
        return
    fi

    sleep 2                  # normal logging first
    touch "$outage_flag"     # every segment write fails from here
    sleep "$OUTAGE_S"
    rm -f "$outage_flag"     # the card "comes back"
    sleep 3                  # the backlog commits; the next record goes in behind the GAP

    kill -TERM "$feed_pid"
    wait "$feed_pid"
    local feed_status=$?
    feed_pid=""
    stop_storage -TERM "$storage_log"
    [[ "$feed_status" -eq 0 ]] || fail "storage_feed exited $feed_status"

    local sent_line refused
    sent_line="$(grep "^sent " "$FEED_OUT" | tail -n 1)"
    if [[ ! "$sent_line" =~ ^sent\ ([0-9]+)\ records,\ seq\ ([0-9]+)\.\.([0-9]+)$ ]]; then
        fail "no 'sent N records, seq A..B' line from the feed"
        return
    fi
    sent_total="${BASH_REMATCH[1]}"
    sent_first="${BASH_REMATCH[2]}"
    sent_last="${BASH_REMATCH[3]}"
    refused="$(grep " storage_stop " "$storage_log" | grep -o "refused=[0-9]*" | cut -d= -f2)"
    if [[ -z "$refused" || "$refused" -eq 0 ]]; then
        fail "nothing was refused: the outage was too short to fill cap $CAP (need SECONDS * $OUTAGE_RATE > $CAP)"
        return
    fi

    # Storage's own events.
    local percent
    for percent in 50 75 90; do
        grep -q " storage_backlog percent=$percent " "$storage_log" \
            || fail "no storage_backlog percent=$percent"
    done
    local queue_full write_failed recovered
    queue_full="$(grep -c " storage_degraded reason=queue_full" "$storage_log")"
    write_failed="$(grep -c " storage_degraded reason=write_failed" "$storage_log")"
    recovered="$(count_event storage_recovered "$storage_log")"
    (( queue_full == 1 )) || fail "storage_degraded reason=queue_full logged $queue_full times, not once"
    (( write_failed >= 1 )) || fail "no storage_degraded reason=write_failed during the outage"
    (( recovered >= 1 )) || fail "no storage_recovered after the outage"

    # The log: one GAP covering exactly the refused readings, every
    # accepted reading stored, nothing lost.
    if ! verify_out="$("$BUILD/log_verify" --sent "$sent_first..$sent_last" "$LOG_DIR")"; then
        fail "log_verify --sent: $(echo "$verify_out" | tr '\n' ' ')"
        return
    fi
    [[ "$(verify_field gaps)" -eq 1 ]] || fail "gaps=$(verify_field gaps), expected exactly 1"
    [[ "$(verify_field gap_readings)" -eq "$refused" ]] \
        || fail "GAP covers $(verify_field gap_readings) readings, but $refused were refused"
    [[ "$(verify_field data)" -eq $((sent_total - refused)) ]] \
        || fail "data=$(verify_field data), expected sent - refused = $((sent_total - refused))"
    [[ "$(verify_field lost)" -eq 0 ]] || fail "lost=$(verify_field lost)"
    echo "outage: $sent_line; refused=$refused queue_full=$queue_full write_failed=$write_failed" \
         "recovered=$recovered"
    echo "outage: $(echo "$verify_out" | sed -n 2,3p | tr '\n' ' ')"
}

# recovery ROUNDS (see the header).
run_recovery() {
    round="setup"
    local setup_log="$WORK/setup.log"
    echo "storage_faults: $ROUNDS recovery rounds on a $RECOVERY_RECORDS-record segment in $WORK"
    # Fill one segment fast: big batches, so the fill isn't 1375 fsyncs.
    STORAGE_OPTS=(-n 8192)
    if ! start_storage "$setup_log"; then
        fail "storage_main did not start (see $setup_log)"
        return
    fi
    # -r: storage_start is logged before storage.sock is bound, so the
    # feed must retry its connect; it still exits after COUNT records.
    # 20000/s keeps a slow card from filling the 1 MB buffer (no refusals).
    if ! "$BUILD/storage_feed" -r "$SOCK" "$RECOVERY_RECORDS" 20000 >"$WORK/fill.out" 2>&1; then
        fail "the fill feed failed (see $WORK/fill.out)"
        return
    fi
    stop_storage -TERM "$setup_log"
    local segment segment_bytes segments
    # Bash expands the glob in sorted order, so the last name is the newest day.
    segments=("$LOG_DIR"/log-*.bin)
    segment="${segments[-1]}"
    segment_bytes="$(stat -c %s "$segment" 2>/dev/null || echo 0)"
    if (( segment_bytes < 2000000 )); then
        fail "the segment holds only $segment_bytes bytes, not a full day (see $setup_log)"
        return
    fi
    echo "recovery: $(basename "$segment") holds $segment_bytes bytes"

    STORAGE_OPTS=()
    local recover_list=() scan_list=() start_list=()
    for round in $(seq 1 "$ROUNDS"); do
        local round_log="$WORK/round-$round.log"
        local round_feed="$WORK/feed-$round.out"
        # A crash with a torn tail: no marker, and the last record cut short.
        rm -f "$LOG_DIR/clean_shutdown"
        truncate -s -10 "$segment"
        # The feed is already waiting (it retries every 100 ms, like the
        # hub), so first_accept measures storage, not the script.
        "$BUILD/storage_feed" -r "$SOCK" 20 50 >"$round_feed" 2>&1 &
        feed_pid=$!
        if ! start_storage "$round_log"; then
            fail "storage_main did not start (see $round_log)"
            return
        fi
        # The feed exits once its 20 records are sent.
        for _ in $(seq 1 50); do
            kill -0 "$feed_pid" 2>/dev/null || break
            sleep 0.1
        done
        if kill -0 "$feed_pid" 2>/dev/null; then
            fail "the feed did not finish (see $round_feed)"
            kill -KILL "$feed_pid"
        fi
        wait "$feed_pid" 2>/dev/null
        feed_pid=""
        stop_storage -TERM "$round_log"

        local recover_ms since_scan_ms since_start_ms
        recover_ms="$(grep " storage_start " "$round_log" | grep -o "recover_ms=[0-9]*" | cut -d= -f2)"
        since_scan_ms="$(grep " first_accept " "$round_log" | grep -o "since_scan_ms=[0-9]*" | cut -d= -f2)"
        since_start_ms="$(grep " first_accept " "$round_log" | grep -o "since_start_ms=[0-9]*" | cut -d= -f2)"
        grep -q " unclean_shutdown" "$round_log" || fail "no unclean_shutdown logged"
        grep -q " recovery_event .*records_removed=1" "$round_log" \
            || fail "no recovery_event with records_removed=1"
        if [[ -z "$recover_ms" || -z "$since_scan_ms" ]]; then
            fail "no recover_ms or first_accept line (see $round_log)"
            continue
        fi
        (( recover_ms < 1000 )) || fail "recover_ms=$recover_ms, target < 1000"
        (( since_scan_ms < 1000 )) || fail "since_scan_ms=$since_scan_ms, target < 1000"
        recover_list+=("$recover_ms")
        scan_list+=("$since_scan_ms")
        start_list+=("$since_start_ms")
        echo "round $round: recover_ms=$recover_ms first_accept since_scan_ms=$since_scan_ms" \
             "since_start_ms=$since_start_ms"
    done

    round="end"
    verify_out="$("$BUILD/log_verify" "$LOG_DIR")" \
        || fail "log_verify: $(echo "$verify_out" | tr '\n' ' ')"
    if (( ${#recover_list[@]} > 0 )); then
        echo "recovery: recover_ms $(p50_max "${recover_list[@]}");" \
             "first_accept since_scan_ms $(p50_max "${scan_list[@]}");" \
             "since_start_ms $(p50_max "${start_list[@]}")"
    fi
}

case "$MODE" in
    inject)
        run_inject
        finish "$ROUNDS inject $FAULT_OP rounds"
        ;;
    outage)
        run_outage
        finish "outage cap=$CAP for $OUTAGE_S s"
        ;;
    recovery)
        run_recovery
        finish "$ROUNDS recovery rounds"
        ;;
esac

echo "storage_faults: $ROUNDS $MODE rounds in $WORK"
# One feed for the whole run, acting as a hub that keeps running while
# storage restarts (-r): it waits for storage itself and keeps its counter.
"$BUILD/storage_feed" -r "$SOCK" 0 "$FEED_RATE" >"$FEED_OUT" 2>&1 &
feed_pid=$!
rounds_done=0
for round in $(seq 1 "$ROUNDS"); do
    round_log="$WORK/round-$round.log"

    # 1. Start storage.
    if ! start_storage "$round_log"; then
        fail "storage_main did not start (see $round_log)"
        break
    fi

    # 2. Every real start follows a clean stop (a SIGTERM round, or the
    #    recovery pass after a kill -9), so none may report unclean_shutdown.
    if grep -q " unclean_shutdown" "$round_log"; then
        fail "unclean_shutdown logged after a clean stop"
    fi

    # 3. Wait for the feed to reconnect (its seq_resume line for this
    #    round), and check the reply continues exactly after what is on disk.
    if ! wait_feed_lines "seq_resume:" "$round"; then
        fail "no seq_resume line from the feed (see $FEED_OUT)"
        break
    fi
    check_resume

    # 4. Kill storage at a random moment while the feed runs, and wait for
    #    the feed to notice (its "storage gone ..." line for this round).
    #    kill9: 1.0-2.9 s, so kills land anywhere in storage's 1 s flush
    #    cycle (an earlier kill never sees a commit); sigterm: 0.1-0.9 s.
    if [[ "$MODE" == "kill9" ]]; then
        sleep "$((1 + RANDOM % 2)).$((RANDOM % 10))"
    else
        sleep "0.$((RANDOM % 9 + 1))"
    fi
    stop_storage "$SIGNAL" "$round_log"
    if ! wait_feed_lines "storage gone" "$round"; then
        fail "the feed did not notice storage stop (see $FEED_OUT)"
        break
    fi
    gone_seq="$(grep "^storage gone after seq" "$FEED_OUT" | tail -n 1 | grep -o '[0-9]*$')"

    # 5. kill9 only: a recovery pass before verifying (PF-05), so a torn
    #    tail that recovery legally cuts isn't reported. The feed is paused
    #    (SIGSTOP) so it can't connect; storage_start means recovery is done.
    if [[ "$MODE" == "kill9" ]]; then
        recover_log="$WORK/recover-$round.log"
        kill -STOP "$feed_pid"
        if ! start_storage "$recover_log"; then
            fail "recovery storage_main did not start (see $recover_log)"
            break
        fi
        grep -q " unclean_shutdown" "$recover_log" || fail "no unclean_shutdown logged after a kill -9"
        grep -qE " recovery_event .*records_removed=[1-9]" "$recover_log" && torn_cuts=$((torn_cuts + 1))
        stop_storage -TERM "$recover_log"
    fi

    # 6. Verify the log on disk. The feed started on an empty log, so it
    #    has sent seqs 0..gone_seq: the log can't cover more than that.
    verify_out="$("$BUILD/log_verify" "$LOG_DIR")"
    verify_status=$?
    if [[ "$verify_status" -ne 0 ]]; then
        fail "log_verify: $(echo "$verify_out" | tr '\n' ' ')"
    elif [[ -z "$gone_seq" ]]; then
        fail "the feed sent nothing this round (see $FEED_OUT)"
    else
        held=$(( $(verify_field data) + $(verify_field gap_readings) ))
        (( held <= gone_seq + 1 )) || fail "log covers $held seqs; the feed sent only $((gone_seq + 1))"
        if [[ "$MODE" == "sigterm" && "$(verify_field gap_readings)" -ne 0 ]]; then
            fail "gap_readings=$(verify_field gap_readings) after a clean SIGTERM"
        fi
    fi
    expected_resume="$(verify_field last_seq)"
    echo "round $round: $(echo "$verify_out" | sed -n 2p)"
    [[ "$MODE" == "kill9" ]] && kill -CONT "$feed_pid"
    rounds_done=$round
done

# Settle and the final check (settle() above), then the summary.
if [[ "$rounds_done" -eq "$ROUNDS" ]]; then
    settle $((ROUNDS + 1))
fi
if [[ "$MODE" == "kill9" ]]; then
    echo "kill9: $torn_cuts of $rounds_done recovery passes cut a torn tail (records_removed > 0)"
fi
finish "$ROUNDS $MODE rounds"
