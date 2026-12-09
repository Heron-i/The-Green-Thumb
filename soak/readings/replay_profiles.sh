#!/bin/sh
# Replay the 48 h soak log through plant_analyze for the calibrated
# defaults and a set of plant profiles (notes/Calibration.md, "Validation").
# Run from the repo root after `make plant_analyze`:
#   sh soak/readings/replay_profiles.sh [LOG_DIR]
# LOG_DIR defaults to soak/plantpi-48h. On the /mnt/c checkout each replay
# takes about a minute; a copy on WSL's own disk (cp -r soak/plantpi-48h
# /tmp/) is much faster. Prints the default run's alert and SUMMARY lines,
# then one line per profile: its thresholds and its alert counts.
# Watering interval changes only the soil lines and the light choice only
# the light target, so the two are varied separately.
log_dir=${1:-soak/plantpi-48h}
tool=./build/plant_analyze

echo "== defaults (7 days, indirect) =="
"$tool" "$log_dir" | grep -v '^HOUR'

# One summary line for plant_analyze run with the given profile options.
profile_line() {
    label=$1
    shift
    "$tool" "$@" "$log_dir" | awk -v label="$label" '
        / alerts soil_dry /                   { dry = $3 }
        / alerts soil_overwatered /           { wet = $3 }
        / alerts low_light /                  { low = $3 }
        / alerts analysis_insufficient_data / { insufficient = $3 }
        / thresholds dry_raw=/                { lines = $2 " " $3 " " $5 }
        END { printf "%-20s %s soil_dry=%s overwatered=%s low_light=%s insufficient=%s\n",
                     label, lines, dry, wet, low, insufficient }'
}

echo "== watering interval (light indirect) =="
for days in 1 2 3 4 14 30; do
    profile_line "D=$days" -D "$days" -L indirect
done

echo "== light choice (7 days) =="
for light in dark full; do
    profile_line "L=$light" -D 7 -L "$light"
done
