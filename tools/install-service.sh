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
#   2b. build/plant_notify exists too (ExecStart's -N starts it);
#   2c. build/web_server and its page (build/web/index.html) exist too
#       (ExecStart's -W starts the dashboard);
#   3. KillMode=mixed, so the supervisor stops its children in order (E10);
#   4. the user is in group i2c (the sensors open /dev/i2c-1);
#   5. the SMS settings file (/etc/green-thumb/sms.conf, see LoadCredential=
#      in the unit): if it exists it must be owned by root with mode 600
#      (only root reads it; systemd hands a copy to the service alone). If
#      it is missing, the LoadCredential= line is left out of the installed
#      unit (with it, systemd would refuse to start the whole service) and
#      the notifier runs without sending: a warning says so. Its folder
#      /etc/green-thumb should be root's, mode 755, so this check can see
#      the file without sudo.
# Then it copies the unit into /etc/systemd/system, runs daemon-reload, and
# prints the settings systemd now uses. It never starts, stops, enables or
# disables the service: those stay separate systemctl commands.
# Last it prints the dashboard's address, built from this Pi's own hostname
# and the -W port, so it is right on any Pi (and a QR code of it, if the
# qrencode program is installed).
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

# 2b. The notifier the supervisor starts with -N (make supervisor builds it).
[ -x "$repo_dir/build/plant_notify" ] \
    || fail "$repo_dir/build/plant_notify is missing: run 'make supervisor' first"

# 2c. The dashboard the supervisor starts with -W, and its page files.
[ -x "$repo_dir/build/web_server" ] \
    || fail "$repo_dir/build/web_server is missing: run 'make supervisor' first"
[ -r "$repo_dir/build/web/index.html" ] \
    || fail "$repo_dir/build/web/index.html is missing: run 'make supervisor' first"

# Print the dashboard's address: this Pi's hostname + ".local" (mDNS, which
# Raspberry Pi OS answers through avahi) and the port after -W in ExecStart.
print_dashboard_address() {
    local web_port
    web_port="$(sed -n 's/^ExecStart=.* -W \([0-9]*\) .*/\1/p' "$generated_unit")"
    [ -n "$web_port" ] || return 0
    local address="http://$(hostname).local:$web_port"
    echo "install-service: dashboard (phone or computer on the same Wi-Fi): $address"
    echo "install-service:   if .local doesn't open, use the Pi's IP instead: hostname -I"
    if command -v qrencode >/dev/null 2>&1; then
        qrencode -t ansiutf8 "$address"
    fi
}

# 3. The ordered stop (E10, 2026-12-03).
grep -qx 'KillMode=mixed' "$generated_unit" \
    || fail "KillMode is not mixed in $template (git pull?)"

# 4. Group i2c: `id -nG` lists the user's groups on one line; tr puts one
# per line so grep -x can match the whole name.
id -nG "$service_user" | tr ' ' '\n' | grep -qx 'i2c' \
    || fail "user $service_user is not in group i2c"

# 5. The SMS settings: the path after "sms:" on the LoadCredential= line.
# stat -c '%U %a' prints the owner's name and the mode in octal (600).
sms_conf="$(sed -n 's/^LoadCredential=sms:\(.*\)$/\1/p' "$generated_unit")"
if [ -n "$sms_conf" ] && [ -e "$sms_conf" ]; then
    sms_owner_mode="$(stat -c '%U %a' "$sms_conf")" || fail "can't stat $sms_conf"
    [ "$sms_owner_mode" = "root 600" ] \
        || fail "$sms_conf is '$sms_owner_mode', want 'root 600' (sudo chown root:root, sudo chmod 600)"
elif [ -n "$sms_conf" ]; then
    echo "install-service: WARNING: $sms_conf not found (or /etc/green-thumb not readable):" >&2
    echo "install-service:   installing without LoadCredential=; plant_notify will log texts" >&2
    echo "install-service:   (notify_config_missing) but send none until it exists" >&2
    sed -i '/^LoadCredential=sms:/d' "$generated_unit" || fail "sed failed on $generated_unit"
fi

echo "install-service: unit checked:"
grep -E '^(ExecStart|User|KillMode|StateDirectory|LoadCredential)=' "$generated_unit"

if [ "$check_only" -eq 1 ]; then
    echo "install-service: --check: nothing installed"
    print_dashboard_address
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
print_dashboard_address
