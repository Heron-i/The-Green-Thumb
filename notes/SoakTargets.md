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
| **Jitter reporting in the light process:** only `light_probe` measures jitter today. Add a periodic `sample_stats` log line (p50 / p99 / max deviation) | the soak can show light p99 < 10 ms | ☐ next (10 min windows, partial window at `light_stop`) |

Pull wires at the sensor's end and keep them away from the 5 V pins (2 and 4). If the bus seems stuck, `i2cdetect -y 1` shows whether 0x23 and 0x36 still answer.

**Pulling VCC alone doesn't cut the BH1750's power** (found 2026-12-03): the chip is back-powered through the SDA/SCL pull-ups and keeps reading. For a power-loss test, unplug the whole 4-pin STEMMA connector at the sensor. Plugging VCC back in caused one lone `i2c_read_error`.

### L3. IPC and hub reliability
| Step | Closes |
|---|---|
| Storage `kill -9`, down 10 s, then restart | hub → storage reconnect on the Pi, `recovery_gap`, `seq_resume` |
| Storage down for about 20 min | hub queue overflow (1024 records at 1 Hz) → `hub_queue_full` → GAP |
| **PF-24 (decided):** the hub writes a GAP record for a sensor's offline spell, so the stored log shows *why* readings are missing. To plan: where the GAP's count comes from (the hub's estimate from elapsed time, or the sensor reporting how many slots it skipped when it comes back), and how it fits the `sensor_restart` rule, which deliberately writes no GAP | D4; GAP-less loss path 1 |
| **PF-23 (decided):** stored times reflect when a reading was taken, not when it reached the hub. The candidate is "ms since the reading was taken" in the hop-1 message's unused `seq` field, with the hub stamping receive time − age. This changes the meaning of a field in DESIGN.md's message table, so it needs a wire-format decision before code | D4; ±10 ms timestamps after a delay |

### L4. Storage and persistence
| Step | Closes |
|---|---|
| `make test` on the Pi (and `make memcheck` if Valgrind is installed) | message validation, and the WSL-only parts of both checklists, on the Pi's CPU and kernel |
| `timedatectl`: does the Pi get time over the PC's Ethernet? | a long run crosses midnight UTC more than once; an unsynced or jumping clock spoils timestamps and rollover (PF-20) |
| **PF-22:** keep storage's lock with the log directory it protects | deleting the run directory can't let a second storage in |

**Can wait:** PF-21 (only matters if storage restarts across midnight), per-stage latency timestamps (for the 72 h run).

### L5. Pipeline performance evaluation
- DESIGN.md *Evaluation plan*: IPC latency (UDS ping-pong), sensor-to-storage latency, storage write throughput (Baseline, Stress 1–3, and the (N, T) comparison), CPU and memory.
- **`soak_monitor.sh`:** every 60 s, append one CSV line: each process's CPU and RSS from `/proc`, SoC temperature and throttle flags (`vcgencmd`), free disk, log size. Itself detached (`setsid nohup` or a systemd unit), because jobs started in an SSH session die when it closes.
- **Only `soak_monitor.sh` blocks the soak.** The other experiments above (IPC latency, throughput, the (N, T) comparison) run after it, on the otherwise idle Pi. See [Final-Submission-Targets.md](../Final-Submission-Targets.md).

## Lucas's track

### C1. Mechanism D works
From DESIGN.md's *Mechanism D* rows and *Data loss and corruption* table:
- Injected `write()` / `fsync()` errors: 100% logged (`storage_write_error` / `fsync_error` + `storage_degraded`), 0 silent losses.
- 20 SIGTERM restarts: 0 records lost.
- 50 random storage `kill -9`s during logging: 0 corrupt records.
- Recovery time: storage start → scan complete < 1 s; first accept < 1 s after that.
- Storage outage longer than the queue (small test cap): 0 accepted readings lost; GAP count = refused count.

### C2. Soil
| Step | Closes |
|---|---|
| **Rung 5 with the plant (D2):** soil + light into one hub and storage, about 1 h at the real 60 s soil period, with soil unplug/replug | soil on the Pi; both streams interleaved with their own contiguous counters; `log_verify --sent` |
| **Jitter reporting in the soil process:** a periodic `sample_stats` line (p50 / p99 / max deviation), like light's | the soak can show soil p99 < 10 ms |

### C3. Sensors and analysis
- I2C failure-rate reporting per sensor (first-attempt failure rate; < 0.1% skipped).
- Sensor accuracy rows (light and soil).
- The analysis engine (plant-care alerts): not needed for the soak.

### C4. Individual process termination (needs L1)
Fault-isolation tests from DESIGN.md's *Fault isolation and restart* table, before the soak relies on them: at least containment, crash detection and restart time, hang detection, and no restart storm. Includes the fault-injector script.

### C5. Hardware and storage failure checks
Not needed for the 48 h soak:
- Power-pull tests (20 pulls) and the remaining fault-injection rows.
- Disk-full and read-only handling (PF-09).

## Joint

### Phase 3: evaluation data the soak must capture
The 48 h soak can't be rerun before the deadline, so anything EVALUATION.md takes from it has to be logged from the first minute:
- **Choose the domain-specific metric now** (e.g. lux across day/night, or soil moisture falling between waterings). If it needs logging that doesn't exist yet, build that before the soak.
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
  - timestamps only move forward and match each sensor's period except at GAPs;
  - the midnight rollovers happened.

### Phase 5: 2–4 h rehearsal
The full system (supervisor, light, soil, hub, storage) through start → monitor → stop → report at a shorter length. Fix what it turns up. This also closes the "extended operation" checklist items.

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
| BH1750 readings stay valid during extended operation | ◐ | ≈25 min of Pi runs with 0 failed reads; values follow a hand cover; p99 jitter 110 µs | A run of hours; cover check at start and end (Phase 5) |
| I2C failures are detected and handled | ✅ | LSR-06–09 (retry, budget, short read, reuse after outage), LLP-04; on the Pi 2026-12-03 (L2): SDA pulled, `i2c_read_error` per failed read, sensor stays online under 10 failures | — |
| Offline detection and recovery work | ✅ | SHR-03, SHS-02/03, LLP-05–07, LSI-01; on the Pi 2026-12-03 (L2): unplug → `sensor_offline` → 5 s probes → `sensor_reinit` → `sensor_online`, correct values right away, hub `sensor_timeout` / `sensor_resumed` | — |
| Sensor failures produce logs or GAP records | ◐ | Logs tested (LLP-04–07) and seen on the Pi (L2, 2026-12-03); overflow GAP shown on the Pi (204, all accounted for) | The PF-24 hub GAP (L3): the L2 service run lost ≈53 light slots with `gaps=0` |

### IPC and hub reliability
| Item | Status | Done | Missing |
|---|---|---|---|
| `hub.sock` and `storage.sock` stay usable over extended operation | ◐ | Pi runs of 10, 9 and 3 min; sockets reused after every hub restart; WSL fault rounds | A run of hours; a storage restart on the Pi |
| Reconnect and backoff | ◐ | ICR-01–08, IPL-02/03; on the Pi the sensor reconnected 0.55 s and 1.4 s after the hub came back; HSR / HSS-04 / HSL-02 and H9 in WSL | Hub → storage reconnect on the Pi |
| Queue limits and overflow | ◐ | Sensor ring overflow on the Pi at 64 s → GAP 204; HSQ, SBL, PND in WSL | Hub queue and storage buffer overflow on the Pi |
| Message validation | ◐ | IFD, IPL-05, MSD, HAC, RCD, SRX in WSL | `make test` on the Pi |
| Sequence numbers and timestamps | ◐ | Sequence numbers ✅ on the Pi (new hub resumed at 19 and 73, `lost=0`); receive-time stamping tested (HAC); UTC-day file names correct | The PF-23 fix; PF-21 open; no forward-only timestamp check; clock wait unseen (PF-20) |
| Refused readings become GAP records | ◐ | Sensor overflow GAP on the Pi; hub queue GAP (HSQ); `recovery_gap` (`kill9 50`); storage buffer GAP (SBL) | The PF-24 hub GAP; the paths below |

### Soil and supervisor (added with D2 and D3)
| Item | Status | Missing |
|---|---|---|
| Soil readings reach storage on the Pi (rung 5) | ☐ | The plant; C2 |
| Soil unplug / replug handled | ◐ (SLH tests in WSL) | On the Pi, with the plant |
| Supervisor starts, watches and restarts every process | ◐ (E0–E10: WSL tests and run; on the Pi under systemd 2026-12-03, start order, hub `kill -9` restart, storage hang restart, ordered stop) | C4 (fault-isolation tests) |
| Heartbeats from every process | ✅ (all four beat on the Pi under the supervisor, 2026-12-03; storage's stopped beats caught as `heartbeat_timeout`) | — |

**Paths that still lose readings without a GAP:**
1. A sensor read failure or offline spell: log lines only. **Being fixed (PF-24).**
2. The hub killed with records still in its queue (storage down at the same moment): DESIGN.md's "loss ≤ 1 batch". Doesn't arise in an undisturbed soak.
3. Messages already in a killed hub's socket buffer: a new hub can't see the counter jump. Both Pi hub kills lost 0, by timing.
4. A sensor process crashing: its ring dies; the hub logs `sensor_restart`, no GAP, by design.
