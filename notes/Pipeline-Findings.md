# Pipeline Findings

Adversarial review of branch `Menu-Mechanism-D` (Lucas's Mechanism D storage work) against `DESIGN.md` and `Sensor-Pipeline.md`, before it merges to `main`. Reviewed 2026-10-26 at commit `7741f69`, covering every change since the `main` merge `d9344f3`.

**How it was checked:** every new or changed file in `src/`, plus `tools/storage_faults.sh` and the `DESIGN.md` / `Sensor-Pipeline.md` edits, was read line by line. No code was changed. `storage_main`, `storage_feed` and `log_verify` were built into a scratch directory, and `tools/storage_faults.sh sigterm 2` was run once in WSL (see PF-04).

**Labels:**
- **[Both docs]:** contradicts `Sensor-Pipeline.md` *and* `DESIGN.md`.
- **[Breaks plan]:** a change that stops something `Sensor-Pipeline.md` intends from working as planned.
- **Confirmed:** shown by reading the code and, where noted, by running it. **Plausible:** follows from the code but not seen happening.

## Summary

| ID | Finding | Contradicts | Severity | Status |
|---|---|---|---|---|
| PF-01 | The hub can't stamp `seq` when a message arrives | [Both docs] [Breaks plan] | High | Resolved (2026-10-28): hub built to the decision |
| PF-02 | The hop-2 sender can't reuse the `ipc_sock` seam | Sensor-Pipeline.md [Breaks plan] | High | Resolved (2026-10-28): seam gained `recv`; sender built |
| PF-03 | A storage `kill -9` loses records with no trace in the log | [Both docs] | High | Resolved (2026-10-28): the hub sender follows it; seen end to end in WSL |
| PF-04 | `storage_faults.sh` fails every round | Tooling (confirmed by a run) | High | Resolved (2026-10-26) |
| PF-05 | `kill9` rounds verify the log before recovery has run | Tooling (plausible) | Medium | Resolved (2026-10-26) |
| PF-06 | Records from the end of a day go into the next day's segment | DESIGN.md | Medium | Resolved (2026-10-26) |
| PF-07 | A storage-made GAP record carries the gap's end time | DESIGN.md | Medium | Resolved (2026-10-26) |
| PF-08 | Commits are not logged and fsync is not timed | DESIGN.md (2 rows) | Medium | Resolved (2026-10-27) |
| PF-09 | DESIGN.md describes disk-full and read-only handling as done | DESIGN.md | Medium | Resolved in docs (2026-10-26); handling not built |
| PF-10 | Storage heartbeat: not built, and DESIGN.md disagrees with itself | DESIGN.md | Medium | Resolved in docs (confirmed 2026-12-01 by Lily); built with Mechanism E (E7) |
| PF-11 | The (N, T) batching experiment can't run as specified | DESIGN.md | Low | Resolved (2026-10-27); the experiment itself is not run yet |
| PF-12 | The verifier doesn't compare against the hub's sent `seq`s | DESIGN.md | Low | Resolved (2026-10-27); the hub's `hub_stop` sent range added 2026-10-28 |
| PF-13 | `clock_unsynced` / `clock_synced` are never logged | DESIGN.md | Low | Resolved (2026-10-27) |
| PF-14 | Some log lines are missing their `key=value` fields | DESIGN.md | Low | Resolved (2026-10-27) |
| PF-15 | Doc errors: "lux" range check, wrong decode function | [Both docs] / DESIGN.md | Low | Resolved (2026-10-26) |
| PF-16 | Socket calls outside `src/common/ipc_sock.c` | Sensor-Pipeline.md | Low | Resolved in docs (2026-10-27) |
| PF-17 | Lily's Status section edited; "storage is done" overclaims | Sensor-Pipeline.md | Low | Resolved (2026-10-27) |
| PF-18 | The log sink was chosen by one side | Sensor-Pipeline.md | Low | Resolved in docs (2026-10-27) |
| PF-19 | The Code map is out of date | Sensor-Pipeline.md | Low | Resolved (2026-10-27) |
| PF-20 | Smaller storage edge cases | DESIGN.md | Low | Resolved (2026-10-27); clock wait seen on the Pi 2026-12-04 |
| PF-21 | Records from before a restart across midnight go into the next day's segment | DESIGN.md | Medium | Open (found 2026-10-28, after this review) |
| PF-22 | Deleting the run directory defeats the one-listener lock | Both docs | Low | Fixed for storage 2026-12-04 (log-dir lock); hub still open |
| PF-23 | Readings delayed before the hub get the hub's late receive time | DESIGN.md | Low | Fixed in code and DESIGN.md (2026-12-04); on-Pi check pending |
| PF-24 | A sensor offline spell leaves no GAP record in the log | DESIGN.md | Medium | Fixed in code and DESIGN.md (2026-12-04); on-Pi check pending |
| PF-25 | Every test binary recompiled the whole library, so test runs took minutes | Tooling (confirmed by timing) | Medium | Resolved (2026-12-02): library compiled once; the slow `/mnt/c` checkout is still open |
| PF-26 | A counter jump the hub sees is only logged, never stored as a GAP | Sensor-Pipeline.md | Medium | Fixed in code (2026-12-04), with the hub-restart case (step 2, `hub.state`); paths 2 and 4 still open |

Resolved since the first pass: `storage_main.c` now exists, `seq_resume` is documented in DESIGN.md, and DESIGN.md's memory budget now matches the single pending buffer (see *What meets the plans*).

**Progress (2026-10-26):** PF-01 to PF-03 are settled on paper in both documents. Each finding below has a **Resolution** line saying what was decided and what is still to do. Later the same day, PF-04 and PF-05 were fixed in code, PF-03's rule was built as `gt_next_seq` and used by `storage_feed`, and `sigterm 20` and `kill9 50` were run with 0 failed checks. Storage itself was not changed.

## High: the `seq_resume` hand-off and the hub

These three come from the same change: on every connect, storage now sends the hub an 8 B `seq_resume` reply, and DESIGN.md says "the hub continues from the next value". They decide the hub's design, so they should be settled in the PR before the hub is written.

### PF-01: The hub can't stamp `seq` when a message arrives [Both docs] [Breaks plan]
- **Sensor-Pipeline.md** (*Decisions*, "Hop 2 … carries the 24 B on-disk record", 2026-10-23): the hub stamps `seq` and the µs time and builds the whole record, CRC included, as each message arrives; the record then waits in the 1024-record queue. `include/hub/hub.h` matches: `gt_hub_accept(h, msg, now_us, gt_record *out)` returns a finished record.
- **DESIGN.md:** the hub stamps `seq`; the hub queue is "1024 records × 24 B"; Mechanism E requires that processes "tolerate unavailable peers during startup".
- **What breaks:** a hub that has just started doesn't know its `seq` until storage replies. If storage is down or still recovering when the hub starts, which Mechanism E says must be tolerated, `gt_hub_accept` can't fill `seq` and so can't compute the CRC. The hub must either stop taking sensor messages (breaking Mechanism E) or queue records without a `seq` and stamp `seq` + CRC at send time, which changes `hub.h`, what the queue holds, and DESIGN.md's "records" wording.
- **Still possible:** the timestamp can still be taken on arrival, so a queued record keeps its real receive time.
- **Resolution (decided 2026-10-26, docs only):**
  - **The rule:** the hub stamps the time on arrival, and `seq` + CRC just before `send()`. The 1024-record queue holds records without `seq` or CRC, and a `seq` is used only when `send()` returns OK.
  - **Where it's written:**
    - Sensor-Pipeline.md: the new *Hub contract (hop 2)* section, a Decisions bullet, an amendment note on the 2026-10-23 hop-2 Decision, and the *Later* bullets.
    - DESIGN.md: both Hub → storage rows, the hub-queue budget row, and *At what rate*.
  - ~~**Still to do:** rewrite the `gt_hub_accept` comment in `include/hub/hub.h` when the hub steps start.~~ **Done (2026-10-28, hub step H2):** `include/hub/hub.h` now says the record leaves accept with `seq` 0, and `src/hub/hub.c` builds it that way (HAC-01).

### PF-02: The hop-2 sender can't reuse the `ipc_sock` seam [Breaks plan]
- **Sensor-Pipeline.md** (*Later*): the sender "reuses the `ipc_sock` seam to send 24 B records".
- **The seam can't receive:** `gt_sock_ops` has only `connect`, `send`, `disconnect` and `destroy` ([include/common/ipc_sock.h:19-32](../include/common/ipc_sock.h#L19-L32)).
- **What `seq_resume` needs:** a `recv` op; a third state between connecting and sending ("connected, waiting for the reply"), where the plan's state machine (*IPC client: connection and ring rules*) has only DISCONNECTED and CONNECTED; and a rule for a reply that never comes, without blocking (`storage_feed` simply waits up to 2 s). `tests/fake_sock.h` would need the same additions.
- **DESIGN.md** documents the reply, so it is consistent here; Sensor-Pipeline.md is not.
- **Resolution (decided 2026-10-26, docs only):**
  - **The seam:** `gt_sock_ops` gains a non-blocking `recv` op. It returns 0 bytes when nothing is waiting and `GT_ERR_IO` when the peer has closed.
  - **The sender:** it gets an `AWAITING_RESUME` state between DISCONNECTED and SENDING, and sends nothing until the reply arrives. A reply that doesn't come within 2 s, or a bad one, means disconnect and retry with backoff.
  - **Where it's written:** in Sensor-Pipeline.md's *Hub contract (hop 2)*: the state diagram, the API sketch (`hub_sender.h`), the `fake_sock.h` additions and the reserved test prefixes (`HSO`, `HSR`, `HSS`, `HSQ`, `HSL`).
  - ~~**Still to do:** the header, fake and sender, test first.~~ **Done (2026-10-28, hub steps H1 and H4–H7):** the seam's `recv` op (`ipc_sock.h`, `ipc_sock.c`, `fake_sock.h`) and `src/hub/hub_sender.c` with its three states, test first (HSO, HSR, HSS, HSQ, HSL). HSL runs the sender against the real `gt_storage_serve`, so the real `recv` reads the real reply.

### PF-03: A storage `kill -9` loses records with no trace in the log [Both docs]
- **Sensor-Pipeline.md** treats every loss as visible: "whichever component refuses a reading records the gap"; a message lost in transit shows up as "the jump in the counter" (`sensor_seq_gap`); ladder rung 4 requires the data counters plus `gap.value` to "cover every counter".
- **DESIGN.md:** the row "Storage killed (`kill -9` or OOM) with an unsynced batch" promises one GAP record covering the lost range (`recovery_gap`), and the Evaluation plan counts lost readings as "seqs the hub sent − seqs committed − seqs covered by a GAP record".
- **What breaks:** this PR changed the hand-off to "storage replies with its last **accepted** `seq` … and the hub continues from the next value". After a `kill -9`, the accepted-but-unsynced records are gone, so the reply is the last `seq` on disk. A hub that continues from there reuses the lost records' `seq`s: no hole appears, no GAP is written, and the hub's sent list holds the same `seq` twice, so the Evaluation plan's formula no longer works.
- **The code disagrees with itself:** the header comment in [src/storage/storage_feed_main.c:11-12](../src/storage/storage_feed_main.c#L11-L12) says the next records "start a recovery_gap", but the code sends from `resume + 1` ([src/storage/storage_feed_main.c:73](../src/storage/storage_feed_main.c#L73)), so it never does. `storage_faults.sh`'s check that "the reply equals the last `seq` on disk" passes precisely because the loss isn't marked.
- **Proposed fix (a DESIGN.md decision):** a hub that is still running keeps its own counter, so storage sees the hole and writes the GAP; only a freshly started hub uses `resume + 1`. In short, the next `seq` is the larger of the hub's own next `seq` and `resume + 1`.
- **Resolution (decided 2026-10-26, docs only): the proposed fix was adopted.**
  - **The rule:** next `seq` = max(own next, `resume + 1`), where the hub's own counter is 1 + the last `seq` whose `send()` succeeded.
  - **Storage needs no change:** `gt_seq_check` already returns GAP for a hole, and `recovery_gap` is logged.
  - **DESIGN.md:**
    - The hub row states the max rule.
    - The Storage-killed row no longer says "no GAP record". It names the cases with no GAP: the hub restarted too (shown by `unclean_shutdown` only), or the log was empty.
    - The `has_last` field says only a fresh hub starts at 0.
    - The Evaluation plan's lost-readings formula is marked exact within one hub run. Power pulls use the "loss ≤ 1 batch" target instead.
  - **Sensor-Pipeline.md:** a new Decision (with the rejected alternative), plus the Mechanism D *Not done yet* bullet.
  - **The rule is shared:** a pure `gt_next_seq` in `storage_proto.h`, called by both the hub's sender and `storage_feed`, so the fault rounds test the hub's own numbering code.
  - **Done (with PF-04/05, 2026-10-26):**
    - `gt_next_seq` written test first (NSQ 8/8, red then green).
    - `storage_feed` uses it, its header comment is fixed, and its new `-r` mode keeps its counter across storage restarts.
    - `storage_faults.sh` runs one feed across all rounds. In `kill9 50`, each of the 50 kills left exactly one GAP, written at the next start (round *n* showed `gaps=n−1`, and the settle start added the 50th; 5493 readings covered). The final check found sent = committed + GAP-covered.
  - ~~**Still to do:** the hub's hop-2 sender calls `gt_next_seq` (PF-02's sender steps).~~ **Done (2026-10-28):** the sender calls it on every reply. HSS-04 and HSL-02 show a running sender leaving a hole after a storage `kill -9`, and storage writing the GAP. In the WSL end-to-end run (hub step H9: real `storage_main` and `hub_main`, storage `-n 16`, killed after its second commit), storage restarted at 31, the hub resumed at 46, and storage logged `recovery_gap`; the log held one GAP of 14 readings.

## Tooling bugs

### PF-04: `storage_faults.sh` fails every round (confirmed by a run)
A run of `tools/storage_faults.sh sigterm 2` in WSL:

```
FAIL round 1: expected an empty-log reply, got:
FAIL round 2: expected seq_resume last=59, got:
storage_faults: 2 sigterm rounds, 2 failed checks
```

Storage itself was correct: the feed's output file later held `seq_resume: last=59, sending from 60`, and the round log showed `storage_stop clean=1` with no `unclean_shutdown`.
- **Cause:** `storage_feed` prints with `printf`, and stdout redirected to a file is fully buffered until the program exits. The script reads the file after `sleep 0.2` ([tools/storage_faults.sh:97-98](../tools/storage_faults.sh#L97-L98)), before the line has been written.
- **Fix:** `setvbuf(stdout, NULL, _IOLBF, 0)` (line buffering) or an `fflush(stdout)` after the reply line in `storage_feed`, then re-run `sigterm 20` and `kill9 50`. The PR's status table marks these runs "Not recorded", which is accurate.
- **Resolution (2026-10-26):**
  - `storage_feed` sets line buffering first thing in `main`. A smoke run showed the reply line in the output file while the feed was still running.
  - The script no longer sleeps a fixed time. It waits up to 5 s for the round's `seq_resume:` line.
  - **Also found while fixing it:** a `kill -9` leaves the old socket file behind, so the old "wait for the socket" step returned before the new storage had recovered. The script now waits for storage's `storage_start` log line.
  - **Results:** `sigterm 20` gave 0 failed checks: 1773 sent, 1773 committed, 0 GAP readings. `kill9 50` is under PF-05.

### PF-05: `kill9` rounds verify the log before recovery has run (plausible)
- `log_verify` runs right after the kill, before the next start's recovery ([tools/storage_faults.sh:116-117](../tools/storage_faults.sh#L116-L117)).
- A SIGKILL can cut a large `pwrite` short, leaving a partial tail. DESIGN.md allows that, because recovery truncates it, and its target is "0 corrupt records accepted **after restart**". The verifier would still report `partial_tail` as a failure.
- **Fix:** in `kill9` mode, start and stop storage once (so recovery runs) before verifying, or verify at the start of the next round.
- **Resolution (2026-10-26):**
  - **The recovery pass:** each `kill9` round now pauses the feed, starts storage once so it recovers (it must log `unclean_shutdown`), SIGTERMs it (it must log `storage_stop clean=1`), and only then runs `log_verify`.
  - **Also found while fixing it:** the old 0.1–0.9 s kill delay always landed before storage's 1 s flusher tick. A trial run showed `data=0` in every round with 0 failed checks: nothing was ever committed, every loss hit the empty-log case (no GAP), and torn-tail recovery was never exercised. The `kill9` delay is now a random 1.0–2.9 s, so kills land anywhere in the flush cycle.
  - **Results:** `kill9 50` gave 0 failed checks and `corrupt_files=0` in every round: 18742 sent = 13249 committed + 5493 GAP-covered.
  - **Not shown:** whether any of the 50 recoveries actually cut a torn tail (`records_removed > 0`). The script deletes its work directory after a passing run, so that evidence wasn't kept.

## Contradicts DESIGN.md (storage)

### PF-06: Records from the end of a day go into the next day's segment
- **DESIGN.md:** "one segment file per UTC day".
- `gt_flusher_tick` rolls over to the new day's segment *before* it flushes ([src/storage/storage_server.c:212-228](../src/storage/storage_server.c#L212-L228)), and `gt_storage_rollover` doesn't flush first. Up to about 60 s of records received before midnight are written into the new day's file.
- **Fix:** flush (or attempt to) before switching segments.
- **Resolution (2026-10-26):** the fix was adopted.
  - **The change:** `gt_storage_rollover` flushes pending records into the old segment before creating the new one, and its events are passed on. If that flush fails, the existing degraded path cuts the old tail and the records go into the new segment.
  - **Remaining limit:** records that arrive between midnight and the flusher's next pass (≤ 1 s) still go into the old day's file. This is now written in DESIGN.md.
  - **Tests:** SRO-13 and SRO-14 are new. SRO-11, SRO-12 and FTK-05 were changed with approval, because they asserted the old behaviour; each kept its scenario. All were seen red, then green.

### PF-07: A storage-made GAP record carries the gap's end time
- **DESIGN.md** record table: a GAP's timestamp is the "gap start"; "a gap ends at the timestamp of the next DATA record".
- `gt_seq_gap_record` uses the incoming record's timestamp ([src/storage/storage_seq.c:42](../src/storage/storage_seq.c#L42)), so start and end come out identical and the gap's length is lost. Its `seq` (the first refused reading) and `value` are correct.
- **Resolution (2026-10-26):**
  - **The rule:** a storage-made GAP is stamped with the last accepted record's time, the earliest the gap could have started.
  - **After a restart:** recovery reports the newest record's time (`last_timestamp_us` in `gt_scan_result`, `gt_recover_report` and `gt_storage_open_info`), so a GAP found after a `kill -9` gets it too.
  - **Signature change:** `gt_seq_gap_record` gained a `last_accepted_us` argument.
  - **Tests:** RSC-10, SRV-11, SOP-13 and SFL-11 are new, and SBL-03 gained a timestamp check. SQG-07 and SFL-03 were changed with approval, because they asserted the end time. All were seen red, then green (322 tests).
  - **Real process:** in a manual `kill -9` run, the GAP for seqs 372–458 carried record 371's time, and the next record showed it lasted 1.063 s. `storage_faults.sh kill9 5` and `sigterm 3` still gave 0 failed checks.

### PF-08: Commits are not logged and fsync is not timed
- **DESIGN.md**, Mechanism D: "Every commit logged with count and duration; report fsync p50/p99". The `fsync_slow` row: "fsync duration measured on every commit; log any fsync over 1 s".
- `gt_storage_flush` reports no event on success and doesn't time the fsync, so neither row can be measured.
- **Resolution (2026-10-27):**
  - **Timing inside storage:** an optional monotonic clock (`gt_storage_set_clock`) times every commit, write + fsync (`commit_us`) and the fsync alone (`fsync_us`). That includes the rollover pre-flush and the shutdown flush. `gt_storage_stats` gains `commits`, `last_commit_records`, `last_commit_us` and `last_fsync_us`.
  - **Logging:** `gt_storage_log_commit` logs `storage_commit records=N commit_us=T fsync_us=F` at INFO, then `fsync_slow fsync_us=F records=N` at WARN for an fsync over 1 s. The flush thread calls it once per pass, and `storage_main` around the final shutdown.
  - **p50/p99:** worked out offline from the `storage_commit` lines (decided 2026-10-27), so no state is kept in the process.
  - **Tests:** SFL-12 to SFL-15, FTK-07 and FTK-08 are new. FTK-02 was changed with approval: it asserted that a healthy flush logs nothing. All were seen red, then green.
  - **WSL check:** a 3 s run at 200 Hz logged four commits (fsync 4.6–7.7 ms) whose records add up to the 612 committed.

### PF-09: DESIGN.md describes disk-full and read-only handling as done
- The `storage_disk_full` row (`ENOSPC`, `statvfs`, the 64 KB reserve) and the `storage_readonly` row (`EROFS`) read as built. Nothing in `src/` mentions `statvfs`, `ENOSPC` or `EROFS`; a full card shows up only as `storage_write_error` + `storage_degraded`.
- Lucas's *Not done yet (Mechanism D)* list says so. DESIGN.md should mark both rows as planned until they land.
- **Resolution (2026-10-26, docs only):**
  - **Disk-full row:** ENOSPC / `statvfs` and `storage_disk_full` are marked planned. The built parts (backlog at 50/75/90%, refuse and count when the buffer is full, the GAP on recovery) are left as they were.
  - **Read-only row:** marked `Storage (planned)`, matching the *Analysis (planned)* rows.
  - **Today's behaviour is stated in both rows:** a full card or EROFS shows as `storage_write_error` (or `fsync_error`, or `segment_create_error` at rollover) + `storage_degraded`, with the records kept in memory.
  - ***With what retention*:** the disk-full steps and the 64 KB reserve are marked planned too.
  - **Still to do:** the handling itself, which needs a "disk full" status out of the file seam first (Lucas's *Not done yet*).

### PF-10: Storage heartbeat: not built, and DESIGN.md disagrees with itself
- The architecture diagram has the **flush thread** send a 1 Hz heartbeat to `sup.sock`; the `fsync_slow` row says the **rx thread** sends it (so a stalled fsync can't stop it).
- Neither is built; `storage_main.c` says it "arrives with Mechanism E". DESIGN.md needs one answer before it is.
- **Resolution (proposed 2026-10-27, docs only; pending Lucas):**
  - **The proposal:** the **rx thread** sends it, as the `fsync_slow` row already said. The flush thread can sit in a stalled `fsync()`, so a heartbeat from it would stop exactly when the supervisor needs to tell "slow" from "hung".
  - **Where it's written:** DESIGN.md's diagram arrow now runs from the rx thread to `sup.sock`. Sensor-Pipeline.md has a Mechanism D Decisions bullet marked *pending Lucas*, and its *Not done yet* points to it.
  - **What building it needs:** `gt_storage_serve`'s `poll()` gets a 1000 ms timeout instead of `-1`, and `gt_storage_stats` gains the time the current flush started (the beat carries "flush in progress since t" and the committed count).
  - **Confirmed (2026-12-01, Lily, who now owns the heartbeat):** the rx thread sends it. The beat carries `stall_ms` (time since the flush thread last finished a pass) in place of "flush in progress since t"; see Sensor-Pipeline.md *Decisions (Mechanism E)*.
  - **Still to do:** build it with `sup.sock` (Mechanism E, step E7).

### PF-11: The (N, T) batching experiment can't run as specified
- **DESIGN.md**, Mechanism D: compare fsync count, latency and CPU at (N, T) = (1, 1 s), (64, 10 s) and (64, 60 s).
- N and T are compile-time `#define`s, and the flush thread checks only once a second ([src/storage/storage_server.c:26](../src/storage/storage_server.c#L26)), so N = 1 can't mean one fsync per record, and the N = 64 trigger can be up to 1 s late.
- **Resolution (2026-10-27):**
  - **Run-time N and T:** `storage_main -n N -t T_SECONDS` (N 1..43,690, T 1 s..1 day; default 64 / 60 s) sets them through the new `gt_storage_set_batch` → `gt_pending_set_limits`. `storage_start` logs `batch_n` / `batch_t_s`. The `#define`s stay as the defaults, so no existing test changed.
  - **The flusher is woken at N:** between its 1 s passes, `gt_flusher_run` waits in the new `gt_storage_wait_due` on a condition variable (`CLOCK_MONOTONIC` on Linux) instead of sleeping. The append that makes a flush due wakes it, so N = 1 is one fsync per record and N = 64 is no longer up to 1 s late. T, rollover and the clock checks stay on the 1 s pass. On stop, `storage_main` calls the new `gt_storage_wake`.
  - **Two changes from the plan:**
    - **Signal on "becomes due", used once.** The plan said a wait returns while pending ≥ N. That would make the flusher spin after a failed flush, because the records stay pending. Now the signal fires only when an append turns a flush from not due to due, and each wait uses it up (SWT-03).
    - **The two cross-thread tests also check timing.** The plan said they would check return values only, but a wait that ignored the wake would still return 1 at its 2 s timeout. SWT-04/05 therefore also check the wait ended in under 1.5 s.
  - **Tests, written first:**
    - `PNL` (`tests/storage/test_pending_limits.c`, 5 cases);
    - `SBT` (`tests/storage/test_storage_batch.c`, 4 cases);
    - `SWT` (`tests/storage/test_storage_wait.c`, 6 cases, two of them on a real second thread).

    PNL replaced the plan's "defaults equal the `#define`s" case, which PND-05/06 already cover.
  - **Docs:** DESIGN.md *How writes are batched* (the options and the wake) and the Evaluation plan's (N, T) line; Sensor-Pipeline.md's Mechanism D Code map, a Decisions bullet, the three prefixes and a verification step.
  - **Still to do:**
    - The real-process check: `storage_main -n 1 -t 1` with `storage_feed SOCK 50 10` should log about 50 `storage_commit records=1` lines.
    - The (N, T) experiment itself, on the Pi.

### PF-12: The verifier doesn't compare against the hub's sent `seq`s
- **DESIGN.md**, Test tooling: the verifier "then compares the log against the hub's sent-sequence log".
- `log_verify` checks every CRC, that `seq` strictly increases across segments, and that every hole is covered by a GAP, but there is no hub yet to compare against. Together with PF-03, a `kill -9` loss is currently undetectable.
- **Resolution (2026-10-27):**
  - **The rule:** compare ranges, not a per-`seq` log. Within one hub run the sent `seq`s are one unbroken range A..B: a `seq` is used only when `send()` succeeds, and a running hub's counter stays ahead of storage's reply (PF-03). A passing report already guarantees every `seq` from its first to its last is stored or GAP-covered, so:
    - lost = the sent `seq`s outside that range (`sent_seq_lost`);
    - a `seq` after B fails as `seq_not_sent`;
    - `seq`s before A are earlier hub runs and are allowed.
  - **Changed from the plan:** checking `data + gap_readings = B − A + 1` was dropped. It only held because `storage_feed` never sends a GAP. A hub GAP has its own `seq`, and its value counts refused readings that never got a `seq`, so the sum would break once the hub exists.
  - **The code:**
    - `gt_verify_sent` in `log_verify.h` / `log_verify.c`, written test first (VSR-01 to VSR-07 in `tests/verify/test_verify_sent.c`).
    - `log_verify [--sent A..B] DIR` prints `sent=N lost=L` and fails on a mismatch.
    - `storage_faults.sh`'s settle check uses it in place of the bash arithmetic. It still checks N = B − A + 1 (no `seq` reused) and that the log starts at A, since its log starts empty.
  - **Docs:** DESIGN.md *Test tooling → Verifier*; Sensor-Pipeline.md's Mechanism D Code map, a Decisions bullet, the `VSR` prefix and the settle-check description.
  - **Tests:** `make test`, `make asan` and `make memcheck` all pass with VSR included (2026-10-27).
  - **Still to do:**
    - Record a `storage_faults.sh sigterm` / `kill9` run with the new check.
    - ~~The hub logs its own sent range when it stops (hub step H8), so the same flag works on the Pi.~~ **Done (2026-10-28):** `hub_main` logs `hub_stop sent=N first_seq=A last_seq=B refused=R dropped=Q`. In the H9 run, `log_verify --sent 156..274` on the second hub run's range passed with `lost=0`.

### PF-13: `clock_unsynced` / `clock_synced` are never logged
- **DESIGN.md**, System clock row: log the unsynced period with `clock_unsynced` / `clock_synced`.
- `storage_main`'s `clock_synced()` is sound (a 2026-10-01 floor plus `adjtimex`, which returned TIME_OK in WSL), but only `retention_skipped` is logged, once per unsynced spell.
- **Resolution (2026-10-27):**
  - **The events:** the flush thread now logs `clock_unsynced` at WARN on the first unsynced pass of a spell (including the very first pass), and `clock_synced unsynced_ms=N` at INFO on the first synced pass after it. N comes from the monotonic clock. A clock that is synced from the start logs neither. `retention_skipped` is unchanged.
  - **Tests:** FTK-09, FTK-10 and FTK-11 are new. FTK-09 and FTK-10 were seen red, then green. FTK-11 is the "stays quiet" guard, so it passed from the start.

### PF-14: Some log lines are missing their `key=value` fields
- `storage_stop` lacks the segment and last `seq` that DESIGN.md's new text says it carries.
- `storage_backlog` doesn't say which threshold (50/75/90%) was crossed.
- Only the newest segment's recovery is logged, so an older segment truncated during the walk back for the last `seq` goes unreported.
- **Resolution (2026-10-27):**
  - **`storage_stop`:** DESIGN.md never actually said what this line carries, so the first point's premise was wrong. It was still adopted (decided 2026-10-27): `storage_stop` now has `segment=… last_seq=…` like `storage_start`. The segment comes from the new `gt_storage_active_segment` (SRO-15).
  - **`storage_backlog`:** it now carries `percent=N pending=P`. The new `gt_storage_log_rx_events` (SLE-01 to SLE-04) does this, and the rx loop uses it.
  - **The walk back:** the open info now lists each older segment that recovery cut or renamed (up to 8 by name, any more counted), and `storage_main` logs each as `recovery_event` / `segment_corrupt` (SOP-14, SOP-15). The walk back can rename segments as well as cut them, which the finding didn't mention.
  - **Tests:** all new tests were seen red, then green (SLE-04 is a NULL-safety guard and passed from the start).
  - **WSL check:** with yesterday's segment ending in 10 torn bytes and today's header-only, storage logged `recovery_event segment=log-20261026.bin bytes_removed=10 records_removed=1` at WARN, and `storage_stop` showed `segment=log-20261027.bin last_seq=4`.

### PF-15: Doc errors
- **[Both docs]** The Hub range-check row says "light 0–65535 **lux**". Sensor-Pipeline.md says "Raw counts are stored, never lux", and its Step 7 changed this row to "raw count". Git history shows the fix was lost in merge #71 (`complete-pipe` → `main`), not by Lucas.
- The Storage "malformed message" row says `gt_msg_decode()` detects it; storage actually uses `gt_record_decode`.
- **Resolution (2026-10-26):**
  - **Range-check row:** the Hub row reads "light raw count 0–65535" again, the wording Sensor-Pipeline.md's Step 7 had put in. Sensor-Pipeline.md itself already said raw counts, so only DESIGN.md changed.
  - **Malformed-message row:** the Storage row now names `gt_record_decode()`.

## Contradicts Sensor-Pipeline.md only

### PF-16: Socket calls outside `src/common/ipc_sock.c`
- **Sensor-Pipeline.md** (*Design principle*): "`src/common/ipc_sock.c` is the only file that makes socket system calls"; everything else goes through `gt_sock_ops` so tests can use a fake.
- `listen_sock.c` calling `socket` / `bind` / `listen` is expected: the plan's own *Decisions* asked for that shared helper.
- `storage_server.c` calls `accept`, `recv` and `send` directly ([src/storage/storage_server.c:79](../src/storage/storage_server.c#L79), [96](../src/storage/storage_server.c#L96), [115](../src/storage/storage_server.c#L115)), so its loop is tested only over real sockets (SSV), not with a fake. Defensible for a server, but it should be recorded as a Decision.
- **Resolution (2026-10-27, docs only):**
  - **The rule:** the socket seam is for clients. Servers (`listen_sock.c`, `storage_server.c`, and later the hub's rx loop) call the socket API directly and are tested over real sockets (LBD, SSV, and later the hub loopback). A server-side seam with its own fake was rejected: an ops table and a second fake to test very little logic.
  - **Where it's written:** a new Sensor-Pipeline.md Decisions bullet; the *Design principle → IPC seam* bullet now says "client-side"; so does the header comment in `include/common/ipc_sock.h`.

### PF-17: Lily's Status section edited; "storage is done" overclaims
- **Sensor-Pipeline.md**: "Update the Status section only at the end of the day, when asked." The PR rewrites Lily's *Not done yet* bullet to say "**The storage process itself is done**".
- Lucas's own *Not done yet (Mechanism D)* still lists disk full, read-only filesystem, the heartbeat, and the fault and power-pull runs.
- The file's opening paragraph still scopes it to "the 24 B record the hub sends to storage", but it now ends with a second top-level section with its own Status, *Not done yet* and Log, so "update Status" no longer says which one.
- **Resolution (2026-10-27):**
  - **The overclaim:** the *Not done yet* bullet now says the storage process "is built and passes its WSL fault rounds". It names what is still open (disk full, read-only, heartbeat, on-Pi power pulls) and points to Mechanism D's own list.
  - **The opening paragraph:** it now says the file has a second part, *Mechanism D: storage*, and names both Status sections. The rule applies to either: update only at the end of the day, when asked.
  - **Not settled here:** who owns each section. DESIGN.md's Evaluation plan gives Lily the pipeline "→ storage (Mechanism D)", while this review calls Mechanism D Lucas's work. That's for the two of you to agree.

### PF-18: The log sink was chosen by one side
- **Sensor-Pipeline.md** (*Decisions → Log sink deferred*): where log lines go is to be decided together with the light process.
- `storage_main` writes to stderr ([src/storage/storage_main.c:68-75](../src/storage/storage_main.c#L68-L75)). A reasonable choice, but it now sets the precedent for every process.
- **Resolution (2026-10-27, docs only):**
  - **The rule:** stderr for every process, adopted as a joint decision. Children inherit the supervisor's stderr, so under systemd every line reaches the journal. A shared file sink (rotation becomes our problem) and the monitor process (waits on Mechanism E) were rejected.
  - **Where it's written:** Sensor-Pipeline.md's *Log sink* Decision (was *Log sink deferred*), plus its *Later* and *Not done yet* bullets for `light_sensor_main.c`; one sentence in DESIGN.md's log-format paragraph.
  - **No code change:** `storage_main` already does this.

### PF-19: The Code map is out of date
- The diagram still shows the storage process as not built (☐).
- The "storage rx thread" row says `gt_record_decode → gt_storage_append(gt_record)`; `gt_storage_append` now takes the raw 24 B and decodes them itself, and `gt_storage_open` has a new signature.
- **Resolution (2026-10-27):**
  - **The diagram:** the storage process is marked built (`storage_main.c`, with `gt_storage_serve` as the rx loop, and `storage.c` doing append with decode and the seq guard, flush, fsync and rollover). The hub's `gt_hub_accept` box now says it stamps µs only, with `seq` and CRC added at send (PF-01).
  - ***Who calls whom*:** new rows for `gt_storage_open` (wrapping `gt_storage_open_ops`), `gt_storage_append` (raw 24 B + `now_ms`, with its OK / CORRUPT / FULL results), the flush thread's rollover-then-flush, and the hub sender's `gt_next_seq` + encode.

## Smaller storage edge cases

### PF-20
- **`.corrupt` files:** retention never deletes them, a second `.corrupt` of the same name silently replaces the first (`renameat`), and once the directory holds 128 names (`GT_FILE_LIST_MAX`), `gt_storage_open` fails.
- **Rollover failure logs every second:** while a new segment can't be created, `segment_create_error` is logged on every 1 s tick.
- **The 1970 file:** a Pi that boots with no network time and an empty log writes `log-19700101.bin` until NTP syncs (acknowledged in Lucas's *Not done yet*).
- **Resolution (2026-10-27):**
  - **Unique `.corrupt` names:** a second `.corrupt` copy of the same segment no longer replaces the first. Recovery picks the first free name of `<name>.corrupt`, `<name>.2.corrupt` … `<name>.99.corrupt` (SRV-12). Every name still ends in `.corrupt`, so `log_verify` counts them.
  - **Retention and the 128-name limit:** `.corrupt` files are still never deleted (decided 2026-10-27: they are evidence). The limit is now documented in `storage.h` and DESIGN.md: more than 128 names stops storage at start with `storage_open_error`, and the fix is to clear old `.corrupt` files by hand.
  - **`segment_create_error`:** it is now logged once per failure spell, and the next successful rollover re-arms it (FTK-12).
  - **The 1970 file (decided 2026-10-27):** on an empty log with an unsynced clock, `storage_main` now waits up to 120 s for the clock before open names the first segment. It logs `clock_wait max_s=120`, then `clock_wait_done waited_s=N synced=0|1`. The hub's 1024-record queue covers the wait. "Empty log" comes from the new `gt_storage_log_empty` / `_ops`, which uses the same listing open uses (SOP-16, red then green).
  - **Still possible:** with no network for the whole 120 s, it still starts a 1970 file. That stays a documented limit in `storage.h` and DESIGN.md.
  - **Not tested yet:** the wait itself has not been seen running, because WSL's clock is always synced. It needs a check on the Pi with the network unplugged.
  - **Seen on the Pi (2026-12-04, SoakTargets.md O3):** booted with Wi-Fi off and an empty `/var/lib/plantpi`. Storage logged `clock_wait max_s=120`, then `clock_wait_done waited_s=120 synced=0` exactly 2 minutes later. All four children started during the wait, with no `hub_queue_full`. The first segment was `log-20261204.bin`, not 1970: `systemd-timesyncd` puts back the time it saved about once a minute, so the "still possible" 1970 file needs a Pi that never had network time.
  - **Doc follow-up (2026-10-27):** Sensor-Pipeline.md's *Not done yet (Mechanism D)* still listed "the 1970 file" as unfixed, saying a proper fix meant `storage_main` waiting for the clock. That wait now exists, so the bullet was reworded to the open item: the on-Pi check of the clock wait.

## Found after the review

### PF-21: Records from before a restart across midnight go into the next day's segment
Raised 2026-10-28 while building H10; not part of the original 2026-10-26 review.
- **DESIGN.md:** "one segment file per UTC day". That should hold by each record's timestamp, not by when storage happens to flush it.
- **What PF-06 covered:** storage that keeps running through midnight. `gt_storage_rollover` now flushes the old day's records into the old segment first.
- **What it didn't cover:** a storage (or Pi) restart that spans midnight. On start, `gt_storage_open` reuses the newest segment only if its date is today's or later, and otherwise starts today's file ([src/storage/storage_open.c:261-265](../src/storage/storage_open.c#L261-L265)). Records stamped before midnight then go into the new day's file. Those are:
  - records still waiting in the hub's 1024-record queue while storage was down;
  - records that arrive during the 120 s clock wait (PF-20).
- **The opposite case (plausible):** the Pi has no RTC, so after a reboot the clock may be behind until NTP syncs. Records stamped today then go into yesterday's file, because the open rule reuses the newest segment ("the clock may be behind"), until a rollover.
- **Candidate fixes (none chosen):**
  - Split each flush by each record's own day. This is the alternative PF-06 rejected as a larger change; it is exact for both cases.
  - At open, pick the segment for the first pending record's day instead of today's. Smaller, but it only covers the restart case.
- **Still to do:** confirm which case matters (restart across midnight, clock behind after boot, or both), then fix it test first (`SOP` / `SFL` / `SRO` style). DESIGN.md's "≤ 1 s" note under PF-06 should then name the restart case too.

### PF-22: Deleting the run directory defeats the one-listener lock
Seen on the Pi 2026-11-30, during the rung 3 run.
- **Both docs:** "one listener per socket, enforced by a lock" (Sensor-Pipeline.md *Decisions*) and "two storage processes can never touch one segment" (DESIGN.md, Mechanism D/E rows).
- **What happened:** three attempts each began with `rm -rf /tmp/plantpi ~/gt-run` while the previous attempt's processes were still alive. `pgrep` then showed three `storage_main`s running at once (plus an older hub and light process). Each new storage found no lock file, created a fresh one and took a lock on it, while the old storage still held its lock on the deleted file.
- **Why it happened:** the lock is an `fcntl` lock on `<socket>.lock`, which sits next to the socket in the run directory. A lock belongs to a file, not to a path name, so deleting the file and making a new one at the same path gives a second lock that doesn't clash with the first.
- **Why no harm was done this time:** the log directory was deleted too, so each old storage was writing into a deleted directory, and the verified log came from the newest storage alone. The two older storages exited 1 at SIGTERM, which fits being unable to write the clean-shutdown marker into a deleted directory.
- **The risky case:** only the run directory goes (`/run/plantpi` is a tmpfs), while the log directory (`/var/lib/plantpi`) stays. Then two storages would recover and append to the same segment. The hub has the same pattern (`hub.sock.lock`): a second hub would take over the socket path and orphan the first.
- **Candidate fixes (none chosen):**
  - Storage also takes a lock inside the log directory it writes (e.g. `<log dir>/.lock`), so the lock lives with the data it protects.
  - Or move `storage.sock.lock` into the log directory outright.
- **Still to do:** pick one, test first with the existing `fork()`-based LCK pattern.
- **Fixed (2026-12-04, Lily):** the first candidate. Storage keeps `storage.sock.lock` and also takes `gt_dir_lock` on `<log dir>/.lock`, right after creating the log directory and before the clock wait and recovery. It closes that lock after `gt_storage_close`.
  - A second storage is refused with `already running on <log dir>` even when the run directory was deleted under the first.
  - The segment listing keeps only `log-*.bin` names, so recovery, retention and `log_verify` ignore `.lock`.
  - Tests: LCK-06–08; LCK-07 replays the Pi case.
  - Seen in WSL: `rm -rf` of the run directory, then a second `storage_main` → exit 1 with that line. The first storage stopped `clean=1`.
  - **Not covered:** the hub's `hub.sock.lock` has the same weakness. The hub has no data directory, so a second hub would still take over the socket path. It's left open, because it doesn't arise under the supervisor.

### PF-23: Readings delayed before the hub get the hub's late receive time
Seen on the Pi 2026-11-30, during rung 4.
- **DESIGN.md:** the record's timestamp is the hub's µs receive time. The 2026-10-23 hop-2 decision chose this so a record waiting in the *hub's* queue keeps its real time.
- **What it misses:** readings that wait *before* the hub, in the light process's 64-slot ring (hub down) or in the kernel socket buffer (hub frozen), are stamped when the hub finally receives them.
- **Seen on the Pi:**
  - After the 267 s hub kill, the 64 buffered readings were committed in one batch the moment the hub came back, so they carry nearly the same timestamp.
  - After the 134 s `SIGSTOP`, the 134 readings sent while the hub was frozen were committed within 1 s of `SIGCONT`.
  - About 200 readings in that run have stored times up to about 2 min late.
- **Why it matters:** light exposure over the day is exactly what analysis will add up, and the blur lands on the periods when something went wrong. Normal operation is unaffected (receive time ≈ read time).
- **Candidate fix (not chosen):** the sensor already sends 0 in the 16 B message's `seq` field (offset 8), and the hub never uses it on hop 1. The sensor could send "ms since this reading was taken" there, and the hub would stamp `receive time − age`. That keeps the 16 B size. It needs a DESIGN.md and wire-format decision first.
- **Decided (2026-11-30): fix it** before the soak ([SoakTargets.md](SoakTargets.md) D4). Still to do: settle the wire format (the age field's meaning changes DESIGN.md's message table), then test first.
- **Fixed (2026-12-04, Lily):**
  - Offset 8 is now `read_ms`: when the reading was taken, as `CLOCK_MONOTONIC` in ms, low 32 bits. Message version 2, so a mixed old/new build is rejected instead of being given wrong times.
  - The hub stamps receive time − (its monotonic ms − `read_ms`), in 32-bit arithmetic so the 49.7-day wrap is harmless. This also covers the frozen-hub case, which "age at send time" would have missed.
  - An impossible age (≥ 2³¹ ms, or before 1970) keeps the receive time and logs `reading_time_invalid`.
  - Tests: HAC-14–18, HEV, HEL-15, LLP-13, SLS-05, IOV-06. DESIGN.md's message and record tables are updated.
  - **Still to do:** an on-Pi check that freezes the hub for 60 s; its readings should be stored 1 s apart.

### PF-24: A sensor offline spell leaves no GAP record in the log
Raised 2026-11-30 while reviewing the light-sensor reliability checklist.
- **DESIGN.md:** "whichever component refuses a reading records the gap … so no reading is ever lost silently", and the analysis rows judge "insufficient data" by "GAP records or offline periods".
- **What happens today:** a failed I2C read makes no message and uses no counter, so the hub sees no counter jump. The offline spell shows only as `i2c_read_error` / `sensor_offline` / `sensor_online` on the sensor's stderr and `sensor_timeout` / `sensor_resumed` on the hub's. The stored log has a stretch of time with no records and nothing saying why.
- **Why it matters:** analysis reads only the stored log, so it can see missing readings but not that the sensor was offline.
- **Decided (2026-11-30): the hub writes a GAP** for the spell ([SoakTargets.md](SoakTargets.md) D4).
- **Still to do (plan before code):**
  - Where the GAP's count comes from: the hub's estimate from elapsed time over the sensor's period, or the sensor reporting how many slots it skipped when it comes back.
  - How it sits with the `sensor_restart` decision (Sensor-Pipeline.md), which writes no GAP because the hub can't know the count.
  - Tests first in `HAC` / `HTO` style.
- **Fixed (2026-12-04, Lily):**
  - **The count comes from the sensor, not a hub estimate.** Each loop counts the slots it skipped (failed read, offline, sensor not open, `sample_overrun`) in a shared tracker (`missed_slots.c`). Just before the next good reading it sends one GAP message covering them, and the hub stores it like a ring-overflow GAP.
    - This is exact, catches single failed reads and short spells the hub's 3 s / 180 s timeouts miss, and keeps `*_stop counter=` = DATA + GAP readings.
    - The hub estimate would have done none of these.
  - **`sensor_restart` is unchanged:** skipped slots not yet reported die with the process, like its ring.
  - **Limit:** a spell is only logged once a reading succeeds, so a sensor still offline when the process stops leaves no GAP for that spell. The counter hasn't moved past those slots either.
    - **Light fixed (2026-12-04, Lily):** `gt_light_loop_finish` sends the pending GAP at a clean stop (LLP-18/19). The hub is still up then, because the supervisor stops children in reverse start order. A crash still loses them (rule 4). Soil: to go into Lucas's `gt_soil_loop_finish`.
  - **Client fix:** a GAP the full ring refuses now adds its whole count to the overflow GAP (IOV-07).
  - **Tests:** MSL-01–07, LLP-14/15 and SLH-05 are new. LLP-04/06, SLS-03/04, SLN-02 and SLH-03/04 were changed to the new counters, approved by Lily.
  - **Still to do:** an on-Pi check that unplugs the light sensor for about 30 s; expect one GAP of about 30.

### PF-25: Every test binary recompiled the whole library, so test runs took minutes
Found 2026-12-02 during the folder refactor, when building the 24 storage tests ran past a 10-minute limit.
- **What was slow:** building, not running. Each storage test ran in 0.01–0.05 s. The only real waits are SSV-08's deliberate 1.5 s sleep (it proves the 1 s `GT_STORAGE_POLL_MS` timeout path) and `test_storage_wait`'s short timeouts, about 2 s in all.
- **Why:** the Makefile rule `$(CC) $(CFLAGS) $(LIB_SRC) $< -o $@` compiled all 35 library `.c` files again for every test binary and program, about 3,000 compiles for a clean build of 78 tests and 10 programs. One test binary took 39.7 s to build on the WSL `/mnt/c` checkout, and test runs per commit averaged about 3 minutes.
- **Fix (2026-12-02, Makefile only, no test or source changes):**
  - Each library `.c` compiles once into `build/obj/<component>/*.o` (`build/asan/obj/` for sanitizer builds), and every test and program links those objects.
  - `-MMD -MP` records which headers each file includes, so a header edit recompiles only the files that use it.
  - `.SECONDARY: $(LIB_OBJ)` is needed too. Without it, GNU Make 4.3 treats the objects as throwaway in-between files and deletes all 35 after every build.
- **Result:**
  - **CI:** `make test` 22 s, `make asan` 37 s, `make memcheck` 51 s, all passing (was about 3 minutes per run).
  - **WSL `/mnt/c`, from clean:** 78 binaries, 563/563 cases in all three runs, 0 valgrind errors. Running the tests takes 8–9 s. A serial cold build still takes about 355 s, but `make -j4 all` builds everything in 28 s.
- **Still open: the `/mnt/c` checkout is slow.** WSL2 reaches Windows files through a file server (9P), so every file lookup is a round trip. OneDrive also syncs every new build file, and Defender scans them. GitHub's runner builds on a native Linux disk and has none of this.
  - Use `make -j4` on `/mnt/c` until something changes.
  - The full fix is to clone the repo into WSL's own disk (e.g. `~/projects/`). That also stops OneDrive syncing a live `.git`.

### PF-26: A counter jump the hub sees is only logged, never stored as a GAP
Found 2026-12-04 while reviewing SoakTargets.md's "Paths that still lose readings" (paths 2–4).
- **Sensor-Pipeline.md:** "a message lost in transit shows up as the jump in the counter (`sensor_seq_gap`)".
- **What happened:** `gt_hub_accept` logged the jump and queued the reading, but wrote no record for the counters that never arrived.
  - The log stores the hub's `seq`, not sensor counters, so `log_verify` still PASSed.
  - The loss showed only on the hub's stderr.
- **Fixed (2026-12-04, Lily):** every jump (counter > expected, on the same connection or a new one) now gives a GAP `{sensor, counter − expected}`. It is stamped like a sensor's own GAP and queued before the reading.
  - It is made even when the reading itself is `reading_invalid`.
  - Unchanged: a sensor's first message (no baseline), `sensor_restart` and duplicates.
  - Tests: HAC-19–22, HRD-07.
- **Path 3 fixed too (2026-12-04, step 2):** a new hub loads each sensor's counter from `<run>/hub.state`, so a jump after a hub restart is now seen and stored. Details are in Sensor-Pipeline.md, *Hub state across a hub restart*.
- **Still open:**
  - A sensor restart (path 4, step 3) still writes no GAP.
  - Records lost from a killed hub's queue (path 2, step 4) are still uncounted.

## What meets the plans

**DESIGN.md**
- **`storage_main.c` start-up order:** the one-listener lock, then recovery, then bind `storage.sock`, then the flush thread, then the rx loop. A second copy refuses to start.
- **Shutdown:** on SIGTERM, storage takes any records already in the socket, joins the flush thread, does the final flush, and writes the clean-shutdown marker only if that flush succeeded. The stop signals are blocked in the flush thread, SIGPIPE is ignored, and the exit status is honest. Seen working in the PF-04 run.
- **Recovery:** marker check, newest-segment header check and `.corrupt` rename, scan to the first bad record (magic, type, version, CRC, `seq`, partial tail), truncate + fsync, then the walk back for the last `seq`.
- **Durability:** fsync per batch; directory fsync when a segment is created; on a failed write or fsync the batch stays pending, storage is marked degraded, and the next cycle truncates to the last committed offset before rewriting.
- **Backlog and refusals:** `storage_backlog` at 50/75/90%; when full, refuse and count while still reading the socket; the next accepted record brings a GAP whose `seq` is the first refused reading.
- **Retention:** 30 days, deleting only outside the window and beyond the newest 30 segments; skipped while the clock is unsynced.
- **Locking:** the mutex is never held during file I/O.
- **Documentation brought in line:** the single pending buffer and memory budget, the commit sequence, recovery step 5, the retention rule, `storage.sock` as `SOCK_SEQPACKET`, and the `seq_resume` layout.
- **Verifier:** read-only, checks `seq` order across segment boundaries, its GAP rule matches what append writes, and it counts `.corrupt` files without failing on them (VFY, 10 tests).
- **Logging:** every line goes through `gt_log_format` with µs wall-clock timestamps.

**Sensor-Pipeline.md**
- **Lock helper:** the one-listener lock moved into a shared `src/` helper (`listen_sock.c`) with `fork()`-based tests (LCK), exactly as *Decisions* planned. `hub_listen` behaves as before.
- **Hop 2:** the 24 B record is checked with `gt_record_decode` and appended as the raw bytes received, per the 2026-10-23 decision. A storage GAP uses `sensor_id 0`, which the wire-format section allows.
- **Wrong-length frames:** storage receives into a 25 B buffer and closes the connection on a wrong length (`ipc_bad_message`), mirroring the hub's 17 B rule.
- **Same patterns:** events returned rather than logged, time passed in, a file seam with a fake for tests, `MSG_NOSIGNAL`, `SOCK_SEQPACKET`.
- **Test ID prefixes:** none of the 23 new prefixes collide with the existing ones.

## Recommended before merge

1. ~~**Decide PF-01 to PF-03 in DESIGN.md:** the hub stamps the timestamp on arrival and `seq` + CRC at send time; the socket seam gains a `recv` op and the sender a "waiting for `seq_resume`" state; a running hub keeps its own `seq` counter. Update Sensor-Pipeline.md's *Decisions* and `include/hub/hub.h` to match.~~ **Done in both documents (2026-10-26).** `include/hub/hub.h` waits for the hub steps.
2. ~~**Fix PF-04** (and PF-05), then run `storage_faults.sh sigterm 20` and `kill9 50` and record the results.~~ **Done (2026-10-26):** both ran with 0 failed checks; results are in PF-04/05 and the Mechanism D Status table.
3. ~~**Fix or document PF-06 and PF-07.**~~ **Done (2026-10-26):** both fixed test-first; see their Resolution lines.
4. ~~**Mark PF-09's rows as planned**~~ (done 2026-10-26) and settle PF-10's heartbeat owner thread. **Proposed (2026-10-27):** the rx thread, written into both documents and marked pending Lucas, who owned the heartbeat then. **Confirmed 2026-12-01 by Lily,** who now owns Mechanism E.
5. ~~**Clean up the docs:** PF-15 (restore "raw count"), PF-17 (Status ownership and file scope), PF-19 (Code map).~~ **Done** (PF-15 2026-10-26; PF-17 and PF-19 2026-10-27). Who owns each Status section is left to the team (PF-17).

## Still open
The remaining "Still to do" lines from the findings above, gathered in one place (as of 2026-12-04). Everything else is resolved.

| Finding | What's left | Needs |
|---|---|---|
| PF-05 | Evidence that a `kill9` recovery actually cut a torn tail (`records_removed > 0`): the script deletes its work directory after a passing run | **Tooling done (2026-12-04, C1):** `KEEP=1` keeps the logs on a pass and `kill9` prints how many recovery passes cut a torn tail. ☐ Rerun `KEEP=1 tools/storage_faults.sh kill9 50` |
| PF-09 | Disk-full and read-only handling: `ENOSPC`, the 64 KB `statvfs` reserve, `EROFS` (`storage_disk_full`, `storage_readonly`) | A "disk full" status out of the file seam first |
| PF-10 | Storage heartbeat from the rx thread (confirmed 2026-12-01) | Built with `sup.sock` (Mechanism E, E7) |
| PF-11 | The real-process check (`storage_main -n 1 -t 1` + `storage_feed SOCK 50 10` → about 50 `storage_commit records=1` lines), then the (N, T) experiment | WSL for the check; the Pi for the experiment |
| PF-12 | A recorded `storage_faults.sh sigterm` / `kill9` run with the `--sent` settle check | WSL. The C1 reruns (2026-12-04 tooling) cover it; `inject` uses the same settle check |
| PF-21 | Restart across midnight puts old records in the new day's segment | Decide the case, then fix test first |
| PF-22 | A second storage (or hub) can start if the run directory is deleted under the first | Choose where the lock lives, then fix test first (LCK pattern) |
| PF-23 | Fixed in code (2026-12-04): the on-Pi check that freezes the hub | The Pi, after rebuilding |
| PF-24 | Fixed in code (2026-12-04): the on-Pi check that unplugs the light sensor | The Pi, after rebuilding |
| PF-25 | Builds on the `/mnt/c` OneDrive checkout are still slow (serial cold build about 355 s, against 22 s on CI) | Team decision: clone into WSL's own disk; meanwhile `make -j4` |
