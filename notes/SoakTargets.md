# Soak Targets

The path from where Green Thumb stands on 2026-11-30 to **48 successful hours of unattended operation on the Pi**, the first full soak, and then to the **72 h soak** that [DESIGN.md](../DESIGN.md) *Evaluation plan* commits to. The targets come from DESIGN.md; the current state comes from [Sensor-Pipeline.md](Sensor-Pipeline.md) *Status* and [Pipeline-Findings.md](Pipeline-Findings.md). Tick items off here as they land; record results in Sensor-Pipeline.md's Status at the end of the day.

## Decisions (2026-11-30)
| # | Decision | What it means for the plan |
|---|---|---|
| D1 | **48 h is the first full soak; 72 h stays the goal.** DESIGN.md is not changed | Pass the 48 h soak, then run the 72 h soak against the same targets |
| D2 | **Both soaks run light + soil** | Rung 5 (soil on the Pi, needs the plant) and the soil reliability checks come before the soak |
| D3 | **Both soaks run under the supervisor** (full functionality, not a partial system) | Mechanism E (supervisor + heartbeats) must be built and tested before the soak |
| D4 | **PF-24: the hub writes a GAP** for a sensor's offline spell. **PF-23: fix** late timestamps on delayed readings | Both are code changes before the soak; the soak then allows no GAP-less loss from either |

**Owners (2026-12-01):** **Lily** builds Mechanism E first, then covers pipeline performance, light-sensor reliability, IPC and hub reliability, and storage / persistence. **Lucas** shows Mechanism D works, and covers soil, sensors and analysis, individual process termination, and the hardware and storage failure checks. Phases 4–6 are joint. DESIGN.md's *Ownership map* matches this split.

## Schedule and owners (decided 2026-12-04)
The remaining work, rebalanced so both partners get hands-on Pi time. Rule: an item that blocks the soak start has an early due date and a fallback; an item that doesn't block it can run while the soak does. The Pi is busy for the whole soak, so anything that needs the Pi must be done before it starts or after it ends.

| When | Lucas | Lily |
|---|---|---|
| **Before the soak, due Sat 12-05 12:00** | Rung 5 with the plant (C2) + O6 calibration; soil `sample_stats` (copy the light version's pattern: **ready to copy since 2026-12-04**, see C2); O7 decision. **✅ Rung 5 and soil `sample_stats` on the Pi 2026-12-05 (C6 S1, S2a–e); O6 air and wet done, dry after the soak; C6 S3 ✅ 2026-12-05 too** | PF-23 and PF-24 (L3); light `sample_stats` (L2); `soak_monitor.sh` (L5: code ✅ 2026-12-04, Pi check left); O1–O5. **✅ All done 2026-12-05** (Pi checks in L2, L3, L5, O4, O5) |
| **Before the soak, Sat 12-05 afternoon** | C4 fault-isolation runs (at least containment and restart time). **✅ Pre-soak part done 2026-12-05; the rest of C4 is after the soak (see C4)** | — |
| **Sat 12-05 afternoon, joint** | Phase 5 rehearsal (2–4 h) | Phase 5 rehearsal. **Skipped (decided 2026-12-05):** the long service runs of 12-04/05 covered it; the first 2–4 h of the soak are watched instead (see Phase 5) |
| **Soak start** | Sat 12-05 evening (Sun 12-06 morning at the latest) | |
| **During the soak (weekend, 12-05 to 12-07)** | `soak_report.sh` (Phase 4, moved from joint); the analysis engine as an offline tool that reads the log, like `log_verify` (**◐ built 2026-12-04 as `plant_analyze`; tests and the C3 fixes owed, see C3**); the domain-specific metric results | README; DESIGN.md update; EVALUATION.md sections that don't need soak data |
| **After the soak** | Run `soak_report.sh` and the analysis engine on the soak log | Pipeline evaluation runs (L5: IPC latency, throughput, the (N, T) comparison) |

**Fallbacks:**
- **Soil `sample_stats`** not done by 12-05 12:00: Lily adds it (it mirrors the light version).
- **C4** not done before the rehearsal: it moves to after the soak, and the soak starts anyway.
- **Rung 5 has no fallback:** D2 says both soaks run light + soil. If the plant setup isn't done by 12-05, either the soak waits or D2 is revisited (light only).
- **Analysis engine:** it doesn't block the soak, but TPD3 is due Wed 12-09, so it must be ready to run on the soak log by Mon 12-07.

## Where we are (2026-11-30)
- **Light sensor on the Pi:** `light_probe` checks 1–4 PASS; 300/300 reads; jitter p99 110 µs (limit 10 ms); raw count follows a hand cover.
- **Pipeline on the Pi (light → `hub_main` → `storage_main`):**
  - Rung 3: 10 min, 599 sent = 599 committed, `log_verify --sent` `lost=0`.
  - Rung 4: 49.5 s hub kill (no overflow, nothing lost), 267 s hub kill (GAP of 204; 353 data + 204 = 557 = the run length), 134 s hub `SIGSTOP` (no `sample_overrun`, backlog in within 1 s).
  - Rung 6 in effect (rungs 3–4 ran on the real hub and storage).
  - fsync on the Pi's SD card: 2.9–5.4 ms per commit.
- **Soil:** driver, loop and process built (S0–S3); `soil_probe` PASS on the Pi (2026-10-28). Rung 5 not run (needs the plant).
- **Supervisor (Mechanism E):** not built; `include/supervisor/supervisor.h` is a stub, and every `*_main.c` marks where its heartbeat goes. **Update 2026-12-02:** built and run end to end in WSL (steps E0–E9, see L1); the on-Pi run (E10) is set for 2026-12-03. **Update 2026-12-03:** E10 passed on the Pi under systemd; L1 is complete.
- **Not yet:** the longest continuous run is 10 min. No real hardware failure (I2C fault, unplug, storage kill) has been caused on the Pi yet.

## Soak targets
What a passing soak (48 h, then 72 h) must show. All rows are from DESIGN.md's *Evaluation plan* unless marked.

| Target | Measured by | Pass |
|---|---|---|
| No lost readings | `log_verify --sent A..B` from `hub_stop` | `PASS`, `lost=0`, 0 unexplained `seq` gaps |
| Every reading accounted for (added 2026-11-30) | each sensor's `*_stop counter=` vs. the log | per sensor: counter = data + GAP readings |
| No GAP-less losses (D4) | sensor offline spells and delayed readings | every offline spell has a hub GAP (PF-24); stored times within the ±10 ms claim even after a delay (PF-23) |
| I2C reliability | count `i2c_read_error` and skipped samples, per sensor | < 0.1% of samples skipped |
| Sampling jitter | deviation from schedule (light 1 s, soil 60 s) over the whole run | p99 < 10 ms |
| Soil stream | soil records in the log | one reading per 60 s, contiguous counters |
| Supervisor (D3) | supervisor log, heartbeats | every child heartbeating throughout; 0 `child_exit`, `heartbeat_timeout` or restarts in an undisturbed soak |
| CPU | `/proc/<pid>/stat` every 10–60 s | < 2% of one core, all processes together |
| Memory | `VmRSS` / `VmHWM` every 60 s | flat after warm-up, no upward trend in any process |
| Thermal | `vcgencmd measure_temp` / `get_throttled` every 60 s | no throttling events |
| Storage | `storage_commit` lines | fsync p99 steady; backlog stays 0; log grows ≈2.1 MB/day |
| Rollover | segment files and `segment_rollover` | a new `log-YYYYMMDD.bin` at each midnight UTC (two in 48 h, three in 72 h) |
| Clean end | `storage_stop` | `clean=1` |

## Open checks before the soak (added 2026-12-03)
Questions the code and docs don't settle yet. Each is a check on the Pi, not new code; if a check turns up a problem, it becomes a step in the owner's track.

| # | Question | Why it's open | Check on the Pi | Owner |
|---|---|---|---|---|
| O1 | What time does the Pi have after a boot with no network? | No RTC. Raspberry Pi OS may restore the last saved time (`fake-hwclock`), so the date could be plausible but behind, and `adjtimex` would still say unsynced | Reboot with the network unplugged; `timedatectl` (look at "System clock synchronized" and the time) and `ls -l /etc/fake-hwclock.data`; then reconnect and see how long NTP takes. **✅ 2026-12-05:** the clock comes back about 12 s behind (`systemd-timesyncd`'s saved time; `fake-hwclock` isn't installed); `clock_synced` came within 36 s of turning Wi-Fi back on | Lily (with L4 `timedatectl`) |
| O2 | Does an unsynced spell behave as the code says? | Seen only in tests. `gt_storage_rollover` skips rollover and retention while unsynced, so every record goes into the segment already open; after resync the next pass jumps straight to today's file, with no files for the days in between and no split of the old one | Run across a midnight UTC with the network unplugged: expect `clock_unsynced`, `retention_skipped`, one segment only; reconnect: `clock_synced unsynced_ms=N`, `segment_rollover` to today's name; `log_verify --sent` still PASS. **✅ 2026-12-05, at a real midnight UTC:** a 3 h 20 min unsynced spell (Wi-Fi off since the O3 boot) gave one `clock_unsynced` and one `retention_skipped`, and records stayed in `log-20261204.bin` past 00:00. Wi-Fi back on: `clock_synced unsynced_ms=11978341` and `segment_rollover` → `log-20261205.bin` in the same pass. `log_verify --sent 0..12542` PASS `lost=0`. Not shown: a jump across several missing days (only one midnight was crossed; the WSL tests cover it) | Lily |
| O3 | Does the 120 s clock wait run on an empty log? | PF-20: never seen, because WSL's clock is always synced | Move `/var/lib/plantpi` aside, unplug the network, start the service: expect `clock_wait max_s=120`, then `clock_wait_done waited_s=N synced=0\|1`, and the first segment's name. **✅ 2026-12-04:** `clock_wait_done waited_s=120 synced=0`, first segment `log-20261204.bin` (not 1970) | Lily |
| O4 | Does the network stay up for 48 h, and does it matter? | DESIGN.md says apartment Wi-Fi; L4 asks about Ethernet through the PC. A drop mid-soak turns into O2's behaviour, so the soak's two midnight rollovers wouldn't happen | Decide the soak's network link; log `timedatectl show -p NTPSynchronized` in `soak_monitor.sh` (✅ 2026-12-04: its `ntp_sync` column); if the link drops, report rollovers per O2 instead of failing them. **Decided 2026-12-05:** NTP over the Pi's own Wi-Fi, with the PC's Ethernet for SSH only, so the soak doesn't depend on the PC. The kernel should stay "synced" for hours without NTP updates, so a short drop shouldn't matter. **✅ On the Pi 2026-12-05:** Wi-Fi off about 6.5 min under the service during the `soak_monitor.sh -i 10` check (L5): `ntp_sync=yes` and `service=active` on every line. An SSH session can still run over Wi-Fi (`green-thumb.local` may resolve to `wlan0`), so it drops when Wi-Fi goes off; reconnecting goes over `eth0` | Joint |
| O5 | Is there enough free space, and what else writes to the card? | Disk-full handling isn't built (PF-09): a full card shows only as `storage_write_error` + `storage_degraded` | `df -h /var/lib/plantpi` and `journalctl --disk-usage` before the soak; add free space to `soak_monitor.sh` (✅ 2026-12-04: its `disk_avail_kb` column). **✅ 2026-12-05:** 23 GB free (16% used), journal 4.6 MB; the log needs about 2.1 MB/day | Lily |
| O6 | Where do the soil readings sit in our pot? | No calibration yet. Adafruit gives about 200 (very dry) to 2000 (very wet), and about 300–500 in real soil depending on how packed it is | During rung 5 (C2), record raw counts in open air, dry mix and watered mix (30 each) so the soak's soil stream can be read against them; keep the probe's top electronics dry. **◐ 2026-12-05 (`soil_probe -n 30 -p 1000`, rosemary pot):** open air min 335 / mean 340.7 / max 342, CV 0.57%; wet (in the pot, the probe's soak position) 966 / 1002.3 / 1016, CV 1.99%, a step from about 970 to a steady 1015 at sample 8 (settling or a nudge). Air sits above Adafruit's ~200, so it may overlap dry soil (matters for O7 and the dry threshold). **Dry is owed:** the soil was wet; take it after the soak once the top 2–3 cm is dry. **◐ 2026-12-09:** not taken; the thresholds use an estimated dry point of 450 until it is (notes/Calibration.md) | Lucas |
| O7 | Is an out-of-soil reading flagged? | DESIGN.md's Sensor (soil) row says open-air readings log `soil_not_in_soil`, but nothing in `src/` logs it | Decide: build it before the soak (needs the open-air range from O6), or mark the row planned in DESIGN.md. **✅ 2026-12-05:** planned, not in the soak (DESIGN.md's Sensor (soil) row already says *Planned*) | Lucas |

## Lily's track (in this order; tests first, one step per turn)

### L1. Mechanism E: build it first (required by D3)
- **Supervisor** (`supervisor.c` against `include/supervisor/supervisor.h`): fork/exec storage → hub → light → soil in dependency order, create the run directory, reap with `waitpid` from a self-pipe or `signalfd`, restart with backoff 1 → 30 s, mark persistently degraded after 10 failed starts.
- **Heartbeats to `sup.sock`** from every child at 1 Hz, with a progress counter; storage's from the rx thread (PF-10, confirmed by Lily 2026-12-01).
- **Run under systemd** (`Restart=always`, watchdog), as DESIGN.md's Supervisor rows describe, so it survives SSH sessions and reboots.

Progress (Lily; design and decisions in Sensor-Pipeline.md, "Mechanism E: supervisor"):

| Step | What | Status |
|---|---|---|
| E0 | Decisions: 16 B beat on `SOCK_DGRAM` `sup.sock`, hang rule by `stall_ms`, PF-10 confirmed | ✅ 2026-12-01 |
| E1 | Heartbeat encode / decode (HBE, HBD) | ✅ 2026-12-01 |
| E2 | Restart backoff and degraded state (SBO) | ✅ 2026-12-01 |
| E3 | Heartbeat deadlines: timeout, stall, old-pid beats (SDL) | ✅ 2026-12-01 |
| E4 / E4b / E4c | Start order (SST); exits, kills, restarts, 60 s reset, unkillable (SRS); ordered shutdown (SDN) | ✅ 2026-12-01 |
| E5 | Real fork / exec / kill / waitpid, PDEATHSIG (SRP) | ✅ 2026-12-01 |
| E6 | Heartbeat client (HBC) | ✅ 2026-12-01 |
| E7 | Beats from all four processes: loop hooks (HRX-07, SSV-08, FTK-13), stall from the flush thread; each main smoke-tested in WSL | ✅ 2026-12-02 |
| E8 | `supervisor_main` (`make supervisor`) and log wording (SLG); WSL end-to-end run: start order, `kill -9` hub → restart, `kill -STOP` storage → `heartbeat_timeout` → restart, SIGTERM → ordered shutdown, `storage_stop clean=1` | ✅ 2026-12-02 |
| E9 | systemd unit `tools/green-thumb.service` and READY / WATCHDOG / STOPPING (SNF); checked in WSL with a stand-in NOTIFY_SOCKET | ✅ 2026-12-02 (the unit itself is proven only on the Pi) |
| E10 | **On the Pi:** install the service (Sensor-Pipeline.md, *Install on the Pi*), watch the four `child_start`s, `kill -9` the hub, `kill -STOP` storage, `systemctl stop`, then `log_verify --sent A..B` | ✅ 2026-12-03: start order, hub restart 1.0 s, storage `heartbeat_timeout` → restart (GAP of 18), `log_verify --sent 0..779` PASS `lost=0`. Fixed on the way: `KillMode=mixed` (ordered stop), `soil_stop counter=`, `tools/install-service.sh` |

`make asan` / `make memcheck` over E7–E9: ✅ clean 2026-12-03 (95/95 binaries, 0 Valgrind errors; one SRP child keeps glibc's 4 KB stdout buffer as "still reachable", harmless). **L1 complete (2026-12-03).** Lucas's C4 fault-isolation tests can start.

### L2. Light-sensor reliability on the Pi
| Step | Closes | Status |
|---|---|---|
| Disconnect the light sensor's SDA for 3–5 s, then reconnect | I2C failures detected and handled: a few `i2c_read_error`, no `sensor_offline` | ✅ 2026-12-03: `light_sensor` → `hub_listen`, SDA out 8 s: 8 × `i2c_read_error`, no `sensor_offline`, counters contiguous, values unchanged after reconnect |
| Disconnect the light sensor's VCC for 30 s, then reconnect | offline/recovery: 10 × `i2c_read_error` → `sensor_offline` → probes every 5 s → `sensor_reinit` → `sensor_online`, correct values right away; hub `sensor_timeout` → `sensor_resumed` | ✅ 2026-12-03: whole connector unplugged (see note): exactly that sequence, values right after reinit and following a hand cover. Under the service: both pulls gave hub `sensor_timeout` → `sensor_resumed`, no `child_exit` or restart, `log_verify --sent 0..249` PASS `lost=0`, light 245 + soil 5 = 250 committed |
| **Jitter reporting in the light process:** only `light_probe` measures jitter today. Add a periodic `sample_stats` log line (p50 / p99 / max deviation) | the soak can show light p99 < 10 ms | **✅ Code 2026-12-04:** shared module `sample_stats` (SSA / SSW / SSF); the light loop logs `sample_stats samples=N p50_us= p99_us= max_us=` every 10 min and the partial window just before `light_stop` (LLP-16/17). Lateness is measured in µs: the tick now takes `now_us` beside `now_ms`. **✅ On the Pi 2026-12-05:** under the service, one line every 10 min: `samples=600 p99_us=441`, `samples=600 p99_us=236`, then the partial window at stop `samples=83 p99_us=219`; later windows p99 155–191 µs (limit 10 000 µs) |

Pull wires at the sensor's end and keep them away from the 5 V pins (2 and 4). If the bus seems stuck, `i2cdetect -y 1` shows whether 0x23 and 0x36 still answer.

**Pulling VCC alone doesn't cut the BH1750's power** (found 2026-12-03): the chip is back-powered through the SDA/SCL pull-ups and keeps reading. For a power-loss test, unplug the whole 4-pin STEMMA connector at the sensor. Plugging VCC back in caused one lone `i2c_read_error`.

### L3. IPC and hub reliability
| Step | Closes |
|---|---|
| Storage `kill -9`, down 10 s, then restart | hub → storage reconnect on the Pi, `recovery_gap`, `seq_resume` |
| Storage down for about 20 min | hub queue overflow (1024 records at 1 Hz) → `hub_queue_full` → GAP |
| **PF-24 (decided):** the hub writes a GAP record for a sensor's offline spell, so the stored log shows *why* readings are missing. To plan: where the GAP's count comes from (the hub's estimate from elapsed time, or the sensor reporting how many slots it skipped when it comes back), and how it fits the `sensor_restart` rule, which deliberately writes no GAP. **✅ Code 2026-12-04:** the sensor reports it. Every skipped slot (failed read, offline, not open, overrun) goes out as one GAP before the next reading, and `sensor_restart` is unchanged (Pipeline-Findings PF-24). **✅ On the Pi 2026-12-05:** light connector unplugged about 58 s under the service: 10 × `i2c_read_error` → `sensor_offline` → 5 s probes → `sensor_reinit` → `sensor_online`; one stored GAP of 59 (seen with `log_dump`), the DATA on both sides on the 1 s grid, no `sensor_seq_gap`. Note: the hub stamps a GAP with the last DATA's read time (`hub.c`, by design, from before PF-24), so the stored GAP shows 1 s before its first missed slot even though the message's `read_ms` carries that slot exactly. Left as is for the soak | D4; GAP-less loss path 1 |
| **PF-23 (decided):** stored times reflect when a reading was taken, not when it reached the hub. The candidate is "ms since the reading was taken" in the hop-1 message's unused `seq` field, with the hub stamping receive time − age. This changes the meaning of a field in DESIGN.md's message table, so it needs a wire-format decision before code. **✅ Code 2026-12-04:** the field is `read_ms`, the read time on the monotonic clock, and the message is version 2. The hub stamps receive time − age (Pipeline-Findings PF-23). **✅ On the Pi 2026-12-05:** storage, hub and light started by hand (no supervisor, so nothing kills the frozen hub), hub `SIGSTOP` about 75 s: 385 sent = 385 committed, no `reading_time_invalid`, `log_verify --sent 0..384` PASS. Every neighbouring stored light reading is 999 024–1 000 922 µs apart (1 s ± 1 ms) right through the freeze. Read with the new `build/log_dump` (one CSV line per stored record; LDP-01–06) | D4; ±10 ms timestamps after a delay |

### L4. Storage and persistence
| Step | Closes |
|---|---|
| `make test` on the Pi (and `make memcheck` if Valgrind is installed) | message validation, and the WSL-only parts of both checklists, on the Pi's CPU and kernel |
| `timedatectl`: does the Pi get time over the PC's Ethernet? | a long run crosses midnight UTC more than once; an unsynced or jumping clock spoils timestamps and rollover (PF-20) |
| **PF-22:** keep storage's lock with the log directory it protects | deleting the run directory can't let a second storage in |

**Can wait:** PF-21 (only matters if storage restarts across midnight), per-stage latency timestamps (for the 72 h run).

### L5. Pipeline performance evaluation
- DESIGN.md *Evaluation plan*: IPC latency (UDS ping-pong), sensor-to-storage latency, storage write throughput (Baseline, Stress 1–3, and the (N, T) comparison), CPU and memory.
- **`soak_monitor.sh`:** every 60 s, append one CSV line: each process's CPU and RSS from `/proc`, SoC temperature and throttle flags (`vcgencmd`), free disk, log size. Itself detached (`setsid nohup` or a systemd unit), because jobs started in an SSH session die when it closes. **✅ Code 2026-12-04 (Lily):** `tools/soak_monitor.sh [-i SECONDS] [--once] OUT_CSV [LOG_DIR]`. Decided: detached with `setsid nohup` (no extra unit); CPU as raw cumulative ticks, with `soak_report.sh` computing % (Δticks / `clk_tck` / Δ`uptime_s`); a default of 60 s (DESIGN.md's CPU row updated from 10 s). Each line also carries NTP sync (O4), the service's state, the segment count and the newest segment name (rollover). A restart shows as a new PID. Checked in WSL against a running supervisor. Start/stop commands are in Sensor-Pipeline.md, *Mechanism E → Soak monitor*. **✅ On the Pi 2026-12-05:** `-i 10` for about 25 min under the service: `temp_c` 41–43, `throttled=0x0`, `service=active`, `ntp_sync=yes`; 80 lines in 13.5 min with none missing across an SSH close and reconnect. The script had no executable bit in git (`Permission denied`; fixed in PR #162 with `git add --chmod=+x`, together with `tools/install-service.sh`)
- **Only `soak_monitor.sh` blocks the soak.** The other experiments above (IPC latency, throughput, the (N, T) comparison) run after it, on the otherwise idle Pi. See [Final-Submission-Targets.md](../Final-Submission-Targets.md).

## Lucas's track

### C1. Mechanism D works
From DESIGN.md's *Mechanism D* rows and *Data loss and corruption* table:
- Injected `write()` / `fsync()` errors: 100% logged (`storage_write_error` / `fsync_error` + `storage_degraded`), 0 silent losses. **◐ Tooling 2026-12-04:** fault shim + `storage_faults.sh inject write|fsync 20`. ☐ WSL run · ☐ Pi run
- 20 SIGTERM restarts: 0 records lost. **◐** Passed in WSL 2026-10-26 on older code; ☐ rerun `storage_faults.sh sigterm 20` in WSL and on the Pi
- 50 random storage `kill -9`s during logging: 0 corrupt records. **◐** Passed in WSL 2026-10-26 on older code; ☐ rerun `KEEP=1 storage_faults.sh kill9 50` in WSL and on the Pi (also gives PF-05's torn-tail count)
- Recovery time: storage start → scan complete < 1 s; first accept < 1 s after that. **◐ Code 2026-12-04:** `storage_start recover_ms=`, one `first_accept since_start_ms= since_scan_ms=` line, and `storage_faults.sh recovery 20` on a ~2.1 MB segment with a torn tail. ☐ WSL run · ☐ Pi run. One Pi sample from C6 S2e (2026-12-05, small segment, under the supervisor): `recover_ms=1`, `since_scan_ms=762` (mostly the hub's reconnect wait)
- Storage outage longer than the queue (small test cap): 0 accepted readings lost; GAP count = refused count. **◐ Code 2026-12-04:** `storage_main -c CAP` + `storage_faults.sh outage 200 15`. ☐ WSL run · ☐ Pi run
- Plan and step log: the four C1 steps (`-c`, timing fields, fault shim, script modes) are written; still owed: `make test` / `asan` / `memcheck` in WSL, then the runs above, then their numbers in Sensor-Pipeline.md's *Status (Mechanism D)*.

### C2. Soil
| Step | Closes |
|---|---|
| **Rung 5 with the plant (D2):** soil + light into one hub and storage, about 1 h at the real 60 s soil period, with soil unplug/replug. **✅ 2026-12-05 as C6 S1 (71 min: light 4260 + soil 71 = 4331 committed, `lost=0`, `gaps=0`) and S2c (soil out 11 min, light out ~60 s, both GAPs stored, counters = DATA + GAP)** | soil on the Pi; both streams interleaved with their own contiguous counters; `log_verify --sent` |
| **Jitter reporting in the soil process:** a periodic `sample_stats` line (p50 / p99 / max deviation), like light's. **Lucas: ready to copy (Lily, 2026-12-04).** The common module is done and tested (`include/common/sample_stats.h`); copy the light loop's hook (see L2): a `now_us` argument on `gt_soil_loop_tick` (the main reads the clock once and passes `now_us / 1000` and `now_us`), a `gt_sample_stats jitter` field started in init, `log_stats_if_due` at the top of the tick, `gt_sample_stats_add` (lateness = `now_us − next_due_ms × 1000`) on each due read or probe, and a `gt_soil_loop_finish` before `soil_stop`, with SLS tests like LLP-16/17. **To decide:** the window length. At 1 read per 60 s a 60 min window holds 60 samples, so its nearest-rank p99 equals its max (the soak report can pool the windows); a 10 h window gives 600 samples (the module's capacity) but only about 5 lines per 48 h. Fallback: Lily adds it if it isn't done by 12-05 12:00. **✅ Code 2026-12-04 (branch `sample-and-time`, see C6):** window decided as 60 min (`GT_SOIL_STATS_WINDOW_MS`). The tick takes `now_us` through a new `gt_soil_loop_tick_us`; the old `gt_soil_loop_tick(ms)` stays as a wrapper, so existing soil tests are unchanged. Lateness is counted from the slot's due time on every read tried (a failed read too, like light), and not for a slot with no read tried. Tests SLT-01–07. Also fixed: the soil tick drift (C6). **✅ On the Pi 2026-12-05:** C6 S1 and S2a–e, soil p99 77–1240 µs in every run (see C6) | the soak can show soil p99 < 10 ms |
| **Send the pending GAP at stop (Lily, 2026-12-04; do it with the step above).** Light now does this: `gt_light_loop_finish` ([src/light/light_loop.c](../src/light/light_loop.c)) also takes any slots still in `loop->missed` with `gt_missed_take_gap` and sends them as one GAP, so a stop while the sensor is offline no longer drops that spell (LLP-18/19; PF-24 "Limit"). Soil's `gt_soil_loop_finish` should do the same after its `sample_stats` line: `gt_missed_take_gap(&loop->missed, GT_SENSOR_SOIL, loop->counter, &gap)`, then send it the way the loop already sends a GAP before a reading, so the counter moves past it. Two SLS tests mirroring LLP-18 (failed reads, then finish: one GAP, counter moved on; a second finish sends nothing) and LLP-19 (nothing pending: no message). Call it before `soil_stop` so `counter=` includes the GAP. **✅ Code 2026-12-04 (branch `sample-and-time`):** in `gt_soil_loop_finish`, after the `sample_stats` line; tests SLT-05 (pending GAP sent once, counter moved on) and SLT-06 (nothing pending). **◐ On the Pi 2026-12-05:** every clean stop in C6 S1–S3 gave `soil_stop counter=` = DATA + GAP (S2c with its GAP of 11). Not shown on the Pi: a stop while soil is offline, the case this step adds; it is covered only by SLT-05 | soil `soil_stop counter=` = DATA + GAP at a clean stop |
| **Soil tick drift seen on the Pi (2026-12-05, Lily), before the C6 fix.** The first soil `sample_stats` line on the Pi, from the build before C6, read `samples=21 p50_us=12063 p99_us=12089 max_us=12089`: every read about 12 ms late. Cause as C6 step 2 describes: the first open's slow tick restarted the main's 100 ms grid from "now", so every later tick sat about 12 ms behind the due times. **Fixed in C6 step 2** (the main sleeps until the earlier of its next tick and `gt_soil_loop_next_due_ms`). **✅ Confirmed on the Pi 2026-12-05:** S1 soil p50 77 µs, p99 1126 µs (was ~12 ms on every read); after the S2c replug, p99 429 µs | the soak can show soil p99 < 10 ms |

### C3. Sensors and analysis
- I2C failure-rate reporting per sensor (first-attempt failure rate; < 0.1% skipped).
- Sensor accuracy rows (light and soil).
- The analysis engine (plant-care alerts): not needed for the soak.

**◐ Code 2026-12-04 (Lucas, PR #166); reviewed 2026-12-05 (Lily). Not complete: no tests yet.** Built:
- **I2C counts:** each driver counts reads, first-attempt failures and reads that failed every retry. The light and soil loops log `i2c_stats reads= first_fail= failed=` with every `sample_stats` line and at stop.
- **Probe evaluation lines:** `light_probe` / `soil_probe` print the repeatability CV against DESIGN.md's limit (2% light, 5% soil); `light_probe -r LUX` prints accuracy against a reference meter (±20%).
- **`plant_analyze LOG_DIR`:** an offline replay (decided above: like `log_verify`, not a supervised process). It prints:
  - `ALERT` lines: `soil_dry`, `soil_overwatered`, `low_light`, `analysis_insufficient_data`, `sensor_offline` / `sensor_online`;
  - `HOUR` soil means (drift) and `WATERING` rises (halfway within 2 samples);
  - a SUMMARY block.
- **64c47c4:** removed the merge leftovers on main (a duplicated `gt_soil_loop_tick_us` declaration, the jitter-window check run twice per tick, an unused `mono_us`).

Open from the review, all due 2026-12-05 before the soak starts:
1. **Tests (blocks C3).** Nothing under `tests/` covers the new code: the alert rules (scripted records, DESIGN.md's *Plant-care alert correctness* method), `soil_summary`, `log_read` (via `tests/fake_file.h`), `gt_probe_cv_percent` / `gt_probe_error_percent`, `-r` parsing, the driver counts and `i2c_stats`. **◐ 2026-12-05 (Lily): the driver counts and `i2c_stats` are done** (the part the soak's live processes run): light LRC-01–04, LRU-01–03, LLP-20/21; soil SRC-01–06, SLT-08/09; all pass, no bugs found. The rest (`log_read`, the alert rules, `soil_summary`, the probe maths) are offline and due by Mon 12-07. **✅ 2026-12-06: `soil_summary` covered** (SMH-01–08 hourly mean/min/max, SMD-01–05 drift, SMW-01–10 watering and halfway, SME-01–10 empty and incomplete logs); each `HOUR` line now also prints the hour's `min=` and `max=`.
2. ~~`i2c_stats` counts offline probes for light only.~~ **✅ 2026-12-05 (Lily):** the counts are attempted reads of the initialized sensor meant to produce a sample, not bus transactions. Light's probe now checks the chip answers with `gt_light_read_uncounted`; only its read after the reinit (the slot's sample) counts, like soil's. Tests: LRC-01–04, LRU-01–03, LLP-20. Needs `make supervisor` on the Pi before the soak.
3. **False alerts on the soak replay (DESIGN.md target: 0).**
   - ~~Partial first and last days always give `analysis_insufficient_data`. Decide whether that counts as an alert.~~ **✅ 2026-12-06 (branch `fix-partial-day`):** a day the log covers only in part raises no alert and is counted as `partial_days` in the SUMMARY; light readings missing inside the part it covers still give `analysis_insufficient_data` (APD-01–10, ALD-07).
   - ~~A partial day's lux-hours are scaled up as if light were even across the day. Proposed: judge only days with near-full coverage.~~ **✅ 2026-12-06:** partial days are never scaled up; complete days need 90% coverage (`GT_ANALYSIS_INSUFFICIENT_PCT` 10, kept with its reason in notes/Calibration.md on 2026-12-09), so the scale-up is at most ×1.11 (ALD-09–12).
   - ~~A healthy short run on the Pi (b5b4f62: 323 records, 317 light + 6 soil, ~316 s, 0 corrupt) gave `analysis_insufficient_data` at 88% under the default 10% limit.~~ **✅ 2026-12-06 (branch `fix-partial-day-false`):** `record_end_us()` took every DATA to cover one period of its sensor, so the last soil reading (60 s period) stretched the final day's window to ~360 s while light covered 317 s. A soil DATA now covers only its own time. Light DATA and one-sensor GAPs still stretch the window, so light that goes silent while soil goes on, or a light GAP, is still `analysis_insufficient_data`. Tests: AMW-01–08 (the Pi run's shape, stopping 0/1/59 s after the last soil reading, the run across UTC midnight, light silent and light GAP cases). Before the fix, AMW-01/02/03/07 gave the false alert and AMW-05/06/08 under-reported coverage (55/27/12% instead of 66/31/16%). After: `make test`, `make asan`, `make memcheck` all pass.
   - ~~The low-light threshold (6000 lux-h/day) and the soil dry/wet thresholds are placeholders until O6 and the soak's light data.~~ **✅ 2026-12-09:** set from O6 and the soak (notes/Calibration.md). The soil lines follow the plant's watering interval and the light target its light choice, on the dashboard and in `plant_analyze -D/-L`. Soak replay: 0 alerts for every profile of 4 days or more. Still owed: a measured dry point (estimated 450).
4. ~~`analysis.c` hard-coded `raw / 1.2`~~ **✅ 2026-12-05:** uses `gt_light_raw_to_lux`.
5. ~~**Docs:** DESIGN.md updated 2026-12-05 (the Analysis failure rows, *Plant-care alert correctness*, *I2C read failure rate*, *Sensor accuracy* tools). Still wrong: `analysis.h` and `plant_analyze_main.c` cite "SoakTargets.md V9–V12", which don't exist; they should point to C3.~~ **✅ 2026-12-06:** `analysis.h`, `plant_analyze_main.c` and `log_read.h` now cite C3; `analysis.h`'s `GT_ANALYSIS_INSUFFICIENT_PCT` comment matches DESIGN.md (10%).

### C4. Individual process termination (needs L1)
Fault-isolation tests from DESIGN.md's *Fault isolation and restart* table, before the soak relies on them: at least containment, crash detection and restart time, hang detection, and no restart storm. Includes the fault-injector script.

**◐ Pre-soak part complete (Lucas, 2026-12-04/05); C4 is NOT fully complete.** Built:
- The supervisor logs `child_ready child=X pid=N since_start_ms=V` once per start, at the new child's first heartbeat (`gt_sup_take_ready`; SRY-01–06, SLG-07). This is the end point of the restart-time target.
- `tools/child_faults.sh kill|stop TARGET COUNT [--local BUILD_DIR]`. Per injection it checks detection, restart, containment (only the target's PID changes) and, for hub and storage, peer reconnect. At the end it checks the data: `log_verify --sent`, `dropped=0`, and counter = DATA + GAP for every sensor that wasn't the target. Injections are 65–90 s apart, so each one gets the 1 s backoff.

**◐ Restart-storm mode built (2026-12-07):** `tools/child_faults.sh storm TARGET SECONDS [--local BUILD_DIR]`, e.g. `storm soil 600`.
- It starts its own `supervisor_main` on a scratch bin directory. There the target is a stub that exits 1 (or, with `STORM_FAIL=missing`, is absent, so exec fails with 127), so every start of the target fails.
- Pi mode stops the `green-thumb` service for the run, starts it again afterwards if it was running, and never touches `/var/lib/plantpi`. Don't run it during a soak.
- It checks:
  - restarts in the window ≤ 25;
  - every gap matches `gt_sup_backoff_ms` (1 → 2 → 4 … 30 s; `restart_in_ms` exact, the real gap within +1 s);
  - one `child_degraded failures=10` at the 10th failure, then the 5 min retry;
  - the supervisor's and the other three children's PIDs unchanged, with no `child_exit` / heartbeat fault for them;
  - for a light or soil target, the other sensor's data checks.
- Expected for 10 min: 10 restarts (about 1, 3, 7, 15, 31, 61, 91, 121, 151 and 451 s).
- One CSV row per start: `child_faults-storm-TARGET-<time>.csv`.

**✅ Restart-storm Pi runs (2026-12-07), 0 failed checks each:**
- `storm soil 600`: 11 starts, 10 restarts (≤ 25); 11/11 gaps within policy; `child_degraded` once at failure 10 (t = 151 s).
  - The supervisor, storage, hub and light PIDs were unchanged, with 0 exits or heartbeat faults.
  - Light kept working: 601 readings stored = its counter 601, `log_verify` PASS with `lost=0`, cadence 0 skipped, intervals 999.000–1000.997 ms.
- `storm hub 600`: 11 starts, 10 restarts; 11/11 gaps within policy; `child_degraded` at t = 151 s; the supervisor, storage, light and soil PIDs were unchanged, with 0 exits or heartbeat faults. The data checks were skipped by design (the data path goes through the hub).
- The `green-thumb` unit was not installed on the Pi at the time ("Unit green-thumb.service not loaded"), so nothing else was using the sensors during the runs.

**✅ Disconnect mode built and run on the Pi (2026-12-07, Lucas):** `tools/child_faults.sh disconnect light|soil|hub COUNT [--hold SECONDS] [--local BUILD_DIR]`. It cuts one data-socket connection without killing anything:
- `light` / `soil`: the sensor → `hub.sock` link. `hub`: the hub → `storage.sock` link.
- The cut is made by an LD_PRELOAD shim, `tools/fault_shim/sock_fault_shim.c` (`make fault_shim`), with no change to production code. On a trigger file it does `shutdown()` on the client's connection at its next send / recv, then refuses its reconnects for `--hold` seconds (0 = a plain drop).
- Like storm mode, it starts its own supervisor (Pi: stops `green-thumb` for the run, never touches `/var/lib/plantpi`).
- Per injection it checks:
  - the cut was seen at both ends;
  - the link reconnected ≤ 2000 ms after the hold (plus `seq_resume` for the hub);
  - containment: no PID changed; no `child_exit` / heartbeat fault; no `sensor_restart`, `sensor_seq_gap`, `ipc_duplicate` or `sample_overrun`; the other link undisturbed.
- At the end: `log_verify --sent` PASS `lost=0`, `dropped=0`, both sensors' counter = DATA + GAP, and GAP readings = `refused=` per sensor. A hold longer than the 64-slot ring must overflow, a shorter one must not.
- Pi runs (build: `make supervisor log_verify log_dump fault_shim`):
  ```
  tools/child_faults.sh disconnect light 5
  tools/child_faults.sh disconnect soil 3
  tools/child_faults.sh disconnect hub 5
  tools/child_faults.sh disconnect hub 3 --hold 30
  tools/child_faults.sh disconnect light 3 --hold 90
  ```
- **✅ Pi results (2026-12-07), 0 failed checks in all five runs.** Every cut was detected at both ends within 0 ms. No PID changed in any run, and there were no restarts or heartbeat faults. Each run's `log_verify --sent` passed with `lost=0`, and both counters = DATA + GAP. Output saved in `~/c4-evaluation/disconnect/` on the Pi.
  - `light 5`: reconnect 1000 ms after each cut (the sensor's next 1 s tick); 512 records, 0 GAP.
  - `soil 3`: the cut lands at soil's next send, 36.5–52.0 s after the trigger; reconnect 107 ms; 439 records, 0 GAP.
  - `hub 5`: reconnect 200–297 ms, with `seq_resume`; 454 records, seqs 0..453 unbroken, 0 GAP.
  - `hub 3 --hold 30`: reconnect 1399–1499 ms after the hold ended. The hub's queue held the 30 s outages (hub `refused=0`, 0 GAP); 424 records.
  - `light 3 --hold 90`: the ring overflowed once per cut, as predicted; light `refused=79` = 79 GAP readings in 3 GAPs (about 26 per cut = 90 readings − 64 slots). Reconnect 1, 2 and 1002 ms after the hold. Light's counter 571 = DATA + GAP.
  - Slowest reconnect: 1499 ms (hub after a 30 s hold), against the ≤ 2000 ms target.
- WSL `--local` (hub only, since offline sensors send nothing), 2026-12-07: `disconnect hub 3` and `disconnect hub 2 --hold 10`, 0 failed checks each; reconnect 200 ms after a plain drop, 1.22 s after a 10 s hold. Negative control (shim loaded, no control file): no cuts, normal run.

Still owed after the soak:
- The full counts: 50 kills and 20 hangs per process (about 6 h of Pi time).
- The run results in Sensor-Pipeline.md's Status.

**✅ Script fixes 2026-12-05 (Lily):**
- `check_data` now fails by name on a missing `*_stop counter=` line or a failed `log_dump`, and on a storage recovery GAP during a light or soil campaign. Before, these failed with misleading counts or not at all.
- `since_start_ms` is kept as a `fork_to_ready_ms` CSV column and summary line (child startup vs. detection + backoff).
- Checked with WSL `--local` runs (`kill hub 1`, `stop storage 1`: 0 failed checks) and a throwaway harness driving `check_data` through four cases.

### C5. Hardware and storage failure checks
Not needed for the 48 h soak:
- Power-pull tests (20 pulls) and the remaining fault-injection rows.
- Disk-full and read-only handling (PF-09).

### C6. Sampling checks (branch `sample-and-time`, 2026-12-04)
The task group:
1. Light samples at 1 Hz.
2. Soil samples every 60 s.
3. Measure sampling jitter under normal and degraded conditions.
4. Sampling schedules recover after process restarts.

Decided: a restarted sensor starts a **fresh schedule** (no saved counter; the hub's `sensor_restart` with no GAP stays, so SoakTargets path 4 is unchanged). Soil's jitter window is **60 min**.

**Code (done, tests first):**

| Step | What | Tests |
|---|---|---|
| 1 | Soil `sample_stats` jitter line and `gt_soil_loop_finish` (see C2) | SLT-01–07 |
| 2 | **Soil tick drift fixed.** `soil_sensor_main.c` wakes every 100 ms, and after a slow tick (the 500 ms seesaw reset on the first open and on every reinit after a replug) it restarted that 100 ms grid from "now". The readings' due times stayed on the original schedule, so every later soil read started 0–99 ms late for the rest of the run, which would fail p99 < 10 ms. The main now sleeps until the earlier of its next 100 ms tick and `gt_soil_loop_next_due_ms` | SLD-01–04 (the loop's due time stays on its schedule; the main's wake itself is checked on the Pi in S2c) |
| 3 | **`log_verify --cadence`**: one line per sensor on the spacing between stored readings (timestamps are read times, PF-23). Prints `data`, `intervals`, `skipped` (spacings across a GAP for that sensor or ALL, not measured), `off_period` (spacings more than 10 ms from 1000 / 60000 ms), `min_us`, `max_us`, and `first_off_seq`. Report only: PASS/FAIL is unchanged. A sensor restart writes no record, so it shows as one off spacing, and `first_off_seq` points at the first one. No p50/p99 here: the percentiles come from `sample_stats` | VCD-01–07 (`verify_cadence.c`), VFY-11 (`gt_verify_dir_each`, the per-record hook) |

☐ `make test`, `make asan`, `make memcheck` in WSL (only the soil and verify tests were run, on macOS, 2026-12-04).

**Pi runs.** All of them run from `~/The-Green-Thumb` under the service.

Build first:
```
make supervisor log_verify
tools/install-service.sh
```

Every run starts the same way: stop the service, move the old log aside with a new name each time (`StateDirectory=` recreates `/var/lib/plantpi` empty), then start it. Move it only at the start: `mv` onto a name that already exists puts the log *inside* that folder (happened twice on 2026-12-05; fixed by moving the nested `plantpi` out):
```
sudo systemctl stop green-thumb
sudo mv /var/lib/plantpi /var/lib/plantpi-before-S1
sudo systemctl start green-thumb
```

Every run ends the same way: stop the service, read the lines it logged, then verify the log with B = the `last_seq` of the last `hub_stop` line:
```
sudo systemctl stop green-thumb
sudo journalctl -u green-thumb --no-pager --since "-2h" | grep -E "sample_stats|hub_stop|sensor_restart|child_start|sample_overrun"
./build/log_verify --sent 0..B --cadence /var/lib/plantpi
```

| Run | Steps | Expect | Result |
|---|---|---|---|
| **S1 normal (checks 1–3)** | Start, leave it alone for 70 min, stop | `log_verify` PASS `lost=0`. Cadence: light `off_period=0`, `min_us`/`max_us` within 990000–1010000, `data` ≈ 4200; soil `off_period=0`, within 59990000–60010000, `data` ≈ 70. Light `sample_stats` about every 10 min plus a partial window at stop; soil one hourly line plus a partial window at stop; every p99 < 10000 µs. No `sample_overrun` | **✅ 2026-12-05** (71 min, log `/var/lib/plantpi-S1`): PASS `lost=0` `gaps=0`; light 4260, spacings 998605–1000958 µs; soil 71, 59999195–60000177 µs; `off_period=0` both. Light p99 123–154 µs (first window 669); soil hourly p99 1126 µs (one read; p99 = max at 60 samples), partial 77 µs. Counters = DATA, `clean=1`, no restarts |
| **S2 degraded (check 3)** | One run per condition, about 20 min each, with the condition applied for the whole run, so every `sample_stats` window (and the partial windows logged at stop) belongs to that condition. Write down p50 / p99 / max for light and soil from each run. **a. CPU load:** right after start, `for n in 1 2 3 4; do timeout 1200 yes > /dev/null & done`. **b. SD write load:** `cd ~ && timeout 1200 sh -c 'while true; do dd if=/dev/zero of=ddtest bs=1M count=500 oflag=direct status=none; done'; rm -f ddtest`. **c. Sensor unplug (about 25 min):** at about 3 min, unplug soil at the sensor's connector for 11 min (soil reads every 60 s and goes offline on the 10th failed read in a row, so a 30 s unplug gives at most one `i2c_read_error` and a GAP of 1, never `sensor_offline`); at about 20 min, unplug light for 30 s. **d. Hub hang:** at about 5 min, `pkill -STOP -x hub_main`. No CONT is needed: the supervisor sees `heartbeat_timeout` after about 5 s and kills and restarts the hub. **e. Storage killed:** at about 5 min, `pkill -9 -x storage_main` | p99 < 10000 µs in every condition. c: for each sensor, 10 × `i2c_read_error` (soil: one a minute) → `sensor_offline` → `sensor_reinit` → `sensor_online` within about 5 s of the replug; one GAP of about 30 for light and about 11 for soil; cadence counts the spells in `skipped`, `off_period=0`; **soil p99 stays < 10000 µs after the replug (the Step 2 fix)**. d: `heartbeat_timeout` then `child_start child=hub`; the sensors log `ipc_disconnect` / `ipc_reconnect` but no `sample_overrun` (they keep sampling into their rings); cadence `off_period=0` (stored times are read times; a `sensor_seq_gap` GAP from `hub.state`, if any, counts in `skipped`). e: `child_exit … signal=9`, storage restarted ~1 s later, hub `storage_unreachable` → `storage_reconnected` + `seq_resume`; a `recovery_gap` (and cadence `skipped` ≥ 1) only if storage held accepted but unwritten records at the kill, otherwise `gaps=0` (a `kill -9` keeps what was already written: it sits in the page cache); `off_period=0`. Every run: `log_verify` PASS. **If a or b gives p99 ≥ 10 ms:** propose `Nice=-5` or `CPUSchedulingPolicy=` for the sensors in `tools/green-thumb.service` (separate approval; rerun `tools/install-service.sh` after) | **All ✅ 2026-12-05** (logs `/var/lib/plantpi-S2a` … `-S2e`), p50 / p99 / max in µs:<br>**a** (18 min, 4 × `yes`): light 75/380/1042 and 75/128/368, soil 10/324/324 (p50 lower than idle: busy cores skip sleep states). PASS, `gaps=0`, `off_period=0`<br>**b** (19 min, `dd` loop): light 126/852/1758 and 132/177/228, soil 73/1240/1240; spacings light 998098–1001479, soil 59998981–60000182. No storage WARN, PASS, `off_period=0`<br>**c** (38 min): soil out 11 min: 10 × `i2c_read_error` → `sensor_offline` → `sensor_reinit`/`sensor_online` on replug; light out ~60 s, same sequence; hub `sensor_timeout`/`sensor_resumed` for each; GAPs soil 11 + light 59 = `gap_readings=70`; counters = DATA + GAP; `i2c_stats failed=10` each (offline probes not counted); soil p99 429 after the replug. PASS, `skipped=1` each, `off_period=0`. A real midnight UTC rollover fell in this run (`segments=2`) with nothing lost<br>**d** (20 min): `heartbeat_timeout child=hub` → killed → new hub 1.0 s later, ready in 104 ms; `hub_state_loaded`, `sensor_seq_gap` light 366→371 stored as a GAP of 5; sensors reconnected, no `sample_overrun`; light p99 126–183, soil 228. PASS `lost=0`, `off_period=0`<br>**e** (20 min): new storage 1.0 s after the kill, `unclean_shutdown` (expected), `recover_ms=1`, `seq_resume next_seq=311`, `first_accept since_scan_ms=762`; no `recovery_gap` (all 311 records were written); 311 + 919 = 1230 committed = sent. Light p99 126–186, soil 820. PASS `gaps=0`, `off_period=0` |
| **S3 restarts (check 4)** | Start, then about 5 min apart: `pkill -9 -x light_sensor`, `pkill -9 -x soil_sensor`, `pkill -9 -x hub_main`, `pkill -9 -x storage_main`. Then `sudo systemctl restart green-thumb`, wait 5 min, stop. 5 min apart lets the supervisor's backoff reset (60 s healthy) | Each kill: `child_exit` then `child_start` for that child about 1 s later. Light and soil kills: hub `sensor_restart`. Cadence: light `off_period=2` (its kill, a spacing of about 1–3 s, and the service restart, a few seconds for the ordered stop and start), soil `off_period=2` (spacings up to about 62 s, depending on where in its 60 s the kill landed), with `first_off_seq` at the light kill. Every other spacing on period, so each schedule is back on time from the first reading after a restart. Hub and storage kills add no off spacing (sensors keep sampling into their rings; storage's `recovery_gap` and any hub `sensor_seq_gap` GAP count in `skipped`). `log_verify` PASS | **✅ 2026-12-05** (30 min + 5 min after the restart, log `/var/lib/plantpi-S3`): each kill → `child_exit … signal=9` → `child_start` 1.0–1.1 s later; hub `sensor_restart` for light and soil. Hub kill: `hub_state_loaded`, `seq_resume next_seq=919`, sensors `ipc_disconnect`/`ipc_reconnect`, no `sample_overrun`, no `sensor_seq_gap`. Storage kill: `unclean_shutdown`, `storage_unreachable` → `storage_reconnected`, `seq_resume next_seq=1231`, and this time a `recovery_gap` (51 readings accepted but unwritten). Service restart: ordered stop (`last_seq=1530`, `clean=1`), resume at 1531. PASS `lost=0`, `gaps=1` `gap_readings=51`, 1783 data + 51 = 1834 sent. Cadence light `off_period=2`, 999038–1429653 µs, `first_off_seq=307` (the light kill); soil `off_period=2`, 1709788–60000541 µs, `first_off_seq=613` (the soil kill: the new process reads at once, so that spacing was 1.7 s); `skipped=1` each (the recovery gap). p99 light 137–161, soil 714 / 812 |

When S1–S3 pass: tick C2's Pi boxes, update *Latency/timing, idle* in Final-Submission-Targets.md (soil jitter no longer pending), and add the numbers to the soak report. **◐ 2026-12-05:** C2 and *Latency/timing, idle* updated; the soak report numbers are still owed.

## Joint

### Phase 3: evaluation data the soak must capture
The 48 h soak can't be rerun before the deadline, so anything EVALUATION.md takes from it has to be logged from the first minute:
- **Choose the domain-specific metric now** (e.g. lux across day/night, or soil moisture falling between waterings). If it needs logging that doesn't exist yet, build that before the soak. **✅ Chosen 2026-12-05:** the light day/night lux curve and the soil moisture drop between waterings. Both come from DATA records already stored (read them with `log_dump`), so no new logging.
- **The idle data the soak records:** jitter p50/p99 (`sample_stats`, L2 and C2), fsync timing (`storage_commit`), per-process CPU and RSS (`soak_monitor.sh`, L5). The Phase 5 rehearsal checks that all three show up.
- **The loaded-CPU latency run is not part of the soak.** It would spoil the idle baseline, so it runs afterwards (see [Final-Submission-Targets.md](../Final-Submission-Targets.md)).

### Phase 4: soak tooling (scripts, no C)
With the supervisor under systemd, starting and stopping is `systemctl start` / `stop`. `soak_monitor.sh` is in L5. The report:
- **`soak_report.sh`:** after the run:
  - `log_verify --sent A..B`;
  - per sensor: counter = data + GAP readings;
  - counts of each WARN / ERROR event, including any supervisor `child_exit` / restart;
  - fsync p50 / p99 from `storage_commit`;
  - CPU and RSS trends from the monitor CSV;
  - jitter p99 from the `sample_stats` lines;
  - timestamps only move forward and match each sensor's period except at GAPs, checked **per sensor**: `seq` is arrival order across sensors, so a soil reading can sit between two light readings with an earlier time (seen 2026-12-05). `build/log_dump` prints every record as `segment,seq,type,sensor,timestamp_us,value` for this;
  - the midnight rollovers happened.

### Phase 5: 2–4 h rehearsal
The full system (supervisor, light, soil, hub, storage) through start → monitor → stop → report at a shorter length. Fix what it turns up. This also closes the "extended operation" checklist items.

**Skipped (decided 2026-12-05).** The 3 h 26 min O2 run and the C6 runs already took the full system through start → stop → verify. Instead, the first 2–4 h of the soak are watched: at about 15 min, 1 h, 2 h and 3–4 h, check the journal for WARN / ERROR / `child_exit` / `heartbeat_timeout` / `sample_overrun`, every `sample_stats` p99 < 10000 µs, and `~/soak/monitor.csv` (`service=active`, `ntp_sync=yes`, `throttled=0x0`, flat RSS, empty `monitor.out`). The light cover check moves to the soak's start and end.

### Phase 6: the 48 h soak, then the 72 h soak
Run each undisturbed and judge it against *Soak targets*. Record the results in Sensor-Pipeline.md's Status and Log.

**Deadline:** start the 48 h soak by the evening of 2026-12-05, or the morning of 2026-12-06 at the latest. TPD3 is due 2026-12-09.

## Separate from the soak
Power pulls and PF-09 (C5) and the analysis engine (C3) don't block either soak. Work for after the soak (docs, EVALUATION.md, per-partner files, mechanism comparisons) is listed in [Final-Submission-Targets.md](../Final-Submission-Targets.md).

## Checklists
◐ = logic tested in WSL and/or partly shown on the Pi; ✅ = complete; ☐ = not started.

### Light-sensor reliability
| Item | Status | Done | Missing |
|---|---|---|---|
| BH1750 readings stay valid during extended operation | ◐ | ≈25 min of Pi runs with 0 failed reads; values follow a hand cover; p99 jitter 110 µs; 3 h 26 min under the service 2026-12-04/05 (O2 run): light 12,337 + soil 206 = 12,543 committed, `gaps=0`, `lost=0`; C6 S1/S2 2026-12-05: 0 failed reads outside the unplug | Cover check at the soak's start and end (Phase 5 was skipped) |
| I2C failures are detected and handled | ✅ | LSR-06–09 (retry, budget, short read, reuse after outage), LLP-04; on the Pi 2026-12-03 (L2): SDA pulled, `i2c_read_error` per failed read, sensor stays online under 10 failures | — |
| Offline detection and recovery work | ✅ | SHR-03, SHS-02/03, LLP-05–07, LSI-01; on the Pi 2026-12-03 (L2): unplug → `sensor_offline` → 5 s probes → `sensor_reinit` → `sensor_online`, correct values right away, hub `sensor_timeout` / `sensor_resumed` | — |
| Sensor failures produce logs or GAP records | ✅ | Logs tested (LLP-04–07) and seen on the Pi (L2, 2026-12-03); overflow GAP shown on the Pi (204, all accounted for); PF-24 skipped-slot GAP built and tested 2026-12-04 (MSL, LLP-04/06/14/15, SLS/SLH); PF-24 GAP on the Pi 2026-12-05 (GAP of 59 for a 58 s unplug; before the fix the same pull lost ≈53 slots with `gaps=0`) | — |

### IPC and hub reliability
| Item | Status | Done | Missing |
|---|---|---|---|
| `hub.sock` and `storage.sock` stay usable over extended operation | ✅ | Pi runs of 10, 9 and 3 min, then 3 h 26 min under the service with no restarts (O2 run, 2026-12-05); sockets reused after every hub restart; WSL fault rounds; storage restart on the Pi (C6 S2e, 2026-12-05) | — |
| Reconnect and backoff | ✅ | ICR-01–08, IPL-02/03; on the Pi the sensor reconnected 0.55 s and 1.4 s after the hub came back; HSR / HSS-04 / HSL-02 and H9 in WSL; hub → storage on the Pi (C6 S2e, 2026-12-05): `storage_reconnected` + `seq_resume` 1.77 s after the kill | — |
| Queue limits and overflow | ◐ | Sensor ring overflow on the Pi at 64 s → GAP 204; HSQ, SBL, PND in WSL | Hub queue and storage buffer overflow on the Pi |
| Message validation | ◐ | IFD, IPL-05, MSD, HAC, RCD, SRX in WSL | `make test` on the Pi |
| Sequence numbers and timestamps | ◐ | Sequence numbers ✅ on the Pi (new hub resumed at 19 and 73, `lost=0`); read-time stamping (PF-23) built and tested 2026-12-04 (HAC-14–18); UTC-day file names correct; clock wait seen on the Pi 2026-12-04 (O3); unsynced spell across midnight and the rollover at resync seen on the Pi 2026-12-05 (O2); PF-23 on the Pi 2026-12-05 (1 s ± 1 ms through a 75 s hub freeze); a synced midnight UTC rollover under the service during C6 S2c (2026-12-05, `log-20261205.bin` → `log-20261206.bin`, `lost=0`) | PF-21 open; no forward-only timestamp check per sensor (`soak_report.sh`) |
| Refused readings become GAP records | ◐ | Sensor overflow GAP on the Pi; hub queue GAP (HSQ); `recovery_gap` (`kill9 50`); storage buffer GAP (SBL); skipped-slot GAP (PF-24, tests 2026-12-04); on the Pi 2026-12-05: PF-24 GAP (59) and the hub.state jump GAP (5) | The paths below |

### Soil and supervisor (added with D2 and D3)
| Item | Status | Missing |
|---|---|---|
| Soil readings reach storage on the Pi (rung 5) | ✅ (C6 S1, 2026-12-05: 71 readings, `lost=0`, on period) | — |
| Soil unplug / replug handled | ✅ (SLH tests in WSL; pending GAP at stop SLS-08/09, 2026-12-04; on the Pi with the plant, C6 S2c 2026-12-05: offline → reinit → online, GAP of 11) | — |
| Supervisor starts, watches and restarts every process | ◐ (E0–E10: WSL tests and run; on the Pi under systemd 2026-12-03, start order, hub `kill -9` restart, storage hang restart, ordered stop; 3 h 26 min with 0 restarts and an ordered stop, 2026-12-05; C4 pre-soak part: `child_ready` and `tools/child_faults.sh`, 2026-12-05) | The rest of C4: full kill/hang counts, results recorded (restart storm and disconnect injection ✅ on the Pi 2026-12-07) |
| Heartbeats from every process | ✅ (all four beat on the Pi under the supervisor, 2026-12-03; storage's stopped beats caught as `heartbeat_timeout`) | — |

**Paths that still lose readings without a GAP:**
1. ~~A sensor read failure or offline spell: log lines only.~~ **Fixed in code 2026-12-04 (PF-24):** skipped slots go out as one GAP before the next reading. What's left: slots still pending when a sensor process stops or dies (rule 4).
2. The hub killed with records still in its queue (storage down at the same moment): DESIGN.md's "loss ≤ 1 batch". Doesn't arise in an undisturbed soak.
3. Messages already in a killed hub's socket buffer: a new hub can't see the counter jump. Both Pi hub kills lost 0, by timing. **Covered by hub.state (step 2 below):** on the Pi 2026-12-05 the 5 messages a frozen, killed hub held were stored as a GAP.
4. A sensor process crashing: its ring dies; the hub logs `sensor_restart`, no GAP, by design.

Plan for 2–4 (2026-12-04, Lily):
- **Step 1 ✅ in code 2026-12-04 (PF-26):** the hub writes a GAP for every counter jump it sees, so a lost frame on a reconnect to the same hub is now stored. Before this, a jump was only logged.
- **Steps 2–4, after the soak:** each process keeps a few bytes of state in `/run/plantpi` (tmpfs), which the supervisor clears when it starts.
  - Step 2 (path 3): the hub saves each sensor's expected counter, so a new hub can see the jump. **✅ In code 2026-12-04** (2a–2e: `hub.state`, which the supervisor clears at start; WSL run under the supervisor gave PASS with a stored GAP of 3). **✅ On the Pi 2026-12-05:** hub `SIGSTOP` under the service; the supervisor killed it at `heartbeat_timeout` (about 6 s) and restarted it 1.0 s later: `hub_state_loaded light_expected=1025 soil_expected=18`, `sensor_seq_gap sensor=light expected=1025 got=1030`, stored GAP of 5; `log_verify --sent 0..2512` PASS `lost=0`. **Decided 2026-12-05: in the soak build** (on in `make supervisor`).
  - Step 3 (path 4): each sensor saves its counter and next due time, so a restarted sensor carries on counting and counts its downtime as missed slots. This reverses the 2026-10-27 `sensor_restart` decision and needs Lucas's agreement.
  - Step 4 (path 2): the hub saves next `seq` + records still queued, so storage's `recovery_gap` counts what the lost queue held.
  - A reboot still wipes `/run`, so those cases stay under "loss ≤ 1 batch".
