# Calibration and plant-care thresholds

This file explains where every plant-care alert threshold comes from, how each was set, and how to reproduce the numbers. Thresholds were set 2026-12-09 and replace the placeholders from 2026-12-04. The code is `include/analysis/analysis.h` (calibration constants and defaults) and `src/web/plant_profile.c` (per-plant lines and light targets).

**Status:** the soil thresholds rest on two measured calibration points (open air, watered pot) and the 48 h soak. The third point, **dry soil, is estimated, not measured**: see *Dry soil* below. Everything that depends on it is marked so.

## 1. Soil calibration points

Probe: Adafruit STEMMA capacitive sensor, rosemary pot, probe in its soak position. Method: `soil_probe -n 30 -p 1000` (30 readings, 1 s apart), as DESIGN.md *Sensor accuracy → Soil calibration points* asks.

| Point | Min | Mean | Max | CV | Source | Constant |
|---|---|---|---|---|---|---|
| Open air | 335 | 340.7 | 342 | 0.57% | Measured 2026-12-05 (SoakTargets.md O6) | `GT_SOIL_CAL_AIR_RAW` 341, `GT_SOIL_CAL_AIR_MAX_RAW` 342 |
| Watered pot | 966 | 1002.3 | 1016 | 1.99% | Measured 2026-12-05 (SoakTargets.md O6) | `GT_SOIL_CAL_WET_MIN_RAW` 966, `GT_SOIL_CAL_WET_RAW` 1002, `GT_SOIL_CAL_WET_MAX_RAW` 1016 |
| Dry potting mix | — | **450 (estimated)** | — | — | Not measured: see below | `GT_SOIL_CAL_DRY_RAW` 450 |

**Dry soil.** The dry run was owed after the soak ("once the top 2–3 cm is dry") and was not taken. 450 is an estimate:
- It sits more than 100 counts (3× the soak's p90 hourly noise of 35) above the open-air maximum of 342. Probe-out-of-soil can therefore never look like dry soil.
- It sits inside Adafruit's range for real soil (about 300–500, depending on how packed it is).

The estimate's only uses are the floor of the dry line (450 + 70 = 520) and the span that the watering detector measures a rise against. DESIGN.md's non-overlap check (air < dry < watered) holds for the estimate, but is **not demonstrated** until the dry run is taken. To replace it:
1. Run `./build/soil_probe -n 30 -p 1000` on a dry pot.
2. Set `GT_SOIL_CAL_DRY_RAW` to the mean.
3. Rerun the tests: PSL-03 pins the floor and will show which expected values move.

**Out-of-range readings.** The soak stored 3 soil readings near 33,700 (max 33,751), far above Adafruit's top of about 2,000. The analysis engine now skips any soil reading above `GT_SOIL_RAW_VALID_MAX` (2000) and counts it in `soil_out_of_range`. The web dashboard's daily soil counts skip them too. The watering detector already rejected them as spikes.

## 2. Soak measurements (48 h, 2026-12-05 22:37 to 12-07 23:00 local, watered once at the start)

Reproduce: `python soak/readings/soil_stats.py soak/readings`. It uses the CSVs that `decode_logs.py` made from `soak/plantpi-48h`.

```
soil readings=2903 out_of_range=3 (>2000)
soil min=792 median=933.0 max=1015
noise hours=48 peak_to_peak median=29.0 p90=35 max=146
noise sd median=6.7 max=18.1
drying rate=-37.6 raw/day over 1.97 days (first hour median=959, last=889.0)
light 2026-12-06 lux_hours=13369 covered=76.5%
light 2026-12-07 lux_hours=22679 covered=100.0%
light 2026-12-08 lux_hours=58 covered=25.1%
```

**Noise:**
- This is the spread of readings within each full hour.
- The typical hour spans 29 counts, and 9 hours in 10 span 35 or less.
- The worst hour (146) holds the single 792 dip.

**Drying rate:**
- This is a Theil–Sen fit over the hourly medians, chosen so one odd hour can't pull it.
- The pot lost 37.6 counts a day.
- The first and last readings alone (950 → 906) suggest 22 a day, but the first reading sits low against the rest of its hour.
- Caveat: this is 2 days from one pot, just after watering. Capacitive drying usually slows as soil dries, so a straight line overstates the loss over longer intervals. The dry lines below therefore err toward warning early.

**Light:**
- Only 2026-12-07 UTC is a complete day: 22,679 lux·h.
- The other two days are partial, and the analysis does not judge them.
- EVALUATION.md's 13,371 figure is the partial 12-06.

## 3. Thresholds

### Hysteresis: 70 raw counts (`GT_ANALYSIS_HYSTERESIS_RAW`)
This is 2 × the p90 hourly peak-to-peak noise (35). A pot hovering at a threshold therefore moves through the band only on a real change, not noise. It used to be 5% of the dry..wet span. It is now fixed because the span changes per plant: a 1-day plant's band would have shrunk to 8 counts, well inside the noise.

### Dry line: from the plant's watering interval (`gt_plant_soil_lines`)
The dry alert should fire about when the plant's watering interval runs out:

```
dry = 1002 − 38 × water_days          (watered pot, dried for water_days at the soak's rate)
held between 520 (estimated dry 450 + hysteresis)  and  932 (watered 1002 − hysteresis)
```

| Water every | Dry line | Notes |
|---|---|---|
| 1 day | 932 | 964 would sit inside the watered pot's noise: held at the ceiling |
| 2 days | 926 | |
| 3 days | 888 | |
| 7 days | 736 | The analysis default (`GT_ANALYSIS_SOIL_DRY_RAW`) |
| 10 days | 622 | |
| 12 days | 546 | |
| 13–60 days | 520 | Held at the floor: soil that is truly dry always alerts |

### Wet (overwatered) line
The rule is unchanged: above the line without a break for 48 h. The line depends on the interval:
- **4–60 days: 966**, the bottom of the calibrated watered range. A pot that stays as wet as just after watering for 2 days isn't draining. In the soak, the reading fell below 966 within the first hour.
- **1–3 days: 1086**, the top of the watered range (1016) plus hysteresis. A plant watered every 1–3 days is meant to stay that wet, so only a reading beyond anything a watered pot gave counts.

Clearing is unchanged: below the line minus the hysteresis.

### Daily light targets (lux·h per day, by light choice)
These are unchanged (dark 1500, indirect 6000, full 15000), but they now have a stated basis. The University of Maryland Extension's light bands begin at about 25, 100 and 500 foot-candles: roughly 270 lux (low), 1,080 lux (medium) and 5,400 lux (high).
- **dark 1500** ≈ the low band's floor for about 5.5 h.
- **indirect 6000** ≈ the medium band's floor for about 5.5 h.
- **full 15000** ≈ the high band's floor for about 3 h, which is about the direct sun a window gets in winter.

These are minimums, meant to catch a plant that is clearly too dark for its choice. They are not growth targets. Limits:
- The BH1750 measures lux, not the light plants use (PAR). See DESIGN.md *Hardware and budget*.
- Sources disagree on where the bands start. The University of Minnesota Extension puts the low band at 50–250 fc.
- Only one complete soak day exists, so the targets are checked against one day (22,679 lux·h, which clears all three), not tuned on it.

### Missing data: 10% (`GT_ANALYSIS_INSUFFICIENT_PCT`)
Unchanged. A complete day needs at least 90% of its light readings. A day with less is reported as `analysis_insufficient_data` rather than judged, because a day's total is scaled up for its missing part, and 90% coverage caps that scale-up at ×1.11. The soak had 0 gaps (`log_verify` PASS, 0 lost), so the soak doesn't set this value. The limit on how much scaling we accept does.

## 4. Where the numbers are used

- **Web dashboard (`web_server`):** on start and after every plant save, `start_status` (`src/web/web_main.c`) takes the analysis defaults, then replaces:
  - the soil dry/wet lines with `gt_plant_soil_lines(water_days)`;
  - the light target with `gt_plant_light_target(light)`.
  
  The page draws the Soil card's Dry/Good/Wet gauge and its "dry below X, wet above Y" note from those lines (`web/app.js`). The alert texts print the threshold that fired (`src/web/notify_msg.c`). The setup form says the watering interval also sets the dry alert (`web/index.html`).
- **Watering detection:** a watering is a rise of 30% of the *calibrated* span, (1002 − 450) × 30% = 165 counts. It doesn't use the plant's lines, because a watering moves the reading by the same amount whatever the plant.
- **`plant_analyze`:**
  - With no options it uses the defaults (a 7-day "indirect" plant).
  - `-D days -L dark|indirect|full` replays exactly what the dashboard would use for that plant.
  - `-d/-w/-l/-i` override single values.
  - The SUMMARY prints the values used and where each came from.

## 5. Validation against the soak

Reproduce from the repo root (in WSL):
```
make plant_analyze
cp -r soak/plantpi-48h /tmp/
sh soak/readings/replay_profiles.sh /tmp/plantpi-48h
```
`plant_analyze` reads only record timestamps, with no clock, so the same log always gives the same output.

Results (2026-12-09):

| Profile | Dry / wet line | Light target | soil_dry | overwatered | low_light | insufficient |
|---|---|---|---|---|---|---|
| Default (7 d, indirect) | 736 / 966 | 6000 | 0 | 0 | 0 | 0 |
| 1 d, indirect | 932 / 1086 | 6000 | 1 | 0 | 0 | 0 |
| 2 d, indirect | 926 / 1086 | 6000 | 1 | 0 | 0 | 0 |
| 3 d, indirect | 888 / 1086 | 6000 | 1 | 0 | 0 | 0 |
| 4 d, indirect | 850 / 966 | 6000 | 0 | 0 | 0 | 0 |
| 14 d, indirect | 520 / 966 | 6000 | 0 | 0 | 0 | 0 |
| 30 d, indirect | 520 / 966 | 6000 | 0 | 0 | 0 | 0 |
| 7 d, dark | 736 / 966 | 1500 | 0 | 0 | 0 | 0 |
| 7 d, full | 736 / 966 | 15000 | 0 | 0 | 0 | 0 |

**Reading the table:**
- The rosemary is drought-tolerant: any interval of 4 days or more fits it. Those profiles give **0 alerts** over the soak, which meets DESIGN.md's false-alert target (*Plant-care alert correctness → False alerts*).
- Profiles of 1–3 days raise one `soil_dry`. That is a true alert, not a false one: the pot was watered once, then left for 2 days. A plant meant to be watered every 1–3 days would have been due by then.
- Neither the soak's 3 out-of-range readings nor its lowest hour raise anything. The single 792 reading stays above every line of 4 days or more.

## 6. What is still owed
- **A measured dry-soil point** to replace the 450 estimate (section 1).
- **A longer drying record** (a week or more without watering), to check the straight-line drying rate beyond 2 days.
- **More complete light days**, to check the light targets on more than one day.
- **The soil summary still counts out-of-range readings.** Its `HOUR` means and `WATERING` rises in `plant_analyze` include them, so the soak replay shows 3 "watering" rises that are really the 33,700 spikes, and a max hourly step of 548. Skipping them there too conflicts with SMH-08, which checks that the hourly stats handle the full 16-bit range (0 and 65,535). That needs a decision before changing either one.
