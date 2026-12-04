#!/usr/bin/env bash
# soak_monitor.sh: record the Pi's resource use during a soak, one CSV line
# per sample (SoakTargets.md L5, O4, O5; DESIGN.md Evaluation plan, CPU and
# Memory rows).
#
# Each line holds the time, NTP sync status, the service's state, the SoC
# temperature and throttle flags, free disk space and the size of the log,
# so soak_report.sh can check the CPU, memory, thermal, storage and
# rollover targets afterwards. Values are raw: this script computes no
# rates or pass/fail. A value it can't read (no vcgencmd in WSL, a process
# not running) is left empty, and sampling goes on.
#
# The header is written only when OUT_CSV doesn't exist yet, so a restarted
# monitor appends to the same file. Each sample is one append, so a monitor
# that is killed leaves only whole lines.
#
# OUT_CSV must not be inside LOG_DIR: storage scans that directory.
#
# It runs in the foreground. To keep it running after the SSH session
# closes, start it with setsid nohup (Sensor-Pipeline.md, "Soak monitor").
#
# Linux only (the Pi; WSL for a check with --once).
#
# Usage: tools/soak_monitor.sh [-i SECONDS] [--once] OUT_CSV [LOG_DIR]
#   -i SECONDS  time between samples (default 60)
#   --once      write one sample and exit
#   LOG_DIR     storage's log directory (default /var/lib/plantpi)
set -u

interval_seconds=60
once=0

# Print the usage line and stop with status 2 (wrong arguments).
usage() {
    echo "usage: $0 [-i SECONDS] [--once] OUT_CSV [LOG_DIR]" >&2
    exit 2
}

# Print why and stop with status 1.
fail() {
    echo "soak_monitor: $1" >&2
    exit 1
}

# Options come first; the first argument that isn't one is OUT_CSV.
# "$#" is the number of arguments left; shift drops the first ones.
while [ "$#" -gt 0 ]; do
    case "$1" in
        -i)     [ "$#" -ge 2 ] || usage; interval_seconds="$2"; shift 2 ;;
        --once) once=1; shift ;;
        -*)     usage ;;
        *)      break ;;
    esac
done
{ [ "$#" -ge 1 ] && [ "$#" -le 2 ]; } || usage
[[ "$interval_seconds" =~ ^[1-9][0-9]*$ ]] || usage
out_csv="$1"
log_dir="${2:-/var/lib/plantpi}"

[ -d "$log_dir" ] || fail "no log directory $log_dir"
# Absolute paths of both folders (cd there, then pwd prints where we are),
# so the check below can't be fooled by a relative path.
log_dir_absolute="$(cd "$log_dir" && pwd)" || fail "can't enter $log_dir"
csv_dir_absolute="$(cd "$(dirname "$out_csv")" && pwd)" \
    || fail "no folder for $out_csv (make it first)"
[ "$csv_dir_absolute" != "$log_dir_absolute" ] \
    || fail "$out_csv is inside the log directory; put it somewhere else"

# Clock ticks per second: the unit of the CPU columns added in M2
# (/proc/<pid>/stat). Read once; it doesn't change while the system runs.
clk_tck="$(getconf CLK_TCK)" || fail "getconf CLK_TCK failed"

# In a glob such as log-*.bin, nullglob makes "no match" an empty list
# instead of the pattern itself.
shopt -s nullglob

header="utc,epoch_s,uptime_s,clk_tck,ntp_sync,service,temp_c,throttled,disk_avail_kb,log_bytes,segments,newest_segment"

# "yes" or "no" from systemd's time service (O4); empty if timedatectl
# can't answer (WSL without systemd).
read_ntp_sync() {
    timedatectl show -p NTPSynchronized --value 2>/dev/null
}

# The green-thumb unit's state: active, inactive, failed, ...; empty without
# systemd. is-active exits nonzero when the unit isn't active, but its
# output is still the state, so only the output is kept.
read_service_state() {
    systemctl is-active green-thumb 2>/dev/null
}

# SoC temperature in °C. vcgencmd prints "temp=47.2'C"; sed keeps the
# number. If vcgencmd is missing or fails, fall back to the kernel's
# thermal zone, which reads millidegrees (47234 = 47.2 °C). Empty if
# neither is there.
read_temp_c() {
    local vcgencmd_output thermal_millidegrees
    local thermal_file=/sys/class/thermal/thermal_zone0/temp
    if vcgencmd_output="$(vcgencmd measure_temp 2>/dev/null)" \
            && [[ "$vcgencmd_output" =~ ^temp=([0-9.]+) ]]; then
        echo "${BASH_REMATCH[1]}"
    # -r first: a "<" from a missing file prints an error before any 2>
    # could hide it.
    elif [ -r "$thermal_file" ] && read -r thermal_millidegrees < "$thermal_file"; then
        awk -v millidegrees="$thermal_millidegrees" 'BEGIN { printf "%.1f\n", millidegrees / 1000 }'
    fi
}

# Throttle flags as hex, e.g. 0x0 (none) or 0x50005 (undervoltage and
# throttling now and since boot; DESIGN.md Power and SoC rows). vcgencmd
# prints "throttled=0x0"; only the hex is kept. Empty without vcgencmd.
read_throttled() {
    local vcgencmd_output
    if vcgencmd_output="$(vcgencmd get_throttled 2>/dev/null)" \
            && [[ "$vcgencmd_output" =~ ^throttled=(0x[0-9a-fA-F]+) ]]; then
        echo "${BASH_REMATCH[1]}"
    fi
}

# Free space, in kB, on the filesystem holding the log (O5). df -P prints
# one header line, then one line whose 4th column is "Available".
read_disk_avail_kb() {
    df -Pk "$log_dir" 2>/dev/null | awk 'NR == 2 { print $4 }'
}

# Append one sample to OUT_CSV. Fields are collected in an array (a bash
# list), then joined with commas: setting IFS (the separator bash puts
# between "${array[*]}" items) to "," inside ( ) changes it only there.
write_sample() {
    local epoch_s utc uptime_s segment_files log_bytes newest_segment
    epoch_s="$(date +%s)"
    # The same second as epoch_s, written as 2026-12-04T17:00:00Z.
    utc="$(date -u -d "@$epoch_s" +%Y-%m-%dT%H:%M:%SZ)"
    # /proc/uptime: seconds since boot (with decimals), then idle time.
    read -r uptime_s _ < /proc/uptime

    # Segment files only: log-YYYYMMDD.bin. .corrupt copies don't end in
    # .bin, so they aren't counted. The glob lists names in sorted order,
    # which for these names is date order, so the last one is the newest.
    segment_files=("$log_dir"/log-*.bin)
    log_bytes=0
    newest_segment=""
    if [ "${#segment_files[@]}" -gt 0 ]; then
        log_bytes="$(stat -c %s "${segment_files[@]}" 2>/dev/null \
            | awk '{ total += $1 } END { print total + 0 }')"
        newest_segment="${segment_files[-1]##*/}"
    fi

    local fields=(
        "$utc" "$epoch_s" "$uptime_s" "$clk_tck"
        "$(read_ntp_sync)" "$(read_service_state)"
        "$(read_temp_c)" "$(read_throttled)" "$(read_disk_avail_kb)"
        "$log_bytes" "${#segment_files[@]}" "$newest_segment"
    )
    (IFS=,; echo "${fields[*]}") >> "$out_csv" \
        || echo "soak_monitor: couldn't append to $out_csv" >&2
}

if [ ! -e "$out_csv" ]; then
    echo "$header" >> "$out_csv" || fail "can't write $out_csv"
fi
echo "soak_monitor: sampling every $interval_seconds s into $out_csv (log directory $log_dir)" >&2

# Each pass writes one sample, then waits. The time spent sampling makes
# the period slightly longer than interval_seconds; each line carries its
# own times, so that drift doesn't matter.
while true; do
    write_sample
    [ "$once" -eq 1 ] && break
    sleep "$interval_seconds"
done
