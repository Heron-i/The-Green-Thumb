# EVALUATION

Green Thumb runs four supervised processes (light sensor, soil sensor, hub, storage) on a Raspberry Pi 4. Mechanism D is a custom append-only storage layer, and Mechanism E is the split into separate processes under a supervisor. The numbers below come from the real Pi, from a 48 h soak at real sampling rates (light 1 Hz, soil once per 60 s) on 2026-12-05 to 12-07, plus short runs on 12-08/09. Every figure here is traceable to a log or CSV in `soak/`, `child_faults-*.csv`, or `notes/Sensor-Pipeline.md` (*C4 fault-isolation evaluation*).

## 1. Latency and timing

**Sampling jitter** is each read's lateness against its schedule, measured with `CLOCK_MONOTONIC` and logged as `sample_stats` every 10 min (light) and 60 min (soil). The DESIGN.md target is p99 < 10 ms.

| Condition | Source | Light p50 / p99 / max (µs) | Soil p99 (µs) |
|---|---|---|---|
| Idle, 48 h soak | 294 light and 51 soil windows | median of window p50 / p99: 107 / 139; worst window p99 1 921; largest single sample 10 711 | median window p99 88 (worst 2 058) |
| Idle, 21 min | 2 full windows, 12-08 | 104–113 / 156–455 / 177–1 626 | n/a |
| Loaded, 4 CPU hogs, 21 min | `stress-ng --cpu 4`, 3 windows | 135–137 / 543–625 / 580–2 618 | 2 284 (one window, idle and load mixed) |

No window's p99 passed 10 ms in either run (0 of 345 in the soak). One soak window had a single sample of 10.7 ms (Dec 7 21:57, p99 582 µs), which is the only value over the target. Load raises light's median by about 30 µs and p99 by 0.4 ms. The worst loaded sample (2.6 ms) is still four times under the target. The first loaded window includes about two minutes of idle time. Soil has only one loaded window and it covers both conditions, so soil's idle-vs-loaded split rests on the soak alone.

**Spacing of stored readings** (`log_verify --cadence`, soak): light 174 172 intervals between 989.6 and 1 010.3 ms with 2 off-period spacings; soil 2 902 intervals between 59 998.3 and 60 001.1 ms, 0 off-period.

**Commit latency (fsync)** is logged per batch (`storage_commit ... fsync_us=`).

| Condition | Commits | fsync p50 | p99 | max |
|---|---|---|---|---|
| Soak (idle) | 2 864 | 3.9 ms | 39.0 ms | 55.1 ms |
| Idle, 21 min | 21 | 3.8 ms | 20.5 ms | 20.5 ms |
| Loaded, 21 min | 23 | 3.2 ms | 10.2 ms | 10.2 ms |

fsync was not slower under CPU load; its slow commits fall mostly in the idle half. The spread comes from the microSD card's write behaviour, not from CPU. A separate run (not part of the soak) saw one 716 ms fsync, on the previous service instance, and it is excluded from the table above. Records per commit were 62–63, so a record becomes durable up to about 60 s after it is read (the T = 60 s batch window).

**Distributions (soak).** Most fsyncs are fast, with a thin slow tail:

| fsync_us bucket | < 3 ms | 3–4 ms | 4–6 ms | 6–10 ms | 10–20 ms | 20–40 ms | > 40 ms |
|---|---|---|---|---|---|---|---|
| Commits of 2 864 | 17 (0.6%) | 1 655 (57.8%) | 797 (27.8%) | 204 (7.1%) | 150 (5.2%) | 13 (0.5%) | 28 (1.0%) |

The light sensor's per-window p99 jitter (294 windows) falls in: under 200 µs in 268 windows, 200–500 µs in 18, 0.5–1 ms in 7, 1–10 ms in 1, and over 10 ms in none.

**Not measured:** one-way IPC latency per hop. The planned UDS ping-pong benchmark was never built, so DESIGN.md's p50 < 50 µs target is unverified (see Limitations).

## 2. CPU and memory

`tools/soak_monitor.sh` sampled `/proc` every 60 s for 48.4 h (2 884 samples).

| Process | Avg CPU (% of one core) | RSS first / last / max (KB) |
|---|---|---|
| supervisor | 0.053 | 1 560 / 1 560 / 1 560 |
| storage | 0.038 | 1 596 / 1 612 / 1 612 |
| hub | 0.057 | 1 576 / 1 576 / 1 576 |
| light | 0.010 | 1 624 / 1 628 / 1 628 |
| soil | 0.025 | 1 552 / 1 552 / 1 552 |
| **total** | **0.18** | — |

Total CPU is about a tenth of the 2% target. Memory is flat: no process grew by more than 16 KB over 48 h, and each stays near 1.6 MB. SoC temperature stayed between 32.1 and 55.5 °C with `throttled=0x0` in every sample and NTP synced throughout. The log grew by 177 076 records, about 4.2 MB, which matches 2.1 MB per day.

For comparison, an idle `storage_main` with no traffic used 0.106 s of CPU in 300 s (0.035% of a core), so most of storage's cost is the process existing, not writing. CPU and RSS were not recorded during the `stress-ng` run.

## 3. Domain-specific metric: the light day/night cycle

The BH1750 raw count converts to lux as raw / 1.2. Over the soak the log shows a clean daily cycle.

| Local day (UTC-7) | Night level (raw) | Peak hour mean (raw ≈ lux) | Light total |
|---|---|---|---|
| Dec 6 | 0–2 | 6 675 ≈ 5 560 lux (13:00) | 13 371 lux·h |
| Dec 7 | 0 | 11 253 ≈ 9 380 lux (13:00) | 22 728 lux·h (to 23:00) |

Light rises from about 07:00 and falls to near zero by 17:00. The Dec 6 and Dec 7 totals differ by 70%, presumably because of weather, and the Dec 7 evening reads 11–12 raw against 2 on Dec 6, probably a lamp, which I did not verify. A daily total like this is what the analysis engine's low-light alert is built on. Its threshold is set by the plant's light choice: 1 500, 6 000 or 15 000 lux·h, with the basis given in `notes/Calibration.md`. Only Dec 7 UTC is a complete day (22 679 lux·h, by `soak/readings/soil_stats.py`), and it passes all three; the other two days are partial and are not judged. Soil moisture drifted from 950 to 906 raw (4.6% lower) in 48 h of an unwatered pot. It was a smooth decline with no steps, plus three out-of-range readings of about 33 700 and one dip to 792, which the analysis ignores as invalid. No watering happened during the soak, so the "drop between waterings" half of the metric was not exercised.

## 4. Fault injection and log excerpts

The C4 campaign ran on the Pi under the service at commit `eeb7161` (12-07): 200 `kill -9`, 80 `SIGSTOP`, 4 restart storms and 5 socket-cut runs, 17 runs in all. Each run ended with `log_verify --sent`.

| Run (n) | Detected | Restart to `child_ready` p50 / p99 (ms) | Contained |
|---|---|---|---|
| kill light / soil (50 each) | 100% | 1 013 / 1 101 and 1 553 / 1 612 | yes |
| kill hub / storage (50 each) | 100% | 1 103 / 1 104 and 1 043 / 1 097 | yes |
| stop (hang) any child (20 each) | 100% | timeout p50 4.1–4.6 s (max 5.1 s), then restart p50 1.0–1.5 s | yes |

- **Result:** 280 of 280 injections were detected, restarted and contained, and only the target's PID changed. 17 of 17 `log_verify` runs passed with `lost=0` and `corrupt_files=0`. 16 of 17 runs passed every check. Hangs were detected in 4.0–5.1 s, matching the 5 s heartbeat timeout.
- **No silent loss:** 50 hub kills lost 0 readings. Every storage fault left one `recovery_gap` (70 of 70, averaging about 19 readings, below the 64-record batch). A hub hang costs about 4.5 light readings, each stored as a GAP.
- **One failed check:** in `disconnect light 3 --hold 90`, one reconnect took 2 001 ms against the 2 000 ms target. Light retries only on its 1 s tick with a 2 s backoff cap. It is still open.
- **Restart storms:** a child that exits on every start (`storm soil 600`, `storm hub 600`) restarted 10 times with every gap within the 1 → 2 → 4 … 30 s policy. `child_degraded` was logged once at the 10th failure, and the other processes kept their PIDs and sampling.

Excerpts. The first is `child_faults.sh`'s CSV row for a hub disconnect; the second is the supervisor's startup sequence from the soak journal; the third is the ordered stop that ended the soak.

```
#1,hub,0,1796669456853425,1796669456883066,29,0,0,200,0,1,1        (detect 0 ms, reconnect 200 ms, contained=1)

1796531518145783 INFO supervisor sup_start bin=... log=/var/lib/plantpi run=/run/plantpi light=1 soil=1
1796531518247749 INFO supervisor child_ready child=storage pid=2508 since_start_ms=1
1796531518349559 INFO supervisor child_ready child=hub pid=2509 since_start_ms=102
1796531518864600 INFO supervisor child_ready child=soil pid=2512 since_start_ms=514

1796709651393183 INFO light light_stop counter=174173 sent=174173 refused=0 queued=0
1796709651394054 INFO hub hub_stop sent=177076 first_seq=0 last_seq=177075 refused=0 dropped=0
1796709651401354 INFO storage storage_stop clean=1 segment=log-20261208.bin last_seq=177075 committed=177076 refused=0
```

The soak itself ran 48.4 h with 0 `WARN` or `ERROR` lines and 0 restarts. `log_verify` gave PASS with 177 076 records sent, 0 lost, 0 gaps and 3 segments.

## 5. Mechanism comparisons

**Mechanism D: batching against fsync cost.** Each config was run for 5 min at 1 Hz on the SD card (about 290 records), by starting `storage_main -n N -t T`.

| Config | Commits per record | Commits at 1 Hz per day | fsync p50 / max | CPU in 300 s |
|---|---|---|---|---|
| N = 1, T = 1 s (fsync every record) | 290 / 290 | 86 400 | 3.5 ms / 22.1 ms (p99 14.2 ms) | 0.181 s |
| N = 64, T = 10 s | 26 / 286 | about 7 900 | 3.2 ms / 6.9 ms | about 0.128 s (see note) |
| N = 64, T = 60 s (chosen) | 5 / 290 | about 1 450 | 3.3 ms / 5.0 ms | 0.107 s |

Batching at N = 64 / T = 60 s cuts fsync calls by about 60× against per-record fsync. A single fsync costs the same (about 3 ms) in every config, so batching saves nothing per commit. What it saves is the number of times the SD card is written, which is the wear and total-time claim in DESIGN.md. CPU differs by only 0.07 s over 5 min, because it is dominated by the idle process (0.106 s). The cost of batching is durability delay: with T = 60 s a power cut can lose up to one batch (about 60 s), while per-record fsync would lose at most one record. B's run overlapped with a second, idle `storage_main` that I started by mistake, so its CPU figure is inferred from two overlapping `time` outputs and its fsync values may be slightly affected (an idle process does no fsync). A and C ran alone.

**Mechanism E: recovery with and without the supervisor.** With the supervisor, killing the hub 50 times gave 50 of 50 restarts, p50 1 103 ms, with 0 readings lost. Without the supervisor, I started `storage_main` and `hub_main` by hand on the Pi, confirmed the hub was running (`pgrep` showed pid 1825), then ran `kill -9` on it. Fifteen seconds later `pgrep -x hub_main` printed nothing, and storage's log ended with the line below, with no reconnect after it:

```
1796801132009595 INFO storage hub_connected resume_seq=none
1796801147196417 INFO storage hub_disconnected
```

The hub stayed down until someone restarted it, so sensors would have had nowhere to send readings and storage would have waited with nothing to write. The supervisor turns this into a restart about 1.1 s after the kill. This is a single run, and a kill is the easiest case. It does not show how the two compare for hangs, because a hung hub is not noticed at all without something watching heartbeats.

## 6. Limitations

- **IPC latency per hop was not measured** (no ping-pong benchmark), so the sensor-to-hub and hub-to-storage latency targets are unverified.
- **The loaded-CPU run was one 21 min `stress-ng` run at 4 cores,** not the several rates and 10 min steps planned, and CPU and RSS were not recorded during it. Storage write throughput stress steps (10×, 100×) and the 72 h target were not run (the soak was 48 h).
- **Power-pull and 50-kill storage tests** from the Mechanism D plan are only partly done. The campaign above covers `kill -9` and `SIGSTOP`, not unplugging the Pi.
- **Domain metric covers light only.** There was no watering during the soak, so soil moisture response to watering was not tested. The thresholds are now set from calibration and the soak (`notes/Calibration.md`), but the dry-soil calibration point is estimated, not measured, and the light targets are checked against a single complete day.
- **No real-time clock.** Without network time, timestamps are wrong after boot, and daily rollover and retention stop, so an offline stretch of several days goes into one segment file. A battery-backed RTC on the same I2C bus would fix both.
- **Remote alerts need a network.** No user alerts are built, and a local indicator would work offline.
- **The prototype is fragile:** exposed board, jumper wires and an unwaterproofed probe. Water, dust or handling can cause I2C errors. The ideal build (soldered joints, sealed enclosure) is in DESIGN.md.
- **Small samples and one device:** one Pi, one SD card, one plant, one sensor of each kind, and 21 min of load. SD-card write timing varies from card to card, so the fsync numbers may not transfer.
- **Open defect:** light's reconnect after a 90 s hold can take 2 001 ms.
