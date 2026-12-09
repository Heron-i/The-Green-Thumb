"""Calibration statistics from the 48 h soak CSVs (made by decode_logs.py).

Prints the numbers notes/Calibration.md uses to set the plant-care thresholds:
  noise  : soil peak-to-peak and standard deviation within each full hour (sets the hysteresis)
  drying : robust soil drying rate in raw counts per day (sets the per-plant dry line)
  light  : lux-hours per UTC day, and whether the day is complete (checks the light targets)
Soil readings above VALID_MAX (Adafruit's ~2000 "very wet" top) are left out and counted.
Lux = raw / 1.2, the same formula as gt_light_raw_to_lux.
Usage: python soil_stats.py <readings_dir>
"""
import csv, datetime as dt, os, statistics, sys

VALID_MAX = 2000
LIGHT_PERIOD_H = 1.0 / 3600.0

def load(path, value_col):
    with open(path, newline="") as f:
        return [(int(row["epoch_us"]), int(row[value_col])) for row in csv.DictReader(f)]

def utc(ts_us):
    return dt.datetime.fromtimestamp(ts_us / 1e6, dt.timezone.utc)

def theil_sen(points):
    """Median of every pairwise slope: one outlier can't drag it like least squares."""
    slopes = []
    for i in range(len(points)):  # every pair (i, j) with i < j is tried once
        for j in range(i + 1, len(points)):
            dx = points[j][0] - points[i][0]
            if dx > 0:
                slopes.append((points[j][1] - points[i][1]) / dx)
    return statistics.median(slopes)

def main(readings_dir):
    soil = load(os.path.join(readings_dir, "soil_readings.csv"), "soil_raw")
    light = load(os.path.join(readings_dir, "light_readings.csv"), "light_raw")

    valid = [(ts, v) for ts, v in soil if v <= VALID_MAX]
    print(f"soil readings={len(soil)} out_of_range={len(soil) - len(valid)} (>{VALID_MAX})")
    values = [v for _, v in valid]
    print(f"soil min={min(values)} median={statistics.median(values)} max={max(values)}")

    hours = {}
    for ts, v in valid:
        hours.setdefault(ts // 3_600_000_000, []).append(v)
    full = [h for h in hours.values() if len(h) >= 55]   # an hour with nearly all 60 readings
    ptp = sorted(max(h) - min(h) for h in full)
    sds = sorted(statistics.pstdev(h) for h in full)
    print(f"noise hours={len(full)} peak_to_peak median={statistics.median(ptp)} "
          f"p90={ptp[int(0.9 * (len(ptp) - 1))]} max={ptp[-1]}")
    print(f"noise sd median={statistics.median(sds):.1f} max={sds[-1]:.1f}")

    # Hourly medians keep the fit cheap and ignore single-reading dips.
    t0 = valid[0][0]
    hourly = [((min(ts for ts, _ in valid if ts // 3_600_000_000 == key) - t0) / 86_400e6,
               statistics.median(vals)) for key, vals in sorted(hours.items())]
    rate = theil_sen(hourly)
    print(f"drying rate={rate:.1f} raw/day over {hourly[-1][0]:.2f} days "
          f"(first hour median={hourly[0][1]}, last={hourly[-1][1]})")

    days = {}
    for ts, raw in light:
        day = days.setdefault(utc(ts).date(), [0.0, 0])
        day[0] += raw / 1.2 * LIGHT_PERIOD_H
        day[1] += 1
    for day, (lux_hours, count) in sorted(days.items()):
        print(f"light {day} lux_hours={lux_hours:.0f} covered={100.0 * count / 86400:.1f}%")

if __name__ == "__main__":
    main(sys.argv[1])
