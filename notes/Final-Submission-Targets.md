# Final Submission Targets

These are the TPD3 items that **don't** block the 48 h soak. TPD3 is due **Wed 2026-12-09**. Pre-soak work is in [SoakTargets.md](notes/SoakTargets.md). Most of this list can be written while the soak runs. The EVALUATION.md sections wait for its data.

✅ = complete; ◐ = partly done; ☐ = not started.

## Group: repository
| Item | Status | Description |
|---|---|---|
| Source code and history | ◐ | Commit the outstanding work. Keep the full history, with no squash merges (40+ commits across both partners is already met). |
| CLAUDE.md | ✅ | Project rules and commands. |

## Group: docs
| Item | Status | Description |
|---|---|---|
| README.md | ☐ | Setup from scratch: Pi OS and I2C, sensor wiring, building and testing (`make test`), installing `tools/green-thumb.service`, running and verifying (`log_verify`). |
| PROBLEM.md | ◐ | Revise from the proposal to the final system: light + soil, Mechanisms D and E as built. |
| DESIGN.md | ◐ | Bring up to date with the final build: supervisor/systemd, PF fixes, the 48 h soak, and anything descoped. |

## Group: EVALUATION.md (3–4 pages, after the soak)
| Item | Status | Description |
|---|---|---|
| Latency/timing, idle | ◐ | From the soak: jitter p50/p99 (the `sample_stats` lines: light built 2026-12-04, soil 2026-12-04, both ✅ on the Pi 2026-12-05) and fsync timing. The existing `light_probe` and rung 3–4 numbers add to it. Pre-soak idle numbers (SoakTargets.md C6 S1, 71 min): light p99 123–154 µs per 10 min window, soil p99 1126 µs over one 60 min window; C6 S2–S3 (loaded, faults, restarts) stayed under 10000 µs in every window (light ≤ 852, soil ≤ 1240). Still from the soak: the 48 h jitter and fsync timing. |
| Latency/timing, loaded CPU | ☐ | A separate short run under a CPU hog (e.g. `stress-ng`), compared with idle. |
| CPU and RSS per process | ☐ | From the `soak_monitor.sh` CSV, idle and across the soak. |
| Domain-specific metric | ☐ | The metric chosen in SoakTargets.md Phase 3. |
| Fault-injection results with log excerpts | ◐ | Rung 3–4 hub kills exist. Add the C4 fault-isolation runs and `storage_faults.sh` rounds. |
| Mechanism comparisons | ☐ | D: batched commits vs. per-record fsync. E: recovery with vs. without the supervisor. |
| Limitations | ☐ | What the evaluation doesn't cover (see Pipeline-Findings.md *Still open*), plus:<br>• **No real-time clock:** without network time, timestamps are wrong after a boot, and daily rollover and retention stop, so an offline spell of several days goes into one segment file. A battery-backed RTC (e.g. a DS3231 on the same I2C bus) would fix both.<br>• **Remote alerts need a network:** no user alerts exist yet; any future remote alert depends on the Pi's Wi-Fi or Ethernet, while a local indicator (LED or small screen) would work offline.<br>• **Fragile prototype:** the board and wiring are exposed (open board, STEMMA/jumper cables, a probe top that isn't waterproofed), so water, dust and handling can cause I2C errors or damage. DESIGN.md's *Wiring and enclosure* row gives the ideal build (soldered connections, a sealed enclosure). |
| 48 h soak proof | ☐ | Timestamped logs covering the 48 h, plus the `soak_report.sh` output. |

## Per partner
| Item | Lily | Lucas | Description |
|---|---|---|---|
| PROMPTLOG.md | ☐ | ☐ | 6–10 annotated episodes, including a review of the partner's work, a rejected/modified diff, a hardware-feedback debugging session and a revised plan. |
| REFLECTION.md | ☐ | ☐ | One page: how the project went, where Claude did and didn't work well, bugs caught. |
| .jsonl transcripts | ◐ | ◐ | The TPD2 sessions are in `Transcript_History/`. Add the TPD3-period sessions. |
