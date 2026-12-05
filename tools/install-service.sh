#!/usr/bin/env bash
# install-service.sh: install tools/green-thumb.service as the systemd unit
# (Mechanism E, step E9; Sensor-Pipeline.md, "Install on the Pi").
#
# Replaces the hand-typed `sed ... | sudo tee ...` line. It fills in @REPO@
# (the repo this script sits in) and @USER@ (the user running it) itself,
# so nothing with #, @ or $ has to be typed. The unit is built in a
# temporary file and checked before anything is installed: a failed step
# leaves the installed unit untouched (a failed sed piped into tee would
# have emptied it).
#
# Checks, in order; the first failure stops it before installing:
#   1. no @REPO@ or @USER@ placeholder is left;
#   2. ExecStart's program exists (run `make supervisor` first);
#   3. KillMode=mixed, so the supervisor stops its children in order (E10);
#   4. the user is in group i2c (the sensors open /dev/i2c-1).
# Then it copies the unit into /etc/systemd/system, runs daemon-reload, and
# prints the settings systemd now uses. It never starts, stops, enables or
# disables the service: those stay separate systemctl commands.
#
# Linux only (the Pi; WSL for --check).
#
# Usage: tools/install-service.sh [--check]
#   --check  build and check only, print the unit's key lines, install
#            nothing (no sudo)
set -u

check_only=0
case "${1:-}" in
    "")      ;;
    --check) check_only=1 ;;
    *)       echo "usage: $0 [--check]" >&2; exit 2 ;;
esac

# The repo is the folder above this script's tools/ folder, as an absolute
# path (cd there, then pwd prints where we are).
repo_dir="$(cd "$(dirname "$0")/.." && pwd)"
service_user="$(id -un)"
template="$repo_dir/tools/green-thumb.service"
installed_unit="/etc/systemd/system/green-thumb.service"

# Print why, say nothing was installed, and stop.
fail() {
    echo "install-service: $1" >&2
    echo "install-service: nothing installed" >&2
    exit 1
}

[ -r "$template" ] || fail "can't read $template"

# Build the unit in a temporary file. `trap ... EXIT` removes it however
# the script ends, including through fail().
generated_unit="$(mktemp)" || fail "can't make a temporary file"
trap 'rm -f "$generated_unit"' EXIT
sed "s#@REPO@#$repo_dir#g; s#@USER@#$service_user#g" "$template" > "$generated_unit" \
    || fail "sed failed on $template"

# 1. Every placeholder filled in.
if grep -q -e '@REPO@' -e '@USER@' "$generated_unit"; then
    fail "a placeholder is left in the unit (is the repo path unusual?)"
fi

# 2. The program ExecStart runs exists: the first word after "ExecStart=".
start_program="$(sed -n 's/^ExecStart=\([^ ]*\).*/\1/p' "$generated_unit")"
[ -n "$start_program" ] || fail "no ExecStart= line in $template"
[ -x "$start_program" ] || fail "$start_program is missing: run 'make supervisor' first"

# 3. The ordered stop (E10, 2026-12-03).
grep -qx 'KillMode=mixed' "$generated_unit" \
    || fail "KillMode is not mixed in $template (git pull?)"

# 4. Group i2c: `id -nG` lists the user's groups on one line; tr puts one
# per line so grep -x can match the whole name.
id -nG "$service_user" | tr ' ' '\n' | grep -qx 'i2c' \
    || fail "user $service_user is not in group i2c"

echo "install-service: unit checked:"
grep -E '^(ExecStart|User|KillMode)=' "$generated_unit"

if [ "$check_only" -eq 1 ]; then
    echo "install-service: --check: nothing installed"
    exit 0
fi

# install copies the file and sets its mode (0644: readable by everyone,
# as systemd expects) in one step.
sudo install -m 0644 "$generated_unit" "$installed_unit" \
    || fail "couldn't copy the unit to $installed_unit"
sudo systemctl daemon-reload \
    || { echo "install-service: unit installed, but daemon-reload failed" >&2; exit 1; }

echo "install-service: installed $installed_unit; systemd now uses:"
systemctl show green-thumb -p User -p KillMode
echo "install-service: not started; to start: sudo systemctl start green-thumb"
