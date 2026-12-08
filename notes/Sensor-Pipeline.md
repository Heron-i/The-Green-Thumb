# Sensor Pipeline: plan and status

The official plan for Green Thumb's sensor-side pipeline, from the I2C seam up to the 16 B message a sensor process sends to the hub and the 24 B record the hub sends to storage. That covers the BH1750 light-sensor driver and the shared pieces it relies on: sensor health tracking, the log line formatter, the sensor→hub message and the hub→storage record codec, plus the IPC client that carries the 16 B message over `hub.sock`. A new session should be able to read this file, plus `CLAUDE.md` and `DESIGN.md`, and pick up where work stopped without re-explanation.

Since 2026-10-26 the file also holds a second top-level part, *Mechanism D: storage*, with its own Goal, Code map, Decisions, Status, *Not done yet* and Log. So there are two Status sections: **Status** (the sensor pipeline and IPC, Steps 0–24) and **Status (Mechanism D)** (storage). **Update either Status section only at the end of the day, when asked.**

## Context
- **Owner:** Lily (DESIGN.md → Ownership map: "Light sensor (driver and process)" and "IPC (data path)").
- **Goal of this phase:** prove the sensor is *electrically alive* and *trustworthy* before it is connected to the data pipeline. That means the bus opens, the chip ACKs, reads decode, failures are retried and bounded, and a sensor that keeps failing is marked offline instead of silently producing nothing. Then pin the wire message the light process will send.
- **Goal of the IPC phase (Steps 10–24):** a reading leaves the sensor process and reaches a hub stand-in (`hub_listen`) over `hub.sock`. It survives the hub being killed and restarted (buffered, then resent in order, or covered by a GAP), and the client never blocks the 1 Hz sampling.
- **Hardware:** BH1750 on `/dev/i2c-1` at address `0x23` (ADDR pin low or floating). Continuous high-res mode at 1 lx/count; each conversion takes at most 180 ms. Lux = raw / 1.2. **Raw counts are stored, never lux.**
- **Sampling rate:** 1 Hz (DESIGN.md). The 1 Hz schedule belongs to the sampler, not the driver.
- **Rule from DESIGN.md's failure-mode table (Sensor (I2C) row):** retry 3× at 10 ms, then skip the sample. After 10 consecutive failures, mark the sensor offline and retry every 5 s. Log `i2c_read_error`, `sensor_offline` and `sensor_online`.

## Design principle
- **Layered seam:** `src/common/i2c_bus.c` is the only file that makes I2C system calls. The driver talks to the bus only through `gt_i2c_ops` (`write` / `read` / `sleep_ms` / `close`). Tests swap in `tests/fake_i2c.h`, so every driver path, including injected NACKs and short reads, runs in WSL/CI with no hardware.
- **Logic stays separate from hardware** (CLAUDE.md): anything that can be pure logic (health tracking, message encoding) takes its inputs as arguments (`gt_status`, `now_ms`, bytes) and makes no system calls.
- **Each layer fails explicitly:** a failure returns a `gt_status` and leaves outputs untouched. No layer invents a value.
- **IPC seam (same idea as the I2C seam):** `src/common/ipc_sock.c` is the only file that makes **client-side** socket system calls (`socket`, `connect`, `send`, `close`). Servers make their own (see *Decisions*, PF-16). The IPC client (`src/common/ipc_client.c`) talks to the socket only through `gt_sock_ops` (`connect` / `send` / `disconnect` / `destroy`), with the current time passed in as `now_ms`. Tests swap in `tests/fake_sock.h`, so the backoff, ring and GAP logic all run in WSL/CI with no hub and no real waiting.

### Code map
How the modules work together to carry a reading from sensor → IPC → hub → storage. Legend: ✅ done · ☐ later. The IPC phase (Steps 10–24) is complete, and so is the hub (H1–H9, 2026-10-28: `hub_main` replaces the `hub_listen` stand-in, which stays as an on-Pi debugging tool). The light process is built too (H10, 2026-10-28: `light_sensor_main.c` around a testable `light_loop.c`), and so is Lucas's soil process (S0–S3: `soil_sensor_main.c` around `soil_loop.c`). The storage process is built (*Mechanism D: storage* at the end of this file has its own, more detailed code map).

```mermaid
flowchart LR
    subgraph SENSOR["light_sensor process · light_sensor_main.c ✅ (soil process: same shape, soil_loop.c ✅, Lucas)"]
        SMP["light_loop.c ✅<br/>gt_light_loop_tick: anchored 1 Hz<br/>overrun skip · reinit on probe"]
        DRV["light_sensor.c ✅<br/>gt_light_read"]
        BUS["i2c_bus.c ✅<br/>/dev/i2c-1"]
        HLT["sensor_health.c ✅<br/>gt_health_record"]
        LOG["gt_log.c ✅<br/>gt_log_format"]
        CLI["ipc_client.c ✅<br/>send · pump · ring · backoff<br/>overflow · GAP · stats"]
        ENC["ipc_msg.c ✅<br/>gt_msg_encode"]
        SCK["ipc_sock.c ✅<br/>socket · connect · send"]
    end
    subgraph HUB["hub process · hub_main.c ✅ · rx loop hub_server.c ✅"]
        FRM["ipc_msg.c ✅<br/>gt_ipc_frame_decode"]
        DEC["ipc_msg.c ✅<br/>gt_msg_decode"]
        ACC["hub.c ✅<br/>gt_hub_accept: validate · stamp µs<br/>(seq + CRC at send, PF-01)"]
        RENC["hub_sender.c ✅<br/>queue · seq_resume · gt_next_seq<br/>gt_record_encode + CRC at send"]
    end
    subgraph STO["storage process · storage_main.c ✅"]
        RDEC["storage_server.c ✅<br/>gt_storage_serve: rx loop"]
        APP["storage.c ✅<br/>append (gt_record_decode + seq guard)<br/>flush · fsync · rollover"]
    end

    SMP -->|"due? read"| DRV --> BUS
    DRV -->|"gt_status"| HLT -->|"event"| LOG
    SMP -->|"raw → gt_msg"| CLI --> ENC
    CLI -->|"16 B frame"| SCK
    CLI -->|"event flags"| LOG
    SCK ==>|"hub.sock (SEQPACKET)"| FRM --> DEC --> ACC --> RENC
    RENC ==>|"storage.sock · 24 B"| RDEC --> APP -->|"write + fsync"| DISK[("log-YYYYMMDD.bin")]
```

**Who calls whom (one row per arrow):**

| Caller | Callee | Passes | Returns |
|---|---|---|---|
| `light_sensor_main` | `gt_light_loop_tick` | `now_ms` + `now_us` (one clock read; `now_us` feeds the jitter window) | `gt_status` + the next due time to sleep until |
| light loop | `gt_sample_stats_add`, then `gt_sample_stats_take_line` once the 10 min window ends (and from `gt_light_loop_finish` at stop) | each read's lateness in µs | the `sample_stats` fields, logged through `gt_log_format` |
| light loop | `gt_light_read` (`gt_light_reinit` first on a good offline probe) | — | `gt_status` + raw count |
| light loop | `gt_health_record` | that status + `now_ms` | OFFLINE / ONLINE event |
| light loop | `gt_ipc_client_send` / `_pump` | `gt_msg{DATA, LIGHT, counter, seq=0, raw}` + `now_ms` | `gt_status` + event flags |
| `ipc_client.c` | `gt_msg_encode` | `gt_msg` | 16 B frame (into the ring) |
| `ipc_client.c` | `gt_sock_ops` (`ipc_sock.c`, or the fake in tests) | the frame | OK / FULL (`EAGAIN`) / IO (peer gone) |
| light loop | `gt_log_format` | the event name + `key=value` fields | the log line |
| hub `recv()` | `gt_ipc_frame_decode` | 17 B buffer + length | `gt_msg`, or CORRUPT / IO |
| hub rx loop (`gt_hub_serve`) | `gt_hub_accept` | `conn_id` + `gt_msg` + both clocks (`gt_hub_clock`) | `gt_hub_result`: `gt_record` with `seq` left 0 (PF-01) + event flags |
| hub rx loop | `gt_hub_sender_push`, then `gt_hub_sender_pump` every pass | the unstamped record; `now_ms` | OK / FULL + sender event flags |
| hub sender | `gt_next_seq`, then `gt_record_encode` | the queued record, stamped with `next_seq` just before `send()` | 24 B → `storage.sock` |
| `storage_main` | `gt_storage_open` (wraps `gt_storage_open_ops` with the Linux file layer) | log directory + `now_us` | `gt_storage` + open info (recovery, last `seq` and its time) |
| storage rx loop (`gt_storage_serve`) | `gt_storage_append` | the raw 24 B as received + `now_ms` (decoded and checked inside, stored unchanged) | OK / CORRUPT / FULL + event flags |
| storage flush thread (`gt_flusher_tick`) | `gt_storage_rollover`, then `gt_storage_flush` | `now_us`, `now_ms`, clock synced | write + fsync of the pending batch, event flags |

### The "electrically alive" ladder
Each rung can only be checked once the rung below it passes. `light_probe` prints rungs 1–4 as a PASS/FAIL checklist on the Pi.

| Rung | What it proves | Where it's checked | Detected by |
|---|---|---|---|
| 1 | The I2C bus device opens (I2C enabled, permissions OK) | `light_probe` check 1; LSO-02 | `open()` fails → ENOENT / EACCES hint |
| 2 | A BH1750 ACKs at 0x23 (wiring, ADDR pin, power) | `light_probe` check 2; LSO-03/04 | First write (POWER_ON) is NACKed |
| 3 | One measurement reads and decodes | `light_probe` check 3; LSR-01..03 | 2-byte read, high byte first |
| 4 | Sampling holds 1 Hz with p99 jitter < 10 ms | `light_probe` check 4 | `CLOCK_MONOTONIC` deviation from an absolute schedule |
| 5 | A sensor that keeps failing is marked offline, probed every 5 s, and announced when it comes back | **Steps 1–3 (health tracker + log line)** | 10 consecutive failed reads |

### Open: what each failure point has acquired, and what must be unwound
`gt_light_open_bus` takes ownership of the bus, so the caller never cleans up:

| Fails at | Acquired so far | Unwound | Returns |
|---|---|---|---|
| `bus.ops == NULL` | nothing | nothing | `NULL` |
| `malloc` of driver state | the bus | `bus.ops->close` | `NULL` |
| POWER_ON / RESET / CONT_HRES write | bus + state | close the bus once, `free(s)`, no settle wait | `NULL` |
| after CONT_HRES | — | waits 180 ms so the first read returns real data | handle |

### Read: budget
In the worst case a read makes 1 try + 3 retries with 3 × 10 ms gaps, so it waits 30 ms, far inside the 1 s period. On failure the function returns `GT_ERR_IO` with `raw_out` untouched, so the caller skips the sample (LSR-07). The same handle works again after an outage, with no reopen (LSR-09).

## Decisions
- **The health tracker is generic** (`sensor_health`), not light-only, so the soil process can reuse it. It is a small public struct with no malloc.
- **Health input:** any non-`GT_OK` result from `gt_light_read` counts as one failure. The driver's 3 retries are already inside a single failed read.
- **Health output:** `gt_health_record` returns a transition event (`NONE` / `OFFLINE` / `ONLINE`) and the caller logs it. The tracker does no I/O.
- **Time is passed in** as `now_ms`, matching `gt_light_loop_tick`, so tests need no clock.
- **Test ID prefixes:** `SHR` (sensor health record), `SHS` (sensor health should-read), `SHE` (sensor health event name), `LGF` (log format), `MSE` (message encode), `MSD` (message decode), `CRC` (CRC-32), `RCE` (record encode), `RCD` (record decode), `IFD` (IPC frame decode), `ICO` (IPC client open), `ICC` (IPC client close), `ICS` (IPC client send), `ICR` (IPC client reconnect), `IOV` (IPC client overflow), `IPL` (IPC loopback over a real socket).
- **Log ownership:** the light sensor's events (`i2c_read_error`, `sensor_offline`, `sensor_online`) are Lily's, as the light process's read-failure handling. The shared formatter (`gt_log_format`) has no owner in the Ownership map because every component uses it, so it counts as **Joint → Architecture integration**. Lily writes it first, as its first caller; give Lucas a heads-up so his components reuse it.
- **Log line:** `<timestamp_us> <LEVEL> <component> <event>[ key=value ...]`. The timestamp is µs since the Unix epoch, as a plain integer, the same unit as the on-disk record, so logs and records can be joined. The levels are `DEBUG` / `INFO` / `WARN` / `ERROR`. The light process logs `sensor_offline` as WARN and `sensor_online` as INFO.
- **Log sink: stderr** (decided 2026-10-27, PF-18). The formatter only fills a caller-provided buffer, and every process writes the finished `gt_log_format` line to stderr, as `storage_main` already does. Children inherit the supervisor's stderr, so under systemd every line lands in the journal. Each process still reads the wall clock for its own timestamps. A shared file sink was rejected (rotation becomes our problem), and so was sending lines to the monitor process (it waits on Mechanism E).
- **Hop 2 (hub→storage) carries the 24 B on-disk record** (decided 2026-10-23). The hub stamps `seq` and the µs timestamp, builds the record (CRC included), and storage checks it (amended 2026-10-26, PF-01: the timestamp is stamped on arrival, `seq` + CRC at send time; see *Hub contract (hop 2)*) with `gt_record_decode`, then appends it unchanged. There are two reasons. First, DESIGN.md already has the hub stamping the time and storage reading *records* from `storage.sock`. Second, a record that waits in the hub's 1024-record queue during a storage outage (up to about 17 min) keeps its real receive time. If storage stamped the time instead, the timestamp would be off by however long the record waited.
- **The hub's next `seq` after connecting to storage is max(own next, `seq_resume` + 1)** (decided 2026-10-26, PF-03). A freshly started hub has no counter, so it takes storage's reply + 1 (0 on an empty log). A running hub keeps its own counter, defined as 1 + the last `seq` whose `send()` succeeded, so records storage lost in a `kill -9` (unsynced, or still in the socket) leave a hole that storage turns into a GAP (`recovery_gap`). The alternative, always continuing from the reply, was rejected: it reuses the lost `seq`s, so the loss leaves no GAP and the hub's sent log holds duplicates, which breaks "no reading is lost silently" and the Evaluation plan's lost-readings formula. Only a loss where the hub restarts too (power cut) is shown by `unclean_shutdown` alone, which DESIGN.md's Power row already allows. Storage needed no change: its sequence guard already writes the GAP. This rule sets what PF-01 (when to stamp) and PF-02 (the sender's states) must support, and what `storage_faults.sh` checks (PF-04/05).
- **Hub contract for hop 2** (decided 2026-10-26, PF-01/PF-02): the hub stamps the time on arrival and `seq` + CRC at send; the socket seam gains `recv`; the sender waits for `seq_resume` (2 s deadline) before sending anything. See *Hub contract (hop 2)*.
- **Message magic is `0xA6`** (proposed), distinct from the on-disk record's `0xA7`, so a record can never be misread as a message.
- **Truncated messages are rejected at `recv()`,** which must return exactly `GT_MSG_SIZE`, not in decode. Decode keeps its fixed 16 B array.
- **Range checks stay in the hub:** decode doesn't check that light ≤ 65535. That is the hub's `reading_invalid` check.
- **Deferred:** `src/light/light_sensor_main.c` (open → sample → health → send) waited until the IPC client existed. The client was completed on 2026-10-24. **Done 2026-10-28 (H10):** its loop lives in `src/light/light_loop.c` (LLP), and the main only sleeps and prints log lines.
- **`hub.sock` is AF_UNIX `SOCK_SEQPACKET`** (decided 2026-10-24). The kernel keeps message boundaries, so each `send()` is one whole 16 B message and each `recv()` returns exactly one message. A short message shows up as a short `recv()`, which is where DESIGN.md rejects it, and there are no partial sends to track. `SOCK_STREAM` would need frame reassembly and resync code in the hub.
- **`hub_listen` stands in for the hub on the Pi** (decided 2026-10-24) until `gt_hub_accept` and the hub process exist. It's a small tool (`src/hub/hub_listen_main.c`, `make hub_listen`) that prints each decoded message and flags counter gaps. With it, the kill -9 / kill -STOP fault tests can run now. **Replaced 2026-10-28** by `hub_main` (H8); `hub_listen` stays as an on-Pi debugging tool.
- **The client never blocks the sampler:** every socket call is non-blocking, and `send` uses `MSG_NOSIGNAL`, so a dead hub returns `EPIPE` instead of raising SIGPIPE, which would kill the sensor process.
- **Time is passed in** (`now_ms` on `gt_ipc_client_send` / `_pump`), as with the health tracker, so the backoff tests need no clock and no sleeps.
- **Events are returned, not logged:** the client returns `GT_IPC_EV_DISCONNECT` / `_RECONNECT` / `_OVERFLOW` bit flags, and the caller logs `ipc_disconnect` / `ipc_reconnect` / `ipc_overflow`, the same pattern as `gt_health_record`.
- **`gt_ipc_client_open` doesn't connect.** A hub that isn't up yet is not an error (DESIGN.md, Mechanism E: processes tolerate unavailable peers at startup). The first attempt happens on the first send or pump.
- **GAP needs 2 free slots:** after an overflow, a new reading is accepted only when the ring can hold both the GAP and the reading. This keeps the order: old data, then the GAP, then new data. Otherwise the reading is refused and counted into the same gap.
- **Close drops the buffer:** `gt_ipc_client_close` sends nothing more. Readings still in the ring are lost, and that's documented, not silent.
- **Limitation (no app-level ack):** a message the kernel accepted but the hub never `recv()`d before dying is lost. The hub sees the jump in the counter as a `sensor_seq_gap` and, since PF-26, stores a GAP for it. A *new* hub has no earlier counter to compare with, so it can't see the jump (SoakTargets.md, path 3).
- **`gt_ipc_client_open_ops` is declared in `ipc_sock.h`, not `ipc.h`** (Step 11). `ipc_sock.h` includes `ipc.h`, so putting it in `ipc.h` would make the two headers include each other. `gt_light_open_bus` sits next to its seam in `light_sensor.h` for the same reason.
- **Ownership of the ctx:** once `ops` is non-NULL, the client owns the ctx and calls `destroy` exactly once, from `close` or straight away if the client can't be allocated. With NULL ops there's no `destroy` to call, so the caller keeps the ctx.
- **`send` drains, pushes, then drains again** (Step 18). Draining before the push sends older frames first, which can free the slot the new reading needs, so a reading isn't refused when the hub could already have taken the backlog.
- **Any send result other than OK or FULL counts as the hub gone** (Step 19): disconnect, report `GT_IPC_EV_DISCONNECT` and retry after the wait. Both failure paths (a failed connect and a lost hub) share `schedule_retry`, so the wait doubles the same way for each.
- **Order moved to fit the link** (decided 2026-10-24). Every test binary links every file in `src/`, so nothing in `src/` may call a function that doesn't exist yet. `gt_ipc_client_open` calls `gt_ipc_sock_linux`, so it moved from Step 16 to Step 22, and its tests ICO-03/04 moved from Step 15 to Step 21. ICC-03 needs `send` to leave a frame in the ring, so it moved from Step 17 to Step 18.
- **One listener per socket, enforced by a lock** (decided 2026-10-24). A process that listens on a socket (`hub_listen` now; the hub and storage later) first takes an `fcntl` write lock on `<socket>.lock` and holds it for its whole life. Only the lock holder may remove a leftover socket file and bind a new one; a second copy prints `already running` and exits without touching anything. The kernel drops the lock when the holder dies, `kill -9` included, so a crash never leaves a stale lock. This is safer than probing with `connect()`, which leaves a gap: two copies started together could both see the file as stale, and the second would take the first one's address. Closing *any* fd the process holds on the lock file releases the lock, so the file is opened in one place only. When the hub is written, this moves into a shared `src/` helper; testing it needs `fork()`, because a process never blocks on its own `fcntl` lock.
- **Hub range check for soil rejects only `0xFFFF`** (decided 2026-10-27). That is the seesaw's error code; every other raw count is stored, so an open-air or very wet reading is kept and flagged rather than dropped. It sits behind `GT_HUB_SOIL_RAW_MAX` (`0xFFFE`), which Lucas can tighten once the soil driver exists. Light stays 0–65535. The nominal 200–2000 range was rejected: readings just outside it would be lost.
- **A sensor restart is logged, not turned into a GAP** (decided 2026-10-27). When a sensor's new connection starts with a counter below the one expected (the process restarted and its counter went back to 0), the hub logs `sensor_restart last_seen_us=… first_us=…` and writes no GAP record. The hub can't know how many readings the dead process lost, so any count would be made up; the two timestamps show the hole. A GAP with count 0 and one with a count estimated from the elapsed time were both rejected.
- **The hub is built before `light_sensor_main.c`** (decided 2026-10-27). The hub steps are H1–H9 and the light process is H10 (*Hub steps*), so the last step runs sensor → hub → storage end to end.
- **The socket seam is for clients; servers call the socket API directly** (decided 2026-10-27, PF-16). Clients (`gt_ipc_client`, and later the hub's hop-2 sender) go through `gt_sock_ops`, because their backoff, ring and resume logic is worth testing against a fake with no real waiting. Servers (`listen_sock.c`, `storage_server.c`, and later the hub's rx loop) call `socket` / `bind` / `listen` / `accept` / `recv` / `send` themselves and are tested over real sockets in a `/tmp` directory (LBD, SSV, and later the hub loopback). A server loop is mostly "wait in `poll()`, then hand the bytes on", which a real socket tests well. A server-side seam with its own fake was rejected: it would add an ops table and a second fake to test very little logic.

## Wire format: sensor → hub message (16 B, little-endian, encoded byte by byte)
| Off | Size | Field | Value |
|---|---|---|---|
| 0 | 1 | magic | `GT_MSG_MAGIC` = `0xA6` |
| 1 | 1 | version | `GT_MSG_VERSION` = 1 |
| 2 | 1 | type | `GT_MSG_DATA` = 1, `GT_MSG_GAP` = 2 (same values as `gt_rec_type`) |
| 3 | 1 | sensor_id | 1 light, 2 soil (0 = all is not valid on hop 1) |
| 4 | 4 | counter | sensor-side counter (for a GAP: the first refused counter) |
| 8 | 4 | seq | 0 from the sensor; the hub stamps it |
| 12 | 4 | value | DATA: raw count; GAP: refused-reading count |

Magic and version are written by encode and checked by decode. They are not `gt_msg` fields; `type` becomes one.

## Wire format: hub → storage record (24 B)
Hop 2 sends the on-disk record exactly as DESIGN.md *In what format → Record* lays it out: magic `0xA7`, type, version, sensor_id, seq (u32 at 4), timestamp (u64 µs at 8), value (u32 at 16) and CRC-32 over bytes 0–19 (at 20). `gt_record` and the codec live in `include/common/log_record.h`. **Watch the header order:** the record goes magic, **type, version**, sensor_id, while the message goes magic, **version, type**, sensor_id. Don't copy the message encoder without swapping those two bytes. Unlike the message, a GAP record may use sensor_id 0 (all).

## Hub contract (hop 2): stamping, numbering and the sender
Decided 2026-10-26 to settle PF-01 and PF-02 (Pipeline-Findings.md) before any hub code exists. It builds on the PF-03 numbering rule in *Decisions*. **Built 2026-10-28** in hub steps H1–H7, test first (see *Hub steps*).

**Why it changes (PF-01):** a hub that has just started doesn't know its next `seq` until storage's `seq_resume` reply arrives. Storage may be down or still recovering, and Mechanism E says the hub must keep running anyway. So the hub can't finish a record (`seq` + CRC) when the sensor message arrives. It finishes it when it sends it.

### Who stamps what, and when
| Field | Set by | When | Why |
|---|---|---|---|
| `type`, `sensor_id`, `value` | `gt_hub_accept` | message arrives | copied from the checked message |
| `timestamp_us` | `gt_hub_accept` (`now_us` passed in) | message arrives | keeps the real receive time while the record waits in the queue (the 2026-10-23 reason still holds) |
| `seq` | the hop-2 sender | just before `send()` | only the sender knows the next `seq` (max rule) |
| CRC-32 | `gt_record_encode`, called by the sender | just before `send()` | the CRC covers `seq`, so it can't be computed earlier |

- **`gt_hub_accept`'s new contract:** validate, range-check and de-duplicate one `gt_msg`. On `GT_OK`, fill `*out` with type, sensor, value and `timestamp_us = now_us`, and leave `seq` at 0. The hub plan adds the event flags it returns (`reading_invalid`, `ipc_duplicate`, `sensor_seq_gap`). They're outside this contract.
- **The queue holds unstamped `gt_record`s:** 1024 slots of the in-memory struct (24 B with padding), so DESIGN.md's "1024 records × 24 B" budget still holds. A queued record has no `seq` and no CRC yet.
- **A `seq` is used only when `send()` returns `GT_OK`.** The sender stamps the queue head with `next_seq` and encodes it. On OK it drops the record and adds 1 to `next_seq`. On FULL or IO the record stays at the head, unchanged, and `next_seq` doesn't move, so a failed send never makes a hole in the numbering.

### The max rule, shared
- **`gt_next_seq`** (pure, in `include/storage/storage_proto.h` next to `gt_resume`, because it says what the reply means): `gt_status gt_next_seq(int has_own, uint32_t own_next, const gt_resume *resume, uint32_t *next_out)`. It sets `*next_out` to max(`own_next`, `resume->seq` + 1). With `has_own` 0 (a fresh sender) it uses `resume->seq` + 1, or 0 when `resume->has_last` is 0. `GT_ERR_INVAL` for NULL arguments; `GT_ERR_FULL` when the reply's `seq` is `UINT32_MAX` (no next `seq` exists); `*next_out` is untouched on failure. Built and tested 2026-10-26 (NSQ 8/8).
- **Both callers use it:** the hop-2 sender and `storage_feed` (PF-04/05; `storage_feed` done 2026-10-26). The fault rounds then test the same numbering code the hub runs. `storage_proto.c` is Mechanism D's file, so give Lucas a heads-up.

### The socket seam gains `recv` (PF-02)
`gt_sock_ops` adds one op. The sensor client never calls it, but `src/common/ipc_sock.c` and `tests/fake_sock.h` both implement it:
```c
/* Receive one whole message into buf (cap bytes). Non-blocking.
 * GT_OK with *len_out = the message length, or *len_out = 0 when nothing
 * is waiting (EAGAIN); GT_ERR_IO when the peer closed (recv returns 0) or
 * reset the connection. */
gt_status (*recv)(void *ctx, uint8_t *buf, size_t cap, size_t *len_out);
```
- **The sender reads into `GT_RESUME_SIZE + 1` bytes**, like the storage and hub receivers, so an oversized reply shows up as too long.
- **`tests/fake_sock.h` grows:** scripted `recv` replies (bytes, "nothing yet", or IO), and its `sent` frames sized to 24 B as well as 16 B (they are fixed at `GT_MSG_SIZE` today).
- `gt_ipc_sock_linux(path)` already takes any path and sends any length, so it serves `storage.sock` unchanged apart from `recv`.

### Sender state machine (`include/hub/hub_sender.h`, `src/hub/hub_sender.c`)
```
              connect() OK → resume_deadline = now + 2000 ms
 DISCONNECTED ─────────────────────────────────────────────▶ AWAITING_RESUME
   ▲  attempt only when now ≥ next_attempt                        │ recv nothing yet → stay (until the deadline)
   │  backoff 100 ms → 2 s, as the client                         │ valid 8 B reply → gt_next_seq → SENDING
   │◀── deadline passes, or a bad / wrong-size reply ─────────────┤
   │    (ipc_bad_message), or recv IO: disconnect, retry later    │
   │                                                              ▼
   └──── send IO (EPIPE / ECONNRESET): head record kept ───── SENDING: drain oldest first,
         unstamped, storage_unreachable once                    stamp seq + encode + send;
                                                                FULL → stop, stay connected
```
- **Nothing is sent before the reply.** In AWAITING_RESUME, records only queue. This is the state the plan's two-state client lacks.
- **No call ever blocks:** the reply is polled with `recv` from `pump`, and a reply that never comes ends at the 2 s deadline (the same 2 s `storage_feed` waits). After that the sender disconnects and retries with backoff.
- **Own counter:** `has_own` becomes 1 after the first successful send in this process and stays 1 across reconnects. That's what lets storage see a `kill -9` loss as a hole (PF-03).
- **Storage sends nothing after the reply.** Anything received in SENDING is `ipc_bad_message`: disconnect and reconnect.
- **Events are returned as flags** (`storage_unreachable`, `storage_reconnected`, `hub_queue_full`), and the hub logs them, as `gt_ipc_client` does.
- **Queue full (`hub_queue_full`):** refuse and count, as the client ring does. The GAP needs 2 free slots, and the order is old records, then the GAP, then new ones. The GAP is `{type GAP, sensor_id 0, timestamp_us = the first refused reading's receive time, value = refused count}`, and it gets its `seq` at send like any other record.
- **API shape:** `gt_hub_sender_open_ops(ops, ctx)` (doesn't connect; owns the ctx as the client does), `gt_hub_sender_push(sender, const gt_record *unstamped, now_ms)` → OK / FULL / INVAL, `gt_hub_sender_pump(sender, now_ms)` → event flags, `gt_hub_sender_close`, and a stats getter (queued, refused, `next_seq`, `has_own`).

### Test prefixes (reserved; none collide with the existing ones)
`NSQ` next seq (fresh, running, empty log, reply ahead of the counter, NULL), `HAC` hub accept (fields, `seq` left 0, timestamp), `HSO` sender open/close, `HSR` resume wait (deadline, bad reply, IO, nothing sent before the reply), `HSS` sending (stamp on OK only, FULL keeps the head, IO keeps the head, the counter survives a reconnect), `HSQ` queue full and GAP, `HSL` loopback against `gt_storage_serve` over a real socket (a storage restart in the middle leaves a GAP for a running sender and none after a SIGTERM). Added 2026-10-27 with *Hub steps*: `HTO` hub timeouts, `HEV` hub event names, `HRX` hub rx loop over real sockets, `LLP` light process loop. Added 2026-10-28: `LSI` light sensor reinit (`gt_light_reinit`, H10); `SSO` / `SSR` / `SSC` / `SSI` soil seesaw driver open / read / close / reinit; `SLC` / `SLS` / `SLH` / `SLI` soil loop create / sampling / health / IPC.

### Follow-ups this contract creates
- **DESIGN.md:** done 2026-10-26. The Hub → storage rows, the hub-queue budget and *At what rate* now say a record gets its `seq` + CRC when it is sent.
- **`include/hub/hub.h`:** done 2026-10-28 (H2): `gt_hub_accept` leaves `seq` at 0.

## Health state machine
```
          10th consecutive failure → EV_OFFLINE, next_probe = now + 5000
 ONLINE ───────────────────────────────────────────────────▶ OFFLINE
   ▲  success → reset count                                     │ should_read() true only when now ≥ next_probe
   │  failure → count++ (no event before 10)                    │ failed probe → EV_NONE, next_probe = now + 5000
   └────────────────────── success → EV_ONLINE, count = 0 ◀─────┘
```

## IPC client: connection and ring rules
```
                 connect() OK → wait = 100 ms
                 (EV_RECONNECT only if a disconnect or failed attempt came before)
 DISCONNECTED ──────────────────────────────────────────────────────▶ CONNECTED
   ▲  attempt only when now ≥ next_attempt                              │ drain ring oldest first:
   │  connect() fails → next_attempt = now + wait,                      │   send OK   → drop frame, keep going
   │                     wait = min(wait × 2, 2000 ms)                  │   send FULL → stop (EAGAIN), stay connected
   └──── send IO (EPIPE / ECONNRESET) → EV_DISCONNECT once, frame kept, ◀┘
                                        next_attempt = now + wait
```
- **Starting state:** the client starts DISCONNECTED with `next_attempt = 0`, so the first send or pump tries to connect straight away. A clean first connect fires no event.
- **Backoff:** the waits run 100 → 200 → 400 → 800 → 1600 → 2000 ms, then stay at 2000 ms, so attempts fall at 0, 100, 300, 700, 1500, 3100, 5100 ms… Any successful connect resets the wait to 100 ms.
- **Ring:** 64 slots × 16 B (≈1 KB, DESIGN.md resource budget). Each message is encoded when it enters the ring, so a bad message is rejected (`GT_ERR_INVAL`) before it takes a slot. Frames leave only when `send` returns OK.
- **What `send` returns to the caller:**
  - `GT_OK`: the message was sent or buffered.
  - `GT_ERR_FULL`: it was refused and counted.
  - `GT_ERR_INVAL`: bad arguments or a bad message.

  A disconnect is not an error to the caller: it is reported through the event flags.
- **Overflow:**
  - **Ring full:** the new reading is refused, `refused` goes up by one, and the client remembers the first refused counter. `EV_OVERFLOW` fires once per overflow run, not once per refusal.
  - **Gap pending:** the next reading is accepted only when **2 slots** are free. The client then enqueues the GAP `{type = GAP, sensor_id, counter = first refused, value = refused count}`, followed by the reading. With fewer than 2 free slots, the reading is refused into the same gap.
  - **Order on the wire:** the buffered old data, then the GAP, then the new data.
- **`pump`:** does the same connect-and-drain as `send` without a new message. The sensor loop calls it every tick, so the ring still drains while the sensor is offline and not producing readings.
- **Close:** sends nothing and calls `destroy` once. Buffered frames are dropped.

## Steps
**Workflow** (CLAUDE.md and the user's preferences):
- One step per turn. Stop after each step for review; the user commits.
- Each write the user approves is at most a file skeleton plus one method, and ideally just one method (one test case counts as one method). A step is carried out as a series of these writes.
- Tests come first (red), then the implementation (green).
- A step is **done** only when `make test`, `make asan` and `make memcheck` all pass from WSL, with the output shown.
- Never weaken, skip or delete a test to make the suite pass.

### Step 0: foundation (done)
- **I2C seam:** `include/common/i2c_bus.h`, `src/common/i2c_bus.c` (Linux `open` + `ioctl(I2C_SLAVE)`, with EINTR handling).
- **Driver:** `include/light/light_sensor.h`, `src/light/light_sensor.c` (open/read/close, and the retry policy).
- **Test infrastructure:** `tests/check.h` (`CHECK`, `CHECK_EQ`, `RUN_TESTS`) and `tests/fake_i2c.h` (scripted reads, `fail_writes` / `fail_reads` / `fail_write_at`).
- **Tests (18):** `test_light_open.c` LSO-01..06, `test_light_read.c` LSR-01..10, `test_light_close.c` LSC-01..02.
- **On-Pi tool:** `src/light/light_probe_main.c` (`make light_probe`), which runs rungs 1–4.

### Step 1: health tracker header and tests (red)
- **New `include/common/sensor_health.h`:** `GT_HEALTH_OFFLINE_AFTER 10`, `GT_HEALTH_RETRY_MS 5000`, `gt_health_state`, `gt_health_event`, a `gt_health` struct (`state`, `consecutive_fails`, `next_probe_ms`), and three functions:
  - `void gt_health_init(gt_health *h);`
  - `int gt_health_should_read(const gt_health *h, uint64_t now_ms);`: online → 1; offline → 1 only once `now_ms ≥ next_probe_ms`; NULL → 0.
  - `gt_health_event gt_health_record(gt_health *h, gt_status st, uint64_t now_ms);`: NULL → `EV_NONE`.
- **New `tests/common/test_health_record.c`:**
  - SHR-01 init: online, 0 failures
  - SHR-02 9 consecutive failures stay online, no event
  - SHR-03 the 10th consecutive failure returns OFFLINE, exactly once
  - SHR-04 a success resets the run (9 fail, 1 ok, 9 fail → still online)
  - SHR-05 a failure while offline returns NONE (no repeated offline event)
  - SHR-06 a success while offline returns ONLINE and resets the count
  - SHR-07 a NULL tracker returns NONE without crashing
- **New `tests/common/test_health_should_read.c`:**
  - SHS-01 online → always true
  - SHS-02 offline at t → false at t+4999, true at t+5000
  - SHS-03 a failed probe while offline reschedules to probe_time + 5000
  - SHS-04 back online → true immediately
  - SHS-05 NULL → false
- **Expected red state:** the two new binaries fail to link. LSO/LSR/LSC still build and pass.

### Step 2: health tracker implementation (green)
- **New `src/common/sensor_health.c`:** about 40 lines, no system calls. The header comment cites the DESIGN.md failure-mode row. The Makefile's `LIB_SRC` wildcard picks it up automatically.
- **Done when:** all three targets pass, SHR 7/7 and SHS 5/5.

### Step 3: event-to-log path (3a red, 3b green)
This completes rung 5 end to end: the driver detects the failure, the tracker turns it into a transition, and the formatter turns that into a visible line. It depends on nothing from the IPC steps, and they depend on nothing here.
- **3a, new `include/common/gt_log.h`:** `gt_log_level` (`DEBUG`/`INFO`/`WARN`/`ERROR`), `GT_LOG_LINE_MAX 256`, and `gt_status gt_log_format(char *line_out, size_t line_size, uint64_t timestamp_us, gt_log_level level, const char *component, const char *event, const char *fields);`.
  - The output is always NUL-terminated.
  - `fields` is a caller-built `"key=value ..."` string, or NULL/"" for none.
  - It returns `GT_ERR_INVAL` for a NULL `line_out`/`component`/`event`, an unknown level, or a space inside `component`/`event`, and `GT_ERR_FULL` when the line doesn't fit.
- **3a, add to `include/common/sensor_health.h`:** `const char *gt_health_event_name(gt_health_event event);`, which returns `"sensor_offline"` or `"sensor_online"`, and NULL for NONE or an unknown value.
- **3a, new `tests/common/test_log_format.c`:**
  - LGF-01 a full line (`1700000000000000 WARN light_sensor sensor_offline fails=10`)
  - LGF-02 NULL or "" fields → no trailing space
  - LGF-03 each level prints its name
  - LGF-04 timestamps 0 and `UINT64_MAX` print in full
  - LGF-05 a buffer that is too small → `GT_ERR_FULL`, still NUL-terminated
  - LGF-06 NULL arguments → `GT_ERR_INVAL`
  - LGF-07 a space inside `component`/`event` → `GT_ERR_INVAL`
  - LGF-08 an unknown level → `GT_ERR_INVAL`
- **3a, add to `include/common/sensor_health.h`:** `#define GT_HEALTH_I2C_READ_ERROR "i2c_read_error"`. The process logs this name on every failed read. It is not a tracker event, so `gt_health_record` and the SHR/SHS tests are unchanged.
- **3a, new `tests/common/test_health_event_name.c`:** SHE-01 OFFLINE → `"sensor_offline"` · SHE-02 ONLINE → `"sensor_online"` · SHE-03 NONE → NULL · SHE-04 an out-of-range value → NULL · SHE-05 `GT_HEALTH_I2C_READ_ERROR` is `"i2c_read_error"`.
- **3a, expected red state:** the two new binaries fail only on undefined references. Everything else stays green.
- **3b, new `src/common/gt_log.c`:** one `snprintf` plus a level → name table, with no system calls. A result `>= line_size` means the line didn't fit.
- **3b, edit `src/common/sensor_health.c`:** add `gt_health_event_name`.
- **Done when:** all three targets pass, LGF 8/8 and SHE 5/5.

### Step 4: message layout and tests (red)
- **Edit `include/common/ipc.h`:** add `GT_MSG_MAGIC`, `GT_MSG_VERSION`, `GT_MSG_DATA` and `GT_MSG_GAP`, add a `uint8_t type` field to `gt_msg`, and add the layout comment from the table above. The `gt_msg_encode/decode` signatures stay as they are.
- **New `tests/common/test_msg_encode.c`:**
  - MSE-01 `GT_MSG_SIZE == 16`
  - MSE-02 header bytes 0–3 (magic, version, type, sensor_id)
  - MSE-03 the u32 fields are little-endian at offsets 4/8/12 (distinctive values such as `0x04030201`)
  - MSE-04 a GAP message encodes
  - MSE-05 an unknown type is rejected and `out` is untouched
  - MSE-06 sensor_id 0 or 3 is rejected
  - MSE-07 NULL args → `GT_ERR_INVAL`
- **New `tests/common/test_msg_decode.c`:**
  - MSD-01 round trip for DATA and GAP at the 0 and `UINT32_MAX` edges
  - MSD-02 decode of hand-built bytes (does not depend on encode)
  - MSD-03 bad magic → `GT_ERR_CORRUPT`, `m` untouched
  - MSD-04 bad version → `GT_ERR_CORRUPT`
  - MSD-05 unknown type → `GT_ERR_CORRUPT`
  - MSD-06 bad sensor_id → `GT_ERR_CORRUPT`
  - MSD-07 NULL args → `GT_ERR_INVAL`
- **Expected red state:** the two new binaries fail to link. Everything else stays green.

### Step 5: message implementation (green)
- **New `src/common/ipc_msg.c`:** `gt_msg_encode` / `gt_msg_decode` with byte-wise little-endian put/get helpers. The socket client goes in a separate `src/common/ipc_client.c` later. The `gt_ipc_client_*` declarations stay unimplemented, which is safe because nothing calls them yet.
- **Done when:** all three targets pass, MSE 7/7 and MSD 7/7.

### Step 6: docs
- **DESIGN.md:** add the 16 B sensor→hub layout table, and one line recording that the hop-2 format is still undecided, and why. Next to the log format (above the *Failure-mode table*), add one line recording the timestamp unit (µs since epoch, integer) and the level names.
- **Notes-with-Claude.md:** add one 2–4 sentence blurb each for the health tracker, the log line and the message layout.
- **This file:** update Status.

### Step 7: hop-2 docs and headers
- **DESIGN.md:**
  - *Storage and data → At what rate* ("On the wire"): hop 2 carries the 24 B record; the hub stamps `seq` and the time; storage checks it.
  - *In what format*, under the sensor → hub message table: "Open:" becomes "Decided:", with the reason.
  - *Constraints → Resource budget*: hub queue `1024 records × 24 B | ≈24 KB`.
  - *Constraints → IPC overhead*: "16 B messages sensor → hub and 24 B records hub → storage".
  - *Evaluation plan → IPC latency*: "a 16 B message (sensor → hub) and a 24 B record (hub → storage)".
  - *Ownership map → IPC (data path)*: adds "the 24 B record on `storage.sock`".
  - Consistency fixes found along the way: the Hub range check reads "light raw count 0–65535" (not lux), the stray assignment-prompt line at the top is removed, and the duplicated AI-usage heading is merged.
- **`include/common/ipc.h:23`:** replace the "still undecided" comment with "Hub → storage sends the 24 B record (log_record.h)."
- **`include/hub/hub.h:11`:** `gt_hub_accept(..., gt_record *out)`, include `log_record.h`, and update the comment. Nothing calls it yet, so the build stays green.
- **`include/common/log_record.h`:** add a layout comment like the one in `ipc.h` (offsets 0–23, CRC over bytes 0–19, written byte by byte), plus short comments on each function.
- **Notes-with-Claude.md:** one 2–4 sentence blurb on why hop 2 sends the record.
- **Done when:** all three targets pass, with 57 tests unchanged.

### Step 8: record codec tests (red)
- **New `tests/common/test_crc32.c`:**
  - CRC-01 `"123456789"` → `0xCBF43926` (the standard CRC-32 check value)
  - CRC-02 a zero-length input → `0x00000000`
  - CRC-03 changing one bit changes the CRC
- **New `tests/common/test_record_encode.c`:**
  - RCE-01 `GT_REC_SIZE == 24`
  - RCE-02 header bytes 0–3 are magic, **type, version**, sensor_id
  - RCE-03 seq at 4, timestamp at 8 (u64), value at 16, all little-endian (distinctive values)
  - RCE-04 bytes 20–23 equal `gt_crc32(out, 20)`, little-endian
  - RCE-05 a GAP record with sensor_id 0 (all) encodes
  - RCE-06 an unknown type is rejected and `out` is untouched
  - RCE-07 DATA with sensor_id 0, or any sensor_id 3, is rejected
  - RCE-08 NULL args → `GT_ERR_INVAL`
- **New `tests/common/test_record_decode.c`:**
  - RCD-01 round trip for DATA and GAP at the 0 and max edges (timestamp `UINT64_MAX`)
  - RCD-02 decode of hand-built bytes, including a hand-computed CRC
  - RCD-03 bad magic (`0xA6`, a message) → `GT_ERR_CORRUPT`, `rec` untouched
  - RCD-04 bad version → `GT_ERR_CORRUPT`
  - RCD-05 unknown type → `GT_ERR_CORRUPT`
  - RCD-06 bad sensor_id → `GT_ERR_CORRUPT`
  - RCD-07 a CRC mismatch (one payload byte flipped) → `GT_ERR_CORRUPT`
  - RCD-08 NULL args → `GT_ERR_INVAL`
- **Expected red state:** the three new binaries fail only on undefined references. Everything else stays green.

### Step 9: record codec implementation (green)
- **New `src/common/log_record.c`:** a bitwise reflected CRC-32 (polynomial `0xEDB88320`, init and final XOR `0xFFFFFFFF`, no lookup table), plus encode and decode using byte-wise little-endian put/get helpers, as in `src/common/ipc_msg.c`. Decode checks the CRC before trusting any field. No system calls.
- **Done when:** all three targets pass, CRC 3/3, RCE 8/8 and RCD 8/8.

### Step 10: socket seam header
- **New `include/common/ipc_sock.h`:** `gt_sock_ops` with these four ops:
  - `connect(ctx)` → `GT_OK` / `GT_ERR_IO`
  - `send(ctx, buf, len)` → `GT_OK`, `GT_ERR_FULL` (`EAGAIN`: the kernel buffer is full but the peer is alive) or `GT_ERR_IO` (`EPIPE` / `ECONNRESET`: the peer is gone)
  - `disconnect(ctx)`: closes the fd and keeps the ctx
  - `destroy(ctx)`: frees the ctx

  It also declares `gt_status gt_ipc_sock_linux(const char *path, const gt_sock_ops **ops_out, void **ctx_out);`.
- **Done when:** the build is still green (nothing uses it yet).

### Step 11: `ipc.h` API
- **11a:** declare `gt_status gt_ipc_frame_decode(const uint8_t *buf, long len, gt_msg *out);`.
  - `len` ≤ 0 → `GT_ERR_IO` (the peer closed)
  - `len` ≠ 16 → `GT_ERR_CORRUPT`
  - otherwise it calls `gt_msg_decode`
  - The hub `recv()`s into a 17 B buffer, so an oversized packet is caught instead of being silently truncated.
- **11b:** the client API, with comments explaining `unsigned` bit flags:
  - `GT_IPC_RING_SLOTS` (64), `GT_IPC_BACKOFF_MIN_MS` (100) and `GT_IPC_BACKOFF_MAX_MS` (2000)
  - `GT_IPC_EV_DISCONNECT` / `_RECONNECT` / `_OVERFLOW`
  - a `gt_ipc_stats` struct (queued, sent, refused, reconnects)
  - `gt_ipc_client_send(client, message, now_ms, &events)`
  - `gt_ipc_client_pump(client, now_ms, &events)`
  - `gt_ipc_client_stats(client, &stats)`
  - `gt_ipc_client_open_ops(ops, ctx)`, which goes in `include/common/ipc_sock.h` (see *Decisions*)

  `gt_ipc_client_open(path)` and `_close` keep their names. The one-letter parameters `c` and `m` became `client` and `message` (CLAUDE.md naming rule).
- **Done when:** the build is still green (nothing calls these functions yet).

### Step 12: fake socket
- **New `tests/fake_sock.h`:** header-only, like `fake_i2c.h`.
  - Scripted `fail_connects`.
  - A per-call queue of send results.
  - A record of every frame sent.
  - Counters for connect, disconnect and destroy calls.
  - Counters for client bugs the fake can see: `connect_while_connected`, `send_while_disconnected` and `wrong_len_sends`. A correct client leaves all three at 0.
  - A `GT_ERR_IO` send result doesn't disconnect the fake by itself, so a client that forgets to call `disconnect()` shows up as `send_while_disconnected`.
  - `fake_sock_ops()` resets the fake and returns the ops table.
- **Done when:** the build is still green.

### Step 13: frame decode tests (red)
- **New `tests/common/test_ipc_frame.c`:**
  - IFD-01 exactly 16 B, valid → `GT_OK`, decoded
  - IFD-02 15 B → `GT_ERR_CORRUPT`, `out` untouched
  - IFD-03 17 B → `GT_ERR_CORRUPT`
  - IFD-04 len 0 or −1 → `GT_ERR_IO`
  - IFD-05 16 B with bad magic → `GT_ERR_CORRUPT`
  - IFD-06 NULL args → `GT_ERR_INVAL`
- **Expected red state:** the new binary fails only on an undefined reference.

### Step 14: frame decode implementation (green)
- **Edit `src/common/ipc_msg.c`:** add `gt_ipc_frame_decode`. No system calls.
- **Done when:** all three targets pass, IFD 6/6.

### Step 15: client open tests (red)
- **New `tests/common/test_ipc_open.c`:**
  - ICO-01 `open_ops` returns a handle and makes no connect, send or destroy call
  - ICO-02 NULL ops → NULL, and the ctx is never touched
- **Moved to Step 21:** ICO-03/04 open by path, which goes through `gt_ipc_sock_linux` (Step 22). They stay in this file.
- **Expected red state:** undefined references to `gt_ipc_client_open_ops` and `gt_ipc_client_close` only.

### Step 16: client skeleton (green)
- **New `src/common/ipc_client.c`:**
  - the file header
  - the client struct: a fixed `uint8_t ring[64][16]` circular queue (`head` + `count`), connection and backoff state (`connected`, `had_trouble`, `next_attempt_ms`, `backoff_ms`), the GAP being built, and `gt_ipc_stats`. No malloc beyond the struct, no VLA.
  - `gt_ipc_client_open_ops`, which uses `calloc` so everything starts at 0
  - `gt_ipc_client_close`
- **Moved to Step 22:** `gt_ipc_client_open`. It calls `gt_ipc_sock_linux`, and every test binary links all of `src/`, so writing it now would break every binary's link.
- **Done when:** all three targets pass, ICO 2/2.

### Step 17: client close tests
- **New `tests/common/test_ipc_close.c`:**
  - ICC-01 `destroy` is called exactly once
  - ICC-02 `close(NULL)` is safe
- **Moved to Step 18:** ICC-03, because only `send` can put a frame in the ring.
- **Expected state:** green straight away, since close already exists. This step checks it.

### Step 18: send, connected path (red → green)
- **New `tests/common/test_ipc_send.c`:**
  - ICS-01 the first send connects, then sends bytes equal to `gt_msg_encode`
  - ICS-02 several sends arrive in order
  - ICS-03 a bad type or sensor 0 → `GT_ERR_INVAL`, nothing queued or sent
  - ICS-04 NULL client or msg → `GT_ERR_INVAL`
  - ICS-05 `EAGAIN` keeps the frame, stays connected, no event
  - ICS-06 the next send flushes the held frame, then the new one
- **Add to `tests/common/test_ipc_close.c`:** ICC-03, closing with a frame buffered (left by one `EAGAIN`) sends nothing, Valgrind clean.
- **Edit `src/common/ipc_client.c`:**
  - the static `ring_push`
  - the static `drain`, connected path only
  - `gt_ipc_client_send`, which drains, pushes, then drains again

  Two temporary pieces stood in until Step 19: a single connect attempt with no backoff, and `(void)now_ms;` to keep `-Werror` quiet about the unused parameter.
- **Done when:** all three targets pass, ICS 6/6 and ICC 3/3.

### Step 19: reconnect and backoff (red → green)
- **New `tests/common/test_ipc_reconnect.c`:**
  - ICR-01 a failed connect → buffered, `GT_OK`, no event
  - ICR-02 attempts at 0/100/300/700/1500/3100 ms, never early
  - ICR-03 the wait caps at 2000 ms
  - ICR-04 a successful connect resets the wait to 100 ms
  - ICR-05 a gone peer → DISCONNECT once, frame kept, retry at +100 ms
  - ICR-06 reconnect → RECONNECT, ring drains oldest first
  - ICR-07 the first clean connect → no RECONNECT
  - ICR-08 `pump` reconnects and drains with no new message
- **Edit `src/common/ipc_client.c`:**
  - the static `schedule_retry`: the next attempt is now + the wait, the wait doubles up to 2000 ms, and the trouble is marked
  - the static `try_connect`: no attempt before the retry is due; on success the wait resets to 100 ms, and `RECONNECT` is reported only after trouble
  - `drain` uses `try_connect`; a send result of `GT_ERR_IO` disconnects, reports `DISCONNECT` and schedules a retry
  - `gt_ipc_client_send` collects events in a local and writes them out once (this removed the Step 18 temporaries)
  - `gt_ipc_client_pump`
- **Done when:** all three targets pass, ICR 8/8.

### Step 20: overflow and GAP (red → green)
- **New `tests/common/test_ipc_overflow.c`:**
  - IOV-01 64 readings buffered OK, the 65th → `GT_ERR_FULL` + OVERFLOW
  - IOV-02 OVERFLOW fires once per run, and `refused` counts every reading
  - IOV-03 the drain order is 64 data, then the GAP (first counter, count), then the new reading
  - IOV-04 with only 1 free slot, the new reading is refused into the same gap
  - IOV-05 a second overflow gives a second, separate GAP
- **Edit `src/common/ipc_client.c`:**
  - the static `enqueue_reading`: the overflow/refuse path. `send` calls it in place of `ring_push`.
  - the static `push_gap`, called from `enqueue_reading` once a pending gap has 2 free slots
  - `gt_ipc_client_stats`

  Each new static was wired in by the same write that added it, because `-Werror` makes an unused static a build error for every binary.
- **Done when:** all three targets pass, IOV 5/5.

### Step 21: loopback tests over a real socket (red)
- **New `tests/common/test_ipc_loopback.c`:** a real `SOCK_SEQPACKET` socket in a `mkdtemp` directory under `/tmp` (Windows-mounted drives in WSL2 don't reliably support socket files). `now_ms` is passed in, so the tests never sleep. Nothing blocks either: the listener is `SOCK_NONBLOCK` and every `recv` uses `MSG_DONTWAIT`, so a missing message is a FAIL line, not a hang. A small fixture comes in with IPL-01: the `loopback` struct plus `loopback_init`, `make_listener`, `recv_frame` and `loopback_cleanup`.
  - IPL-01 the listener receives 16 B, which frame-decodes to the same message
  - IPL-02 no listener (`ENOENT`) → buffered; once the listener appears → drained in order, with RECONNECT
  - IPL-03 the hub's connection and listener both close → DISCONNECT, no SIGPIPE crash (SIGPIPE is deliberately left at its default), frame kept; the retry finds no listener and stays quiet
  - IPL-04 light and soil clients share one listener, each stream in counter order
  - IPL-05 a raw 15 B packet arrives as 15 B and is rejected, `out` untouched; a 16 B packet sent after it arrives as exactly 16 (proves SEQPACKET keeps message boundaries)
- **Add to `tests/common/test_ipc_open.c`** (moved from Step 15):
  - ICO-03 `open(path)` with NULL, `""` or a 108 B path (the `sun_path` limit) → NULL
  - ICO-04 `open(path)` on a socket that doesn't exist still returns a handle, and its first `pump` is quiet (`GT_OK`, no event)
- **Expected red state:** undefined references to `gt_ipc_client_open` only. The tests never call `gt_ipc_sock_linux` directly; it arrives with `gt_ipc_client_open` in Step 22.

### Step 22: Linux socket implementation (green)
- **New `src/common/ipc_sock.c`:** the only file with socket system calls.
  - `sock_connect`: `socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC)` + `connect`
  - `sock_send`: `send(..., MSG_NOSIGNAL)`, mapping errno to a `gt_status`
  - `sock_disconnect` / `sock_destroy`
  - `gt_ipc_sock_linux`
- **Add to `src/common/ipc_client.c`** (moved from Step 16): `gt_ipc_client_open`, which is `gt_ipc_sock_linux` + `gt_ipc_client_open_ops`.
- **Done when:** all three targets pass, IPL 5/5 and ICO 4/4.

### Step 23: `hub_listen` on-Pi tool
- **New `src/hub/hub_listen_main.c`:** `bind_listener`, `serve_one`, then `main`, plus `take_instance_lock` (see *Decisions*: one listener per socket).
  - **`main`:** one `poll()` loop serves the listener and up to 8 sensor connections at once, so light and soil can feed it together (ladder rung 5).
  - **`serve_one`:** handles one message from a ready connection. It prints `light 42 1234` for DATA and `light GAP first=65 count=26` for a GAP. Counters are checked per sensor, and a GAP counts as covering its range, so only an uncovered hole prints `sensor_seq_gap`. A bad packet prints `ipc_bad_message` and closes that connection (DESIGN.md Hub row).
  - **`bind_listener`:** removes a socket file left behind by a `kill -9`, but only if it is a socket (`lstat` + `S_ISSOCK`) and only while holding the instance lock.
- **Edit `Makefile`:** a `hub_listen` target modelled on `light_probe`. The `*_main.c` naming keeps it out of the test link.
- **Done when:** all three targets pass, and `make hub_listen` builds.

### Step 24: docs
- **DESIGN.md:** one line in *Constraints → IPC overhead* naming `SOCK_SEQPACKET`.
- **This file:** update Status at the end of the day, when asked.

### Later (not scheduled)
- **Hardware check:** run `make light_probe` on the Pi and record the rung 1–4 results and jitter numbers under Status.
- ~~**Hub implementation:** `gt_hub_accept` validates a message, stamps the receive time, and builds the unstamped `gt_record` it queues.~~ **Done (2026-10-28, H2–H3, H8):** `src/hub/hub.c`, `src/hub/hub_server.c`, `src/hub/hub_main.c`. The on-Pi rungs of the IPC ladder (see *Verification*) still need running against it.
- ~~**Hop 2 sender (hub → `storage.sock`).**~~ **Done (2026-10-28, H1, H4–H7):** the seam's `recv` op and `src/hub/hub_sender.c`; see *Hub contract (hop 2)*.
- ~~**`src/light/light_sensor_main.c`.**~~ **Done (2026-10-28, H10):** around `src/light/light_loop.c`; logs to stderr (PF-18). The heartbeat to `sup.sock` still waits on Mechanism E.

### Hub steps (H1–H10)
Planned 2026-10-27. These build *Hub contract (hop 2)* plus the hub's receive side, its process main and the light process. The workflow is the same as above: tests first, one function or one test case per write.

**Two clocks:** records are stamped with the wall clock (µs) and timeouts and backoff use the monotonic clock (ms). Both are passed in one struct, so no hub function takes more than 5 parameters:
```c
typedef struct { uint64_t wall_us; uint64_t mono_ms; } gt_hub_clock;
```

**`gt_hub_accept(hub, conn_id, message, now, result)`** (pure logic, `src/hub/hub.c`):
- `conn_id` is a number the rx loop gives each accepted connection, counting up. It isn't the fd, because fds are reused after `close`.
- `result` holds the unstamped `gt_record`, `has_record`, the event flags, and the numbers the log lines need (`expected_counter`, `last_seen_us`).
- Value out of range → `GT_ERR_CORRUPT` + `reading_invalid`, and nothing is queued.
- Same connection, counter below the expected one → dropped (`ipc_duplicate`, no record).
- Counter above the expected one → queued, and `sensor_seq_gap` is logged. Since PF-26 (2026-12-04), a GAP record for the missing counters (`counter − expected`) is queued first, on the same or a new connection, stamped like a sensor's GAP.
- A new `conn_id` for a sensor → `NEW_CLIENT`, and the rx loop closes any older connection for it (`sensor_duplicate_client`). If the counter went back, it's also `sensor_restart` (log only, *Decisions*).
- A sensor's GAP message → a GAP record stamped with that sensor's last DATA receive time (the earliest the gap could have started, as in PF-07), or now if there is none. The next expected counter is `counter + value`.
- The first message from a stale sensor → `sensor_resumed`.

**`gt_hub_check_timeouts(hub, now_ms)`** returns a bitmask of the sensors that just went stale (3 s light, 180 s soil). The timers start when the hub is created, so a sensor that never connects is reported once.

**The rx loop `gt_hub_serve`** (a server, so it uses real sockets, PF-16):
- `poll()` waits on the listener, up to 8 sensor connections and `stop_fd`, with a 100 ms timeout.
- Each frame: `gt_ipc_frame_decode` → `gt_hub_accept` → `gt_hub_sender_push`.
- Every pass: check timeouts, then pump the sender.

**`hub_main HUB_SOCK STORAGE_SOCK`:**
- The lock and bind on `hub.sock`, and log lines to stderr.
- On SIGTERM it drains the queue for up to 1 s, then logs `hub_stop sent=N first_seq=A last_seq=B dropped=Q`, which is the range `log_verify --sent A..B` takes (PF-12).

| Step | What | Tests |
|---|---|---|
| H1 | Socket seam gains `recv` (`ipc_sock.h`, `ipc_sock.c`, `fake_sock.h`: scripted replies, sent frames up to 24 B, `expected_len` with 0 meaning 16) | build green, existing tests unchanged, scratchpad smoke test |
| H2 | `hub.h` rewrite, `src/hub/hub.c`: create, destroy, `gt_hub_accept` | `HAC` |
| H3 | Timeouts and event names | `HTO`, `HEV` |
| H4 | `hub_sender.h`, open/close, waiting for `seq_resume` | `HSO`, `HSR` |
| H5 | Sending: stamp on OK only, counter kept across reconnects | `HSS` |
| H6 | Queue full and the GAP | `HSQ` |
| H7 | Sender loopback against the real `gt_storage_serve`; `gt_hub_sender_open(path)` | `HSL` |
| H8 | `gt_hub_serve`, then `src/hub/hub_main.c` and its Makefile target | `HRX` |
| H9 | WSL end to end with `kill -9` of the hub and storage; `log_verify --sent A..B` from `hub_stop`; docs | — |
| H10 | `src/light/light_sensor_main.c`, with its loop in a testable `src/light/light_loop.c` | `LLP` |

**Changes from the plan while building H1–H9:**
- **Event names:** `gt_hub_event_describe` (name + level) replaced the planned `gt_hub_event_name`, to mirror `gt_storage_event_describe`; `GT_HUB_EV_TIMEOUT` names the `sensor_timeout` line. The sender's flags have `gt_hub_sender_event_describe` (HEV-04).
- **Sender API:** `push` only queues and `pump` does every socket call, so `push` takes no `now_ms`. The stats type is `gt_hub_send_stats`, because C can't give a type and a function (`gt_hub_sender_stats`) the same name.
- **`storage_unreachable` is logged at start-up too** if storage isn't up yet (the sensor client stays quiet on its first failed connect; a hub that can't reach storage at boot is worth one line).
- **A refused sensor GAP counts its readings** in the hub's GAP (HSQ-05), so the GAP's value stays a reading count.
- **An idle sender polls `recv`** in SENDING, so a storage `kill -9` is reported when it happens, not at the next reading (HSS-07).
- **`resume_seq` in the stats** (found in H9): the `seq_resume` line logs where the connection resumed, not where the same pump got to.
- **New log events:** `sensor_connected`, `sensor_disconnected`, `sensor_refused reason=too_many` (a ninth connection), `hub_start`, `hub_stop`.
- **Tests:** `fake_sock` keeps 1100 sent frames (was 256) so a full queue can be checked. HRX doesn't wait out a real 3 s timeout (HTO covers the logic).
- **H9 result (WSL, 2026-10-28):** storage `-n 16`, light at 10 Hz and soil at 1 Hz for 25 s, storage `kill -9` at 4 s (down 5 s), hub `kill -9` at 14 s (down 1 s). 275 readings made: 261 stored and 14 covered by storage's `recovery_gap` (the batch the kill lost); the hub kill lost none (the sensor rings resent). `log_verify` passed, and `--sent 156..274` from `hub_stop` gave `lost=0`. With the default `-n 64`, the same kill landed before the first commit, so the log was empty on restart and the loss (46 readings) shows only as `unclean_shutdown`: the documented empty-log case.
- **H10 (2026-10-28):** the loop went into `src/light/light_loop.c` (`gt_light_loop_init` / `gt_light_loop_tick`, LLP 12 cases), so `light_sensor_main.c` only sleeps until the due time each tick returns and prints log lines. Added along the way:
  - `gt_light_reinit` (LSI, 3 cases): a good probe while offline re-runs the chip's init and reads again, because a replugged BH1750 has lost its mode and its first value is stale.
  - `0xFFFF` is still sent (real data) and also logs `light_saturated`.
  - A tick that finds `now` past the due time skips the missed slots and logs `sample_overrun skipped=N` instead of reading in a burst.
  - The counter goes up once per reading handed to the client, sent or refused, so a client GAP covers the refused counters; a failed read uses no counter.
  - Makefile target `light_sensor`.

## Files
- **Done (Step 0):** `include/common/i2c_bus.h`, `src/common/i2c_bus.c`, `include/light/light_sensor.h`, `src/light/light_sensor.c`, `src/light/light_probe_main.c`, `tests/check.h`, `tests/fake_i2c.h`, `tests/light/test_light_{open,read,close}.c`
- **New (Steps 1–5):** `include/common/sensor_health.h`, `src/common/sensor_health.c`, `include/common/gt_log.h`, `src/common/gt_log.c`, `src/common/ipc_msg.c`, `tests/common/test_health_record.c`, `tests/common/test_health_should_read.c`, `tests/common/test_health_event_name.c`, `tests/common/test_log_format.c`, `tests/common/test_msg_encode.c`, `tests/common/test_msg_decode.c`
- **Modified:** `include/common/sensor_health.h` and `src/common/sensor_health.c` (Step 3), `include/common/ipc.h` (Step 4), `DESIGN.md` and `Notes-with-Claude.md` (Step 6)
- **Steps 7–9:** modified `DESIGN.md`, `include/common/ipc.h`, `include/hub/hub.h`, `include/common/log_record.h` and `Notes-with-Claude.md` (Step 7); new `tests/common/test_crc32.c`, `tests/common/test_record_encode.c` and `tests/common/test_record_decode.c` (Step 8); new `src/common/log_record.c` (Step 9)
- **Steps 10–24:**
  - **New headers:** `include/common/ipc_sock.h` (Step 10), `tests/fake_sock.h` (Step 12).
  - **New tests:** `tests/common/test_ipc_{frame,open,close,send,reconnect,overflow,loopback}.c` (Steps 13–21).
  - **New sources:** `src/common/ipc_client.c` (Steps 16–20, plus `gt_ipc_client_open` in Step 22), `src/common/ipc_sock.c` (Step 22), `src/hub/hub_listen_main.c` (Step 23).
  - **Modified:** `include/common/ipc.h` (Step 11), `include/common/ipc_sock.h` (Step 11, `gt_ipc_client_open_ops`), `src/common/ipc_msg.c` (Step 14), `tests/common/test_ipc_close.c` (Step 18, ICC-03), `tests/common/test_ipc_open.c` (Step 21, ICO-03/04), `Makefile` (Step 23, the `hub_listen` target only), `DESIGN.md` (Step 24).
  - **All done (2026-10-24):** every file above. The `hub_listen` instance lock also added a Decision to this file (Step 23).
- **Hub steps H1–H10 (2026-10-28):**
  - **New sources:** `include/hub/hub.h` (rewritten), `src/hub/hub.c`, `include/hub/hub_sender.h`, `src/hub/hub_sender.c`, `include/hub/hub_server.h`, `src/hub/hub_server.c`, `src/hub/hub_main.c`, `include/light/light_loop.h`, `src/light/light_loop.c`, `src/light/light_sensor_main.c`.
  - **New tests:** `tests/hub/test_hub_{accept,timeout,event,serve}.c`, `tests/hub/test_hub_sender_{open,resume,send,queue,loopback}.c`, `tests/light/test_light_loop.c`, `tests/light/test_light_reinit.c`.
  - **Modified:** `include/common/ipc_sock.h`, `src/common/ipc_sock.c` and `tests/fake_sock.h` (H1, `recv`); `src/light/light_sensor.c` and `include/light/light_sensor.h` (`gt_light_reinit`); `Makefile` (`hub_main`, `light_sensor` targets).
- **Soil steps S0–S3 (Lucas, 2026-10-28):** `src/soil/soil_sensor.c`, `src/soil/soil_loop.c`, `src/soil/soil_sensor_main.c`, `src/soil/soil_probe_main.c`, `tests/soil/test_soil_*.c`, `tests/soil_loop_harness.h`.
- **Untouched (through Step 24):** the driver and the I2C seam. Through Step 9, the `Makefile` was untouched too, since its wildcards cover new files.

## Verification
```
wsl -e bash -lc 'cd /mnt/c/Users/lheer/OneDrive/Desktop/cs370/CS370_TermProject/The-Green-Thumb && make test && make asan && make memcheck'
```
- **After Steps 1, 3a, 4 and 8 (red):** only the new binaries fail, and only because they don't link.
- **After Step 7 (docs and headers):** the 57 existing tests still pass, unchanged.
- **After Steps 2, 3b, 5 and 9 (green):** every binary prints `N/N tests passed`, `-Wall -Wextra -Werror` stays clean, and Valgrind reports 0 errors and 0 bytes in use.
- If anything else fails, stop and report. Fix `src/`, never the tests.
- **After Steps 13, 15 and 21 (red), and the test half of Steps 18–20:** only the new binary (or binaries) fails, and only on undefined references. The existing binaries are built and run separately to confirm they stay green. Steps 18–20 go green once their methods land.
- **After Steps 10–12, 14, 16, 17 and 22 (green), and Steps 18–20 once complete:** every binary prints `N/N tests passed`, `-Wall -Wextra -Werror` stays clean, and Valgrind reports 0 errors and 0 bytes in use.
- **A header that nothing includes yet** (Step 10): compile it on its own with `-fsyntax-only` and the project flags, because `make test` won't compile it.
- **Before any test uses `tests/fake_sock.h`** (Step 12): a throwaway smoke program in the scratchpad exercised every op and counter.

### Light (+ Soil) → IPC → Hub ladder
Like the "electrically alive" ladder: each rung can only be checked once the rung below it passes.

| Rung | What it proves | Where it's checked | Pass when |
|---|---|---|---|
| 1 | The client's logic: backoff timing, ordering, GAP accounting, events fire once | IFD/ICO/ICC/ICS/ICR/IOV against `fake_sock.h` (WSL/CI) | all pass under `make test` / `asan` / `memcheck` |
| 2 | Real kernel behaviour: `ENOENT` / `ECONNREFUSED` before the hub is up, `EPIPE` without SIGPIPE, SEQPACKET message boundaries, two sensors on one socket | IPL (WSL/CI) | IPL 5/5 |
| 3 | A live light reading reaches a hub | Pi: `hub_listen /run/plantpi/hub.sock` + the light process (`build/light_sensor`, `make light_sensor`; built 2026-10-28), for 10 min | messages = elapsed seconds ±1, no counter gaps, and covering the sensor drops the raw count |
| 4 | The client survives hub failures | Pi: `kill -9 hub_listen` for 10 s, then for 90 s; `kill -STOP` for 60 s | 10 s: one `ipc_disconnect` + `ipc_reconnect`, about 10 buffered readings arrive in order, no gap. 90 s: `ipc_overflow`, then a GAP with `value` ≈ 26 (90 − 64), and the data counters + `gap.value` cover every counter. STOP: sends get `EAGAIN` while sampling holds 1 Hz with p99 jitter < 10 ms (the client never blocks) |
| 5 | The soil sensor joins | Pi: Lucas's soil process uses the same client (`sensor_id = SOIL`), and both processes feed one `hub_listen` | both streams arrive interleaved, each with its own contiguous counters |
| 6 | The real hub | Pi: the hub process (`build/hub_main`, built 2026-10-28) replaces `hub_listen` | rungs 3–5 pass again, and `storage.sock` receives valid 24 B records |

## Status
_Update at the end of the day, when asked: tick the step table, and add one Log entry with the date, what landed, test counts, and anything surprising._

| Step | What | State |
|---|---|---|
| 0 | Seam, driver, 18 tests, light_probe | ✅ Done (branch `adapt_test_structure`, through `a74ca65`) |
| 1 | Health header + SHR/SHS tests (red) | ✅ Done, red confirmed (2026-10-23) |
| 2 | `src/common/sensor_health.c` (green) | ✅ Done (2026-10-23): SHR 7/7, SHS 5/5 |
| 3 | Log formatter + event names (3a red, 3b green) | ✅ Done (2026-10-23): LGF 8/8, SHE 5/5 |
| 4 | `ipc.h` layout + MSE/MSD tests (red) | ✅ Done, red confirmed (2026-10-23) |
| 5 | `src/common/ipc_msg.c` (green) | ✅ Done (2026-10-23): MSE 7/7, MSD 7/7 |
| 6 | DESIGN.md, notes, this file | ✅ Done (2026-10-23) |
| 7 | Hop-2 docs and headers (`ipc.h`, `hub.h`, `log_record.h`) | ✅ Done (2026-10-23): 57 tests unchanged |
| 8 | CRC/RCE/RCD tests (red) | ✅ Done, red confirmed (2026-10-23): failed only on undefined references |
| 9 | `src/common/log_record.c` (green) | ✅ Done (2026-10-23): CRC 3/3, RCE 8/8, RCD 8/8; 76 tests across 12 binaries, 0 Valgrind errors |
| 10 | `include/common/ipc_sock.h` (socket seam) | ✅ Done (2026-10-24): checked on its own with `-fsyntax-only` |
| 11 | `ipc.h` client API + `gt_ipc_frame_decode` | ✅ Done (2026-10-24): 76 tests unchanged |
| 12 | `tests/fake_sock.h` | ✅ Done (2026-10-24): scratchpad smoke test passed |
| 13 | IFD tests (red) | ✅ Done, red confirmed (2026-10-24) |
| 14 | `gt_ipc_frame_decode` (green) | ✅ Done (2026-10-24): IFD 6/6 |
| 15 | ICO-01/02 (red) | ✅ Done, red confirmed (2026-10-24); ICO-03/04 moved to Step 21 |
| 16 | `src/common/ipc_client.c` skeleton: `open_ops`, `close` (green) | ✅ Done (2026-10-24): ICO 2/2; `gt_ipc_client_open` moved to Step 22 |
| 17 | ICC-01/02 | ✅ Done (2026-10-24): ICC 2/2; ICC-03 moved to Step 18 |
| 18 | Send, connected path + ICC-03 | ✅ Done (2026-10-24): ICS 6/6, ICC 3/3 |
| 19 | Reconnect and backoff, `pump` | ✅ Done (2026-10-24): ICR 8/8; 101 tests across 17 binaries, 0 Valgrind errors |
| 20 | Overflow, GAP, `stats` | ✅ Done (2026-10-24): IOV 5/5 |
| 21 | IPL loopback tests + ICO-03/04 (red) | ✅ Done, red confirmed (2026-10-24): failed only on undefined `gt_ipc_client_open` |
| 22 | `src/common/ipc_sock.c` + `gt_ipc_client_open` (green) | ✅ Done (2026-10-24): IPL 5/5, ICO 4/4; 113 tests across 19 binaries, 0 Valgrind errors |
| 23 | `hub_listen` on-Pi tool + instance lock | ✅ Done (2026-10-24): `make hub_listen` builds; smoke-tested in WSL against the real client |
| 24 | Docs (DESIGN.md, this file) | ✅ Done (2026-10-24) |
| — | IPC ladder rungs 1–2 (WSL/CI) | ✅ Pass (2026-10-24): rung 1 IFD/ICO/ICC/ICS/ICR/IOV, rung 2 IPL 5/5 |
| H1 | Socket seam gains `recv` | ✅ Done (2026-10-28): existing tests unchanged, scratchpad smoke test |
| H2 | `src/hub/hub.c`: create, destroy, `gt_hub_accept` | ✅ Done (2026-10-28): HAC 13 |
| H3 | Hub timeouts and event names | ✅ Done (2026-10-28): HTO 6, HEV 4 |
| H4 | `hub_sender` open/close, waiting for `seq_resume` | ✅ Done (2026-10-28): HSO 3, HSR 8 |
| H5 | Sending: stamp on OK only, counter kept across reconnects | ✅ Done (2026-10-28): HSS 7 |
| H6 | Queue full and the GAP | ✅ Done (2026-10-28): HSQ 6 |
| H7 | Sender loopback against real `gt_storage_serve` | ✅ Done (2026-10-28): HSL 4 |
| H8 | `gt_hub_serve`, `src/hub/hub_main.c`, `make hub_main` | ✅ Done (2026-10-28): HRX 6 |
| H9 | WSL end to end with `kill -9` of hub and storage | ✅ Done (2026-10-28): 261 stored + 14 GAP-covered of 275; `log_verify --sent 156..274` `lost=0` (see *Changes from the plan*) |
| H10 | `src/light/light_loop.c` + `src/light/light_sensor_main.c`, `gt_light_reinit` | ✅ Done (2026-10-28): LLP 12, LSI 3; `make light_sensor` builds |
| — | On-Pi `light_probe` run | ✅ Pass (2026-11-30): checks 1–4 PASS; 300/300 reads, interval mean 1000.000 ms (997.6–1002.4), jitter p50 72 µs, **p99 110 µs** (limit 10 ms), one 2.5 ms outlier; raw count followed a hand cover (≈250 → 19) |
| — | IPC ladder rung 3 on the Pi (light → `hub_main` → `storage_main`, 10 min) | ✅ Pass (2026-11-30): `light_stop counter=599 sent=599`, `hub_stop sent=599`, `storage_stop clean=1 committed=599`; `log_verify --sent 0..598` PASS, `lost=0`; 598.25 s of run = exactly 599 readings; no `i2c_read_error`, `sensor_seq_gap` or `sample_overrun` |
| — | IPC ladder rung 4 on the Pi (hub `kill -9` / `kill -STOP`) | ✅ Pass (2026-11-30): **49.5 s kill** → disconnect + reconnect, no overflow, `counter=182` = `data=182`, `gaps=0`. **267 s kill** → overflow after 64 s, reconnect 1.4 s after the hub restarted, one GAP of 204 readings, 353 data + 204 = 557 readings = the run length. **134 s STOP** → no light events, no `sample_overrun`, backlog of 134 committed within 1 s of CONT. `log_verify` PASS on both runs |
| — | IPC ladder rung 6 on the Pi (real hub) | ✅ In effect (2026-11-30): rungs 3–4 ran against `hub_main` + `storage_main`, not `hub_listen`. Rung 5 ran against it too (2026-12-05) |
| S0 | Soil seesaw driver (`src/soil/soil_sensor.c`), SSO/SSR/SSC tests, `soil_probe` | ✅ Done (2026-10-28): SSO 7/7, SSR 10/10, SSC 2/2; `make test`, `make asan`, `make memcheck` green in WSL |
| — | On-Pi `soil_probe` run | ✅ Pass (2026-10-28): checks 1–4 PASS on the Pi; sensor alive. **Counts recorded 2026-12-05 (SoakTargets O6):** open air mean 340.7 (CV 0.57%), wet soil in the pot mean 1002.3 (CV 1.99%), jitter p99 96–101 µs; dry still owed |
| S1 | `gt_soil_reinit` (shared `init_chip`, mirrors `gt_light_reinit`) | ✅ Done (2026-10-28): SSI 4/4; `make test`, `make asan`, `make memcheck` green in WSL |
| S2 | `src/soil/soil_loop.c`: schedule, health, 5 s offline probe, open retry, IPC send/pump | ✅ Done (2026-10-28): SLC 4/4, SLS 4/4, SLH 4/4, SLI 2/2; `make test`, `make asan`, `make memcheck` green in WSL |
| S3 | `src/soil/soil_sensor_main.c` + `make soil_sensor` | ✅ Builds in WSL (2026-10-28); ✅ runs on the Pi under the supervisor (rung 5, 2026-12-05) |
| — | IPC ladder rung 5 on the Pi (soil → hub → storage, with unplug/replug and `log_verify --sent`) | ✅ Pass (2026-12-05, rosemary pot, SoakTargets C6 S1 + S2c): S1 71 min, light 4260 + soil 71 = 4331 committed, `log_verify` PASS `lost=0` `gaps=0`. S2c: soil out 11 min → `sensor_offline` → `sensor_reinit` / `sensor_online` on replug, GAP of 11; counters = DATA + GAP |
| — | Soil at the real 60 s period on the Pi (about 1 h, steady counters) | ✅ Pass (2026-12-05, S1): 71 readings, spacings 59999195–60000177 µs, `off_period=0`, soil `sample_stats` p99 1126 µs |
| — | Hop-2 (hub→storage) format | ✅ Decided 2026-10-23: the 24 B record (see Decisions) |
| PF-23 | Reading times: message v2 `read_ms`, the hub stamps receive time − age | ✅ Code (2026-12-04): HAC 18, HEV 4, HEL 15, LLP-13, SLS-05, IOV-06; ✅ on the Pi (2026-12-05): 75 s hub `SIGSTOP`, 385 sent = 385 committed, stored light times 1 s ± 1 ms through the freeze |
| PF-24 | Skipped slots (failed read, offline, not open, overrun) sent as one GAP before the next reading | ✅ Code (2026-12-04): MSL 7, IOV-07, LLP 15, SLS 5, SLN 2, SLH 5; ✅ on the Pi (2026-12-05): light unplugged 58 s → one stored GAP of 59; soil in C6 S2c → GAP of 11 |
| L2 | Light jitter in the running process: `src/common/sample_stats.c`, a `sample_stats` line per 10 min window and at stop | ✅ Code (2026-12-04): SSA 5/5, SSW 3/3, SSF 6/6, LLP 17/17 (LLP-16/17 new); ☐ `make asan` / `make memcheck`; ✅ on the Pi (2026-12-05): one line per 10 min, p99 123–852 µs across C6 S1/S2 (852 under SD write load). Soil's copy (SoakTargets.md C2/C6): ✅ on the Pi 2026-12-05, p99 77–1240 µs |
| L5 | `tools/soak_monitor.sh`: one CSV line per 60 s (time, NTP sync, service state, temperature, throttle flags, free disk, log size and segments; PID, CPU ticks, VmRSS, VmHWM for each of the five processes) | ✅ Code (2026-12-04): WSL checks M1–M2 (37 columns on every line; PIDs match `child_start`; hub `kill -9` → new `hub_pid` only); ✅ on the Pi (2026-12-05): `-i 10` for about 25 min under the service, `temp_c` 41–43, `throttled=0x0`, `service=active`, no lines missing across an SSH close |
| C6 | Sampling checks on the Pi under the service (SoakTargets.md C6): S1 normal, S2a–e degraded, S3 restarts | ✅ S1 and S2a–e (2026-12-05): every run `log_verify` PASS, `lost=0`, `off_period=0`, every p99 < 10 ms; ☐ S3 |

### Not done yet
Since 2026-10-28 every piece on the path light sensor → hub → storage is built and tested in WSL: the IPC client (Steps 10–24), the hub and its hop-2 sender (H1–H9), and the light process (H10). Lucas's soil process is built too (S0–S3). What's left, next item first:
- **C6 S3 on the Pi** (SoakTargets.md C6): `kill -9` each process in turn, then a service restart. Then the 48 h soak, with its first 2–4 h watched in place of the Phase 5 rehearsal.
- **O6 dry reading** (SoakTargets.md O6): after the soak, once the rosemary's top 2–3 cm is dry.
- **PF-22** (found on the Pi 2026-11-30, Pipeline-Findings.md): the one-listener lock can be dodged by deleting the run directory.
- **Records from before a restart across midnight** land in the next day's segment (PF-21, Pipeline-Findings.md). PF-06 only fixed storage running through midnight.
- **Storage:** disk full, the read-only file system, the heartbeat and the on-Pi power pulls are still open. See *Mechanism D: storage* at the end of this file, and its *Not done yet*.

### Log
- **2026-10-23:** Plan written. Step 0 is complete as committed. The last commit says the test structure was verified; this session did not re-run the suite. Next: Step 1.
- **2026-10-23 (end of day):** Steps 1–9 landed:
  - The health tracker (SHR 7/7, SHS 5/5).
  - The log formatter and event names (LGF 8/8, SHE 5/5).
  - The 16 B sensor→hub message (MSE 7/7, MSD 7/7).
  - The 24 B record codec with CRC-32 (CRC 3/3, RCE 8/8, RCD 8/8).

  `make test`, `make asan` and `make memcheck` all pass: 76 tests across 12 binaries, 0 Valgrind errors, 0 bytes in use. Hop 2 was decided as the 24 B record, because the hub owns the timestamp and records can wait up to about 17 min in its queue during a storage outage.

  Surprises:
  - DESIGN.md had drifted in four places: 16 B was assumed on both hops, the range check said lux instead of raw count, a stray prompt line sat at the top, and the AI-usage heading appeared twice. All four are fixed.
  - The RCD tests have to recompute the CRC after breaking a header byte. Otherwise the CRC check alone rejects every case, and the magic/version/type/sensor checks never run.
  - In a red step, plain `make test` stops at the first link failure, so the existing binaries were built and run separately to confirm they stayed green.

  Next: the IPC client (see *Not done yet*).
- **2026-10-24:** Planned the IPC phase (Steps 10–24) into this file: the Code map, the connection and ring rules, and the Light → IPC → Hub ladder. Decided on `SOCK_SEQPACKET` for `hub.sock` and a `hub_listen` stand-in on the Pi. Steps 10–19 landed:
  - The socket seam (`ipc_sock.h`) and the fake socket.
  - The client API in `ipc.h`.
  - The receive-side length check (IFD 6/6).
  - Client open and close (ICO 2/2, ICC 3/3).
  - Send to a reachable hub (ICS 6/6).
  - Reconnect with backoff, and `pump` (ICR 8/8).

  `make test`, `make asan` and `make memcheck` all pass: 101 tests across 17 binaries, 0 Valgrind errors, 0 bytes in use.

  Surprises:
  - Every test binary links all of `src/`, so a function in `src/` can't call one that doesn't exist yet without breaking every binary. That moved `gt_ipc_client_open` to Step 22 and ICO-03/04 to Step 21. ICC-03 moved to Step 18 because only `send` can fill the ring. See *Decisions*.
  - `gt_ipc_client_open_ops` had to go in `ipc_sock.h`, because declaring it in `ipc.h` would make the two headers include each other.
  - The running totals reported in chat after Steps 18 and 19 were wrong (95 and 103). Recounting from `make test` output gives 93 and 101.

  Next: Step 20, overflow and the GAP message.
- **2026-10-24 (end of day):** Steps 20–24 landed, which completes the IPC phase:
  - Overflow, the GAP message and `gt_ipc_client_stats` (IOV 5/5).
  - Loopback tests over a real `SOCK_SEQPACKET` socket, plus open by path (IPL 5/5, ICO 4/4).
  - The Linux socket layer `src/common/ipc_sock.c` and `gt_ipc_client_open`.
  - `hub_listen`, a `poll()`-based hub stand-in for the Pi, with a single-instance lock.
  - DESIGN.md's *IPC overhead* now names `SOCK_SEQPACKET`.

  `make test`, `make asan` and `make memcheck` all pass: 113 tests across 19 binaries, 0 Valgrind errors, 0 bytes in use. Under `valgrind --track-fds=yes` the loopback tests leave only the 3 standard fds open, and they leave no `/tmp/gt-ipl-*` directories behind. A throwaway smoke program in the scratchpad (not committed) drove `hub_listen` with the real client in WSL:
  - every message was printed, with the soil stream interleaved;
  - a skipped counter was flagged once, and a GAP covered its range;
  - a 15 B packet was rejected and its connection closed;
  - a second copy was refused with `already running`;
  - after `kill -9`, a restart reclaimed the stale socket.

  IPC ladder rungs 1–2 pass. Rungs 3–6 still need the Pi.

  Surprises:
  - The kernel behaved as the tests assumed, with no test changes. An AF_UNIX client can send before the hub calls `accept`. A send after the hub closes fails with `EPIPE` / `ECONNRESET`, and with `MSG_NOSIGNAL` no SIGPIPE is raised. Connecting with no listener fails quietly.
  - `-Werror` turns an unused `static` into a build error for every binary, so each new static in `src/common/ipc_client.c` was wired in by the same write that added it. `src/common/ipc_sock.c` was broken between its writes until the ops table landed. `hub_listen_main.c` is excluded from the test link, so its partial writes never affected the tests.
  - Copying a struct with `=` isn't guaranteed to copy its padding bytes. IPL-05's "left untouched" check uses `memcpy` + `memcmp` instead.
  - Socket files on Windows-mounted drives aren't reliable under WSL2, so the loopback tests make their directories under `/tmp`.
  - A `hub_listen` killed with `kill -9` leaves its socket file behind. Removing that file safely needed the one-listener-per-socket lock, now a *Decision* the hub and storage will follow too. Probing with `connect()` was rejected because two copies started together could both see the file as stale.
  - IPL-03's first name was exactly 45 characters, over the limit, so it was shortened to `hub closes: DISCONNECT, no SIGPIPE`.
  - Noted for later, no change made: the client queues a GAP only together with the next accepted reading, never from `pump`. If the sensor goes offline right after an overflow, the GAP waits until readings resume. If the process closes first, the GAP is dropped along with the ring ("Close drops the buffer").

  Next: `src/light/light_sensor_main.c`, then IPC ladder rungs 3–4 on the Pi against `hub_listen`.
- **2026-10-27:** Pipeline-Findings PF-08 to PF-20 resolved or written into the docs (commit timing, the sent-range check, clock events, log fields, `.corrupt` names, the clock wait, run-time N and T). `Menu-Mechanism-D` merged to `main` (#90). Code-smell refactors (#112–#115): storage split into smaller files (`storage_flusher.c` out of `storage_server.c`), `gt_log_format` down to 3 parameters, fewer returns and simpler conditions. Hub steps H1–H10 planned (*Hub steps*), building the hub before the light process.
- **2026-10-28:** H1–H10 landed (#116, #118): the socket seam's `recv`, `gt_hub_accept`, timeouts and event names, the hop-2 sender (resume wait, stamping at send, queue full + GAP, loopback against real storage), `hub_main`, and the light process (`light_loop.c`, `gt_light_reinit`). The H9 WSL run with storage and hub `kill -9`s passed `log_verify --sent` with `lost=0`. Lucas's soil driver, loop and process (S0–S3, #120) merged the same day, and `soil_probe` passed checks 1–4 on the Pi.

  Surprises: see *Changes from the plan while building H1–H9* and the H10 bullet there.

  Next: the on-Pi runs (`light_probe`, ladder rungs 3–6), then PF-21.
- **2026-11-30:** Docs brought up to date with the code (this file, Pipeline-Findings.md with PF-21, Notes-with-Claude.md, PROBLEM.md spelling). Then the first on-Pi runs of the light pipeline, from `main` at `5e585a6`, with the processes started by hand (sockets in `/tmp/plantpi`, logs in the home directory, no `sudo`):
  - `light_probe`: all four checks PASS, p99 jitter 110 µs.
  - Rung 3: 599 readings in 598.25 s, sent = committed = 599, `log_verify --sent` `lost=0`.
  - Rung 4: a 49.5 s hub kill (no overflow, nothing lost), a 267 s hub kill (one GAP of 204 refused readings; data + GAP readings = the run length) and a 134 s `SIGSTOP` (no `sample_overrun`; the backlog arrived within 1 s). The kernel socket buffer held all 134 frozen-hub messages, so the 64-slot ring never filled.
  - On the Pi's SD card, `storage_commit` fsyncs took 2.9–5.4 ms for 19–69 records.

  Surprises:
  - Typing slips (`STO=$` without `!`, `.build/` for `./build/`) left processes running from earlier tries. Re-running `rm -rf /tmp/plantpi` under them let three `storage_main`s run at once, because the lock file went with the directory (PF-22). The verified logs came from one storage each.
  - Readings held during the outages were stamped with the hub's receive time, so about 200 readings in the 267 s / 134 s run carry times up to about 2 min late (PF-23).
  - `i2cdetect` shows a second device at `0x36` (the soil seesaw) on the same bus.

  Next: rung 5 when the soil sensor is in a plant; meanwhile PF-21, PF-22, PF-23.
- **2026-12-04 (Lily):** PF-23 and PF-24 fixed in code, test first, in steps P1–P7. DESIGN.md is updated (P8).
  - **PF-23:** the 16 B message's unused `seq` is now `read_ms`, the read time on the monotonic clock, and the message version is 2. The hub stamps receive time − age.
  - **PF-24:** each sensor loop counts its skipped slots (new `src/common/missed_slots.c`) and sends one GAP for them before its next reading. So `*_stop counter=` = DATA + GAP readings.
  - **Tests:** `make test`, `make asan` and `make memcheck` pass on all 97 binaries.
    - The new cases are HAC-14–18, HEL-15, LLP-13–15, SLS-05, SLH-05, IOV-06/07 and MSL-01–07.
    - Approved changes to existing expected counters: LLP-04/06, SLS-03/04, SLN-02, SLH-03/04. HEV-03's unknown-bit probe moved to 0x100.
  - **Light jitter (SoakTargets L2), test first:** a new shared module `src/common/sample_stats.c` keeps one window of read lateness in µs (a fixed 600-sample array; extra samples still count in `samples=` and `max_us`). The light loop logs `sample_stats samples=N p50_us= p99_us= max_us=` every 10 min, and `gt_light_loop_finish` logs the partial window just before `light_stop`. `gt_light_loop_tick` gained a `now_us` argument (the main reads the clock once); the 28 existing LLP calls got `ms_to_us(<same ms>)`, with their values unchanged. New cases SSA-01–05, SSW-01–03, SSF-01–06 and LLP-16/17, all passing in WSL; `make asan` / `make memcheck` not yet run on them. The soil copy went to Lucas in SoakTargets.md C2.
  - **On the Pi (SoakTargets O1/O3):**
    - After a reboot with Wi-Fi off, the clock came back seconds behind, from `systemd-timesyncd`'s saved time. `fake-hwclock` isn't installed.
    - The 120 s clock wait ran (`clock_wait_done waited_s=120 synced=0`), and the first segment was `log-20261204.bin`, not 1970.
  - **`tools/soak_monitor.sh` (SoakTargets L5), in steps M1–M3:** appends one CSV line every 60 s (`-i` changes it; `--once` writes one line). Values are raw: cumulative CPU ticks rather than %, and an empty field for anything it can't read. It runs detached with `setsid nohup` and refuses a CSV inside the log directory. Checked in WSL against a running `supervisor_main`: 37 columns on every line, the five PIDs match `child_start`, and a hub `kill -9` shows as a new `hub_pid` only. The start/stop commands are in *Mechanism E → Soak monitor*. DESIGN.md's CPU row now samples every 60 s instead of 10 s; cumulative ticks make the average exact at any interval.

  Surprises:
  - **Why `read_ms` and not the planned "age at send":** the age would only cover a reading's wait in the sensor's ring. The 2026-11-30 frozen-hub readings waited in the kernel socket instead, and only an absolute time on the shared monotonic clock covers that.
  - **Soil and light send the skip GAP at different times:** soil skips slots and reads in the same tick, so its GAP goes out at once. Light sends it on the next reading.
  - **The Wi-Fi link:** the Pi gets internet over Wi-Fi (`wlan0`), not the PC's Ethernet, so SSH stays up with Wi-Fi off.
  - **Line endings:** Python edits on Windows had written CRLF into 16 files. They were converted back to LF; `.gitattributes` keeps `eol=lf`.
  - **Bash redirect order:** `read x < missing_file 2>/dev/null` still prints the error, because the `<` fails before the `2>` applies. `soak_monitor.sh` checks `-r` first, or wraps the read in `{ ... } 2>/dev/null`. Otherwise every sample in WSL (no thermal zone) would add a line to `monitor.out`.
  - **Executable bit:** git doesn't mark `tools/soak_monitor.sh` as executable on its own, so commit it with `git add --chmod=+x`.

  Next: O2 across midnight UTC, then the PF-23/PF-24, `sample_stats` and `soak_monitor.sh` Pi checks on a fresh build.
- **2026-12-05:** The Pi checks from 12-04 passed, and rung 5 and the C6 sampling runs ran with the soil probe in a rosemary pot. Pi on `main` at `2f78a46` (only `tools/` changed since 12-04, so `make supervisor` had nothing to rebuild), under the service. Details are in SoakTargets.md (L2, L3, L5, O2, O6, C6).
  - **Pi checks from 12-04:**
    - PF-23: a 75 s hub freeze kept stored light times 1 s ± 1 ms apart.
    - PF-24: a 58 s light unplug stored one GAP of 59.
    - Light `sample_stats`: one line per 10 min, p99 155–441 µs.
    - `soak_monitor.sh -i 10`: about 25 min, no lines missing across an SSH close.
    - O2: an unsynced spell across midnight UTC, then the rollover when the clock synced; `log_verify` PASS.
  - **Soil calibration (O6), partly done:** open air 340.7 and wet soil 1002.3 (raw means over 30 samples, CV 0.57% and 1.99%). The soil was wet, so the dry reading waits until after the soak.
  - **Rung 5 and C6:** every run gave `log_verify` PASS, `lost=0`, `off_period=0`, and p99 < 10 ms for both sensors.
    - S1, normal (71 min): light 4260 + soil 71 committed, no GAPs. Soil p50 77 µs, where the build before the drift fix was about 12 ms late on every read.
    - S2a, CPU load: light p99 ≤ 380 µs, soil 324 µs.
    - S2b, SD write load: light p99 ≤ 852 µs, soil 1240 µs, the worst so far.
    - S2c, unplugs: soil out 11 min and light out about 60 s; each went offline → reinit → online, with stored GAPs of 11 and 59.
    - S2d, hub freeze: `heartbeat_timeout` → new hub 1.0 s later; `hub.state` turned the 5 readings the frozen hub held into a stored GAP.
    - S2e, storage `kill -9`: new storage 1.0 s later, `recover_ms=1`, first reading accepted 762 ms after the scan, nothing lost.
  - **Tests:** none run in this session. (Lily's C3 driver-count cases LRC, LRU, LLP-20/21, SRC and SLT-08/09 passed earlier today, SoakTargets.md C3.)
  - **Decided:** the Phase 5 rehearsal is skipped. The first 2–4 h of the soak are watched instead, and the light cover check moves to the soak's start and end.

  Surprises:
  - **A 30 s soil unplug can't take soil offline:** it reads every 60 s and goes offline on the 10th failed read, so it takes about 10 min. SoakTargets S2c is now 11 min.
  - **A storage `kill -9` left no `recovery_gap`:** records already passed to `write()` sit in the page cache and survive the kill (Notes-with-Claude.md). SoakTargets S2e no longer expects one.
  - **A real midnight UTC rollover fell in S2c** (17:00 local), with `segments=2` and nothing lost: the first synced rollover under the service.
  - **Jitter p50 was lower under CPU load** (light 75 vs about 105 µs, soil 10 vs about 75 µs), likely because busy cores don't drop into sleep states.
  - **The open-air soil reading (about 340) is above Adafruit's ~200**, so it may overlap dry soil. This matters for O7 and the dry threshold.
  - **Soil's hourly p99 is its max**, because 60 samples are too few for a separate p99. One read near 1.1 ms in each hourly window set it.
  - **`mv` onto a folder name that already exists** put a run's log inside the earlier one, twice. The logs were moved back out, and SoakTargets C6 now warns about it.

  Next: C6 S3, then start the 48 h soak and watch its first 2–4 h; O6's dry reading after the soak.
- **2026-12-07 (Lucas):** The C4 fault-isolation campaign ran on the Pi under the service, at `eeb7161`, with no code changes. The full write-up is in *Mechanism E → C4 fault-isolation evaluation*.
  - **Runs:** 4 × 50 `kill -9`, 4 × 20 `SIGSTOP`, storms for all four children, and the five disconnect runs.
  - **Result:** 16/17 runs with 0 failed checks.
    - 280/280 injections were detected and restarted, and only the target's PID changed.
    - Restart p99: 1101–1612 ms. Hang detection: max 5064 ms.
    - Every storm gave 10 restarts with every gap within policy.
    - All 17 `log_verify` runs gave PASS with `lost=0` and `corrupt_files=0`.
    - The 50 hub kills lost no readings.
  - **Failed:** in `disconnect light 3 --hold 90`, one reconnect took 2001 ms against the ≤ 2000 ms target. Light retries only on its 1 s tick with a 2 s backoff cap, so after a long hold the retry can land a full 2 s after the hold ends. Still open.
  - **Tests:** none run (no code changed).

  Surprises:
  - **Every storage fault left a `recovery_gap`:** 70 of 70 (averaging 18.7 readings per kill and 19.2 per hang), where C6 S2e's single kill left none.
  - **A hub hang loses readings, unlike a hub kill:** about 4.5 light readings per hang, stored as a GAP through `hub.state`, against 0 for a kill.
  - **The script keeps no CSV for a failed run,** only its `/tmp` work directory. That is why the 90 s light run looked like it had no CSV.

  Next: decide on the light reconnect result; explain the soil GAP of 1 in `kill soil 50`; then the rows `child_faults.sh` doesn't run (60 s storage freeze, cold start, fuzz) and C6 S3.

# Mechanism D: storage

## Goal
Every reading the hub forwards reaches the microSD card in a form that survives a power cut, a `kill -9` or a full disk queue without a corrupt record ever being readable, and without a reading being lost silently (DESIGN.md Mechanism D). Built on branch `Menu-Mechanism-D`, test first throughout: each step's tests were written and seen failing before the code.

## Code map
- **`include/common/log_record.h`, `src/common/log_record.c`:** the 16 B segment header codec (`gt_seg_header_encode` / `_decode`), next to the 24 B record codec.
- **`include/storage/storage_recover.h`, `src/storage/storage_recover.c`:** `gt_recover_scan` (the longest valid prefix of an in-memory segment) and `gt_storage_recover_ops` (read, scan, then truncate + fsync a torn tail, or rename a bad segment to `.corrupt` + fsync the directory).
- **`include/storage/storage_pending.h`, `src/storage/storage_pending.c`:** the pending buffer: raw 24 B records plus each one's add time, `due` at N = 64 or T = 60 s after the oldest (changed with `gt_pending_set_limits`, PF-11).
- **`include/storage/storage_seq.h`, `src/storage/storage_seq.c`:** the sequence guard (accept / reject / gap) and the GAP record for missing `seq`s.
- **`include/storage/storage_io.h`:** the `gt_file_ops` seam (the ctx is one directory, handles are fds, reads and writes take an offset). **`tests/fake_file.h`:** an in-memory directory with a current and a synced copy of every file, scripted failures, and `fake_fs_power_cut()`.
- **`src/storage/storage_file.c`, `src/storage/storage_file_io.c`:** the Linux file layer (`gt_file_ops_linux`), sharing its handle ops through **`include/storage/storage_file_internal.h`**. `storage_file.c` is the directory side (`openat` / `renameat` / `unlinkat` inside one open directory, `fsync` on the directory, the ops table); `storage_file_io.c` is the open-file side (whole-buffer `pread` / `pwrite` loops, `fsync`, `ftruncate`).
- **`include/storage/storage.h`:** the storage object, built from four files that share its struct through **`include/storage/storage_internal.h`**:
  - **`src/storage/storage.c`:** append, stats, `gt_storage_rx` and `gt_storage_resume`; `gt_storage_set_batch` (N, T) and the flusher's wake, `gt_storage_wait_due` / `gt_storage_wake` (PF-11).
  - **`src/storage/storage_segment.c`:** segment names and the sorted segment listing.
  - **`src/storage/storage_open.c`:** open (marker, recovery, picking the active segment) and close.
  - **`src/storage/storage_flush.c`:** flush, rollover + retention, shutdown.
- **`include/storage/storage_proto.h`, `src/storage/storage_proto.c`:** the 8 B `seq_resume` reply codec.
- **`src/storage/storage_event.c`:** the `GT_STORAGE_EV_*` flag → log name / level / reason table.
- **`include/storage/storage_server.h`:** the storage process's two loops. **`src/storage/storage_server.c`:** `gt_storage_serve` (the `poll()` rx loop). **`src/storage/storage_flusher.c`:** the flush thread (`gt_flusher_tick`, `gt_flusher_run`).
- **`include/common/listen_sock.h`, `src/common/listen_sock.c`:** the one-listener lock and bind, moved out of `hub_listen_main.c` (Decisions: one listener per socket). `hub_listen` now calls it.
- **`include/verify/log_verify.h`, `src/verify/log_verify.c`:** the offline verifier, `gt_verify_dir_ops`, and `gt_verify_sent`, which compares a passing report with the sender's range A..B (PF-12).
- **Process mains:** `src/storage/storage_main.c` (the storage process: `storage_main [-n N] [-t T_SECONDS] [-c CAP] DIR SOCK`; `-c` shrinks the pending buffer below 1 MB for the small-test-cap outage run, N ≤ CAP, and `storage_start` logs `cap=` and `recover_ms=`, then one `first_accept` line once the first record arrives, C1 2026-12-04), `src/storage/storage_feed_main.c` (load generator standing in for the hub: `storage_feed [-r] SOCK COUNT [RATE_HZ]`; with `-r` it keeps running across storage restarts, reconnects, and picks its next `seq` with `gt_next_seq` like a running hub), `src/verify/log_verify_main.c` (the `log_verify` tool: `log_verify [--sent A..B] DIR`). Makefile targets `storage_main`, `storage_feed`, `log_verify`.
- **`tools/storage_faults.sh`:** automated `kill9` / `sigterm` rounds against the real process, driven by one `storage_feed -r` for the whole run. Since C1 (2026-12-04) it also has `inject write|fsync ROUNDS`, `outage CAP SECONDS` and `recovery ROUNDS` (one per SoakTargets.md C1 target, described in the script's header), `KEEP=1` to keep the work directory on a pass, and a count of `kill9` recovery passes that cut a torn tail (PF-05).
- **`tools/fault_shim/storage_fault_shim.c`** (`make fault_shim` → `build/storage_fault_shim.so`): an `LD_PRELOAD` library that fails `pwrite` / `fsync` on segment files only, either every Kth call (`GT_FAULT_MODE`, `GT_FAULT_EVERY`, optionally a torn write with `GT_FAULT_TORN=1`) or while a flag file exists (`GT_FAULT_FILE`, the outage switch), and logs each injected failure to `GT_FAULT_LOG`. Storage's own code is unchanged. Linux only, not part of `make test`.

## Decisions (Mechanism D)
- **One pending buffer** (2026-10-26). The 64-record batch and the 1 MB outage queue are the same buffer: records stay in it until a flush succeeds. A flush writes everything pending.
- **Raw bytes are stored.** The pending buffer keeps the 24 B exactly as received and checked by `gt_record_decode`; a flush writes them unchanged, with no second encode.
- **Each pending record keeps its add time**, so a record that arrives during a slow flush is still flushed within the 62 s commit-latency target (about 350 KB at full capacity). The first version restarted the clock at commit; it was changed to stay inside the Evaluation plan.
- **The mutex lives inside `gt_storage`** and is never held during file I/O. `handle`, `committed_offset` and `degraded` belong to the one flushing thread.
- **Segment names use integer date maths, not `gmtime_r`:** on 32-bit Raspberry Pi OS `time_t` is 32 bits and `gmtime_r` fails after January 2038. Checked against Python for every day 1970–2100.
- **Recovery repairs only the newest segment**; if it holds no records, older segments are read for the last `seq`.
- **A clock behind the log keeps appending** to the newest segment instead of creating an earlier-dated one.
- **The shutdown is its own function** (`gt_storage_shutdown`), separate from `close`, so a failed final flush is reported and never followed by a marker. `close` writes nothing.
- **`unclean_shutdown` only when segments exist:** a fresh install is not a crash.
- **Backlog and full-buffer events:** `storage_backlog` once per threshold crossing (50/75/90%), `storage_degraded reason=queue_full` once per full spell. The GAP for refused readings comes for free from the sequence guard: refusing leaves the last accepted `seq` alone, so the next reading skips the refused ones.
- **Retention deletes only outside the window and beyond the newest 30**, so a clock that jumps forward can't wipe the history. Rollover while degraded first cuts the old segment's torn tail (Step 11b).
- **Lock before open:** storage takes `storage.sock.lock` before recovery, so two storage processes can never touch one segment.
- **`seq_resume` carries the last *accepted* `seq`**, not the last committed (DESIGN.md corrected).
- **The rx loop and flush thread live in the library**, so the loop is tested over a real socket (SSV) and one flush pass with the fake (FTK); `storage_main` only wires them up. On stop, frames already in the socket are still accepted.
- **Verifier coverage rule:** after `seq` *s* the next must be *s* + 1, unless the previous record is a GAP and the next equals `GAP.seq + GAP.value`.
- **The sent check compares ranges, not counts** (2026-10-27, PF-12). Within one hub run the sent `seq`s are one unbroken range A..B, and a passing report already guarantees every `seq` from its first to its last is stored or GAP-covered. So `gt_verify_sent` only compares the two ranges:
  - lost = the sent `seq`s outside the log's range;
  - a `seq` after B fails as `seq_not_sent`;
  - `seq`s before A (earlier runs) are allowed.

  Counting `data + gap_readings` was rejected. It only worked because `storage_feed` never sends a GAP: a hub GAP has its own `seq`, and its value counts refused readings that never got one, so the sum would be wrong once the hub exists. A per-`seq` sent log was rejected as unnecessary, since a range says the same.
- **Rollover flushes the old day first** (2026-10-26, PF-06). `gt_storage_rollover` flushes pending records into the old segment before it creates the new one, so a day's records stay in that day's file. A record that arrives between midnight and the flusher's next 1 s pass still counts as the old day's. Splitting each batch by each record's own day was rejected: it is exact, but needs a much larger change to the flush and the pending buffer. If the pre-flush fails, the existing degraded path cuts the old tail and the records go into the new segment. SRO-11, SRO-12 and FTK-05 were changed with approval, because they asserted the old behaviour.
- **A storage-made GAP carries the last accepted record's time** (2026-10-26, PF-07). That is the earliest the gap could have started, and the next record marks its end, so the gap's length is kept. Recovery reports the newest record's time (`last_timestamp_us` in the scan, the report and the open info), so a GAP found after a `kill -9` gets it too. `gt_seq_gap_record` takes it as a new argument. Keeping the "time storage found out" was rejected: start and end were the same, so the length was lost. SQG-07 and SFL-03 were changed with approval, because they asserted the old time.
- **Commits are timed inside storage and logged by the caller** (2026-10-27, PF-08). An optional monotonic clock (`gt_storage_set_clock`) times every commit (`commit_us`) and its fsync alone (`fsync_us`), including the rollover pre-flush and the shutdown flush. Storage keeps returning events as flags with no I/O, so the numbers go into `gt_storage_stats`. `gt_storage_log_commit` turns them into `storage_commit` (INFO) and `fsync_slow` (WARN, over 1 s), called once per flush-thread pass and around the shutdown. Timing the whole flush in the flush thread was rejected: it mixes write and fsync and misses two of the three commit paths. fsync p50/p99 are computed offline from the log. FTK-02 was changed with approval: it asserted a healthy flush logs nothing.
- **Log lines carry their facts** (2026-10-27, PF-14). `storage_backlog` has `percent=N pending=P`, logged by `gt_storage_log_rx_events` because event flags can't carry numbers. `storage_stop` has `segment=… last_seq=…`. Open reports every older segment that the walk back cut or renamed: up to 8 by name, any more counted.
- **`.corrupt` files are kept, never replaced** (2026-10-27, PF-20). A second copy of the same segment gets `<name>.2.corrupt` and so on. Retention still never deletes them, so the 128-name listing limit is a documented known limit rather than a fix. `segment_create_error` is logged once per failure spell.
- **An empty log waits for the clock** (2026-10-27, PF-20). `storage_main` waits up to 120 s for `clock_synced` before open names the first segment (`clock_wait`, `clock_wait_done`), so an unsynced Pi doesn't start `log-19700101.bin`. Deferring segment creation inside the library was rejected: it is exact, but needs a "no active segment" state across open, flush and rollover. A log that already holds a segment never waits.
- **The clock's unsynced period is logged by the flush thread** (2026-10-27, PF-13). It already gets `clock_synced` and the monotonic `now_ms` on every pass, so it logs `clock_unsynced` once per spell and `clock_synced unsynced_ms=N` when the spell ends.
- **Storage's heartbeat is sent by the rx thread** (proposed 2026-10-27, PF-10; **confirmed 2026-12-01 by Lily**, who now owns the heartbeat). The flush thread can sit in a stalled `fsync()` for seconds, so a heartbeat sent from it would stop exactly when the supervisor most needs to tell "slow" from "hung". The rx thread never touches the disk. DESIGN.md's diagram now matches its `fsync_slow` row. What building it needs (Mechanism E, step E7):
  - `gt_storage_serve`'s `poll()` takes a 1000 ms timeout instead of `-1`, so the beat goes out even when the hub is quiet.
  - The beat carries the committed-record count (`progress`) and how long the flush thread has gone without finishing a pass (`stall_ms`), so `gt_storage_stats` gains the time of the flush thread's last finished pass. See *Decisions (Mechanism E)*.
- **N and T are run-time options, and an append wakes the flusher** (2026-10-27, PF-11). `storage_main -n N -t T_SECONDS` sets them through `gt_storage_set_batch` → `gt_pending_set_limits` (the `#define`s stay as the defaults). Between its 1 s passes, the flush thread waits in `gt_storage_wait_due` on a condition variable (on `CLOCK_MONOTONIC` on Linux), so the append that makes a flush due starts the commit at once.
  - **The signal fires only when a flush *becomes* due,** and each wait uses it up. Firing "while due" was rejected: after a failed flush the records stay pending, so the flusher would spin retrying a broken card instead of waiting for its 1 s pass (SWT-03).
  - **`storage_main` calls `gt_storage_wake` after the rx loop returns,** because a signal handler can't safely call `pthread_cond_signal`.
  - **Rejected:** keeping the 1 s poll and rewording DESIGN.md (then N = 1 would mean "flush every second"), and rebuilding with `-D` for each point.
- **Test ID prefixes:** `SGH` segment header, `RSC` recovery scan, `PND` pending buffer, `SQG` sequence guard, `SRV` storage recover, `SNM` segment name, `SOP` open, `SAP` append, `SFL` flush, `SFE` flush errors, `SCL` shutdown, `SBL` backlog, `SRO` rollover, `SLB` real-file loopback, `LCK` listen lock, `LBD` listen bind, `RSE` / `RSD` resume encode / decode, `SRX` rx frames, `SEV` event names, `FTK` flusher tick (incl. commit and clock logging), `SSV` serve loopback, `VFY` verifier, `NSQ` next seq (`gt_next_seq`, PF-03), `SLE` storage log events (PF-14), `VSR` verifier sent range (PF-12), `PNL` pending limits, `SBT` storage batch settings, `SWT` storage wait / wake (PF-11).

## Status (Mechanism D)
| Step | What | Result |
|---|---|---|
| 1 | Segment header codec | ✅ SGH 8/8 (121 tests, 20 binaries) |
| 2 | Recovery scan | ✅ RSC 9/9 (130, 21) |
| 3 | Pending buffer | ✅ PND 11/11 (141, 22) |
| 4 | Sequence guard | ✅ SQG 9/9 (150, 23) |
| 5 | File seam + fake | ✅ build green, scratchpad smoke test |
| 6 | Recover one segment | ✅ SRV 10/10 (160, 24) |
| 7a–7d | Names, open, append, flush | ✅ SNM 8, SOP 12, SAP 12, SFL 10 (202, 28) |
| 8 | Write / fsync failures | ✅ SFE 9/9 (211, 29) |
| 9 | Clean-shutdown marker | ✅ SCL 10/10 (221, 30) |
| 10 | Backlog, refused readings, GAP | ✅ SBL 8/8 (229, 31) |
| 11, 11b | Rollover + retention; degraded rollover | ✅ SRO 12/12 (241, 32) |
| 12a | Linux file layer | ✅ SLB 9/9 (250, 33) |
| 12b | Shared listener lock and bind | ✅ LCK 5, LBD 6 (261, 35) |
| 12c | `seq_resume` codec, rx frames | ✅ RSE 4, RSD 6, SRX 9 (280, 38) |
| 12d | Event names, server loop, flush thread, `storage_main`, `storage_feed` | ✅ SEV 5, FTK 6, SSV 7 (298, 41) |
| 13a–13b | Verifier, `log_verify`, `storage_faults.sh` | ✅ VFY 10 (308, 42) |
| — | `make test`, `make asan`, `make memcheck` (WSL + GitHub CI) | ✅ green at every step |
| — | `storage_faults.sh sigterm 20` / `kill9 50` | ✅ sigterm 20: 0 failed checks, 0 GAP readings, 1773/1773 committed · kill9 50: 0 failed checks, 0 corrupt files, 18742 sent = 13249 committed + 5493 GAP-covered (recorded 2026-10-26, WSL2) |
| — | 20 power pulls on the Pi | ☐ Not run |
| — | Storage on the Pi under the service, C6 runs (2026-12-05) | ✅ Every run `storage_stop clean=1`, `refused=0`, committed = hub sent. **S2b** (`dd` write loop on the same card, 19 min): no `storage_write_error` / `fsync_error` / `storage_degraded`, 1182 committed. **S2e** (`kill -9` at 5 min): `child_exit … cause=external` → new storage 1.0 s later, `unclean_shutdown`, `recover_ms=1`, `first_accept since_scan_ms=762`; hub `storage_unreachable` → `storage_reconnected`, `seq_resume next_seq=311`; no `recovery_gap` (all 311 records were written), 311 + 919 = 1230 committed = sent, `log_verify` PASS `gaps=0` |
| C1 | `storage_main -c`, `recover_ms`, `first_accept` (SAR-09–14, SLB-10, SPL-09–12); fault shim; `storage_faults.sh` `inject` / `outage` / `recovery` modes | ◐ Code 2026-12-04; Mac-only checks of the changed tests (ASan + UBSan) passed. ☐ `make test` / `asan` / `memcheck` in WSL |
| C1 | Rerun on current code: `sigterm 20`, `KEEP=1 kill9 50` (with the torn-tail count) | ☐ WSL · ☐ Pi |
| C1 | `inject write 20`, `inject fsync 20` | ☐ WSL · ☐ Pi |
| C1 | `outage 200 15` | ☐ WSL · ☐ Pi |
| C1 | `recovery 20` (p50 / max of `recover_ms` and `since_scan_ms`) | ☐ WSL · ☐ Pi. One Pi sample from C6 S2e (small segment): `recover_ms=1`, `since_scan_ms=762` |

## Verification (Mechanism D)
- **Every step:** `make test && make asan && make memcheck` in WSL; GitHub CI runs the same.
- **The real process** (WSL), with `D=$(mktemp -d); S=$D/storage.sock`:
  1. `build/storage_main $D/log $S`: `storage_start ... created=1 last_seq=none`.
  2. A second copy prints `already running`.
  3. `build/storage_feed $S 200 0`: `sending from 0`, `seq 0..199`.
  4. Ctrl-C: `storage_stop clean=1 committed=200`.
  5. Restart + feed: no `unclean_shutdown`, the reply continues at 199.
  6. Feed at 10 Hz and `kill -9` storage mid-feed.
  7. Restart: `unclean_shutdown` and `recovery_event`; the reply is the last committed `seq`.
- **Fault rounds:** `tools/storage_faults.sh sigterm 20` and `tools/storage_faults.sh kill9 50`. Target: `0 failed checks`.
  - **C1 additions (2026-12-04):** `make fault_shim` first, then `tools/storage_faults.sh inject write 20`, `inject fsync 20`, `outage 200 15` and `recovery 20`. Target for each: `0 failed checks`. Run with the network clock synced: on an empty log storage otherwise waits up to 120 s before it starts.
  - **One feed for the whole run:** `storage_feed -r` acts as a hub that keeps running while storage restarts, so a `kill -9` loss must show up as a GAP (PF-03), not as reused `seq`s.
  - **Each round:**
    1. Start storage and wait for its `storage_start` line. The socket file can't be trusted, because a `kill -9` leaves the old one behind.
    2. Check that it did *not* log `unclean_shutdown`, since every start follows a clean stop.
    3. Check that the feed's `seq_resume` reply equals the last `seq` the verifier saw.
    4. Stop storage: SIGTERM after a random 0.1–0.9 s, or `kill -9` after a random 1.0–2.9 s. The flusher commits once a second, so an earlier kill would never see a commit and every loss would hit the empty-log case, where storage writes no GAP.
    5. **`kill9` only, a recovery pass (PF-05):** pause the feed (`SIGSTOP`), start storage so it recovers (it must log `unclean_shutdown`), then SIGTERM it.
    6. `log_verify` must pass, and the log may not cover more `seq`s than the feed has sent. In `sigterm` mode it must hold no GAP.
  - **Settle and the final check:** after the last round, start storage once more so the last hole gets its GAP. Then stop the feed, which reports `sent N records, seq A..B`, and stop storage. The check is the Evaluation plan's formula, run as `log_verify --sent A..B` (PF-12): every `seq` in A..B is committed or GAP-covered and nothing past B is stored, i.e. sent − committed − GAP-covered = 0 (`lost=0`). The script also checks N = B − A + 1 (no `seq` reused) and that the log starts at A, since this run's log starts empty.
  - **Negative control (2026-10-26):** a scratch build of the feed that always continued from the reply + 1 passed every per-round check in `kill9 5`, but failed the final check ("1600 records in 0..1165").
- **(N, T) settings (PF-11):** `build/storage_main -n 1 -t 1 $D/log $S` with `build/storage_feed $S 50 10`. `storage_start` shows `batch_n=1 batch_t_s=1`, and the log holds about 50 `storage_commit records=1` lines: one fsync per record, not one per second.
- **Power pulls (on the Pi, by hand, 20 times):**
  1. Image the SD card first, so a damaged card can be restored.
  2. Start `storage_main /var/lib/plantpi /run/plantpi/storage.sock` and `storage_feed /run/plantpi/storage.sock 100000 50`.
  3. Pull the USB-C cable at a random moment. Note the time since the last `storage_start` or commit, so the results can say how many pulls really landed mid-batch.
  4. Boot, start `storage_main` (expect `unclean_shutdown`, maybe `recovery_event`), stop it, then run `log_verify /var/lib/plantpi`.
  5. Target: `log_verify` passes every time; loss ≤ one unsynced batch (the `seq_resume` gap to the feed's last sent `seq` is ≤ 64 records or 60 s).

## Not done yet (Mechanism D)
- **Disk full and read-only file system:** `ENOSPC`, the 64 KB `statvfs` reserve, and `EROFS` (`storage_disk_full`, `storage_readonly`). Each needs a "disk full" status out of the file seam first.
- ~~**The hub side of hop 2:** reading `seq_resume` and picking the next `seq` by the max rule (Decisions, PF-03), and the 1024-record queue.~~ **Done (2026-10-28, H4–H9):** `src/hub/hub_sender.c`; see *Hub steps*.
- **The heartbeat to `sup.sock`:** Mechanism E (Lily). Comes from the rx thread (*Decisions*, PF-10, confirmed 2026-12-01); built in step E7.
- ~~**The clock wait, on the Pi:** on an empty log `storage_main` now waits up to 120 s for the clock (PF-20), but WSL's clock is always synced, so the wait has not been seen running. Check it on the Pi with the network unplugged.~~ **Done (2026-12-04, SoakTargets O3):** `clock_wait_done waited_s=120 synced=0`, first segment `log-20261204.bin`.
- **On-Pi runs:** the fault rounds and power pulls above.

## Log (Mechanism D)
- **2026-10-26:** Mechanism D planned and built in one day on `Menu-Mechanism-D`: Steps 1–13b above, 308 tests across 42 binaries, all green under `make test`, `make asan` and `make memcheck` in WSL and in CI. DESIGN.md brought in line with what was built (pending buffer, retention rule, recovery order, lock before open, `seq_resume` format and its last-accepted `seq`, `storage.sock` as `SOCK_SEQPACKET`, new log events).

  Surprises:
  - `gmtime_r` can't name a segment after 2038 on 32-bit Pi OS, so dates are computed with integer arithmetic.
  - `renameat` is declared in `<stdio.h>`; the build would have failed in WSL without it.
  - GitHub CI (gcc) failed on `-Wformat-truncation` in a test's clean-up path that clang on the Mac accepted; fixed by deleting files with `unlinkat` instead of building paths. Two other spots were hardened the same way (`memcpy` of a measured length in `list`; an unsigned comparison in SAP's helper).
  - SOP-01 first checked durability with `fake_fs_power_cut()` and then closed storage, which a real power cut can't follow; it now checks the fake's synced copy.
  - Step 10's events changed what SAP-08/09 expected (`QUEUE_FULL` on the first refusal, `BACKLOG` while filling); both were updated with approval to expect the exact events.
  - A rollover while degraded would have stranded torn bytes in yesterday's segment, which recovery never revisits; found while writing Step 11 and fixed test-first as Step 11b.
  - macOS has no `SOCK_SEQPACKET` for local sockets, no `SOCK_CLOEXEC` / `MSG_NOSIGNAL`, and its leak checker hangs on tests that `fork()`; the socket tests (LBD, SSV) run only on Linux.

  Next: run `storage_faults.sh` in WSL and the power pulls on the Pi, then the hub's hop-2 sender (or Mechanism E). (The `storage_faults.sh` runs were recorded 2026-10-26; the hop-2 sender landed 2026-10-28, H4–H9.)
- **2026-12-05:** Storage on the Pi under the service through the C6 runs (SoakTargets.md C6). Every run ended `clean=1` with committed = hub sent.
  - S2b: a 19 min `dd` loop on the same card gave no write or fsync errors.
  - S2e: a `kill -9` gave a new storage 1.0 s later, `recover_ms=1`, and a first reading accepted 762 ms after the scan; the hub resumed at seq 311 with nothing lost.
  - S2c crossed a real midnight UTC (17:00 local): `log-20261205.bin` → `log-20261206.bin`, with nothing lost.
  - No tests run in this session.

  Surprises:
  - **The `kill -9` left no `recovery_gap`.** Records storage has passed to `write()` sit in the page cache and survive a killed process, so a hole appears only when the kill lands on records received but not yet written (Notes-with-Claude.md). A power cut loses the page cache too, which is what the power pulls test.
  - **Most of the 762 ms to the first accept is the hub's reconnect wait,** not storage: the scan itself took 1 ms.

  Next: C1's runs in WSL and on the Pi after the soak (`sigterm 20`, `kill9 50`, `inject`, `outage`, `recovery 20`), and the 20 power pulls.

# Mechanism E: supervisor

## Goal
One supervisor process starts storage → hub → light → soil, notices when any of them crashes or hangs, and restarts only that one, with backoff, so a fault is contained to one process and the soak runs with no manual step (DESIGN.md *Mechanism E*, its Supervisor rows in the *Failure-mode table*, and SoakTargets.md D3). **Owner: Lily** (design, build and the defense, since 2026-12-01). Lucas's process-termination tests run against it once it's built (SoakTargets.md C4). Built test first, one step per turn (E1–E10 below).

DESIGN.md already fixes the numbers, and this section keeps them: 1 Hz heartbeats, a 5 s heartbeat timeout, restart backoff 1 → 2 → 4 … 30 s, reset after 60 s healthy, persistently degraded after 10 failed starts (then one retry every 5 min), SIGTERM → 5 s → SIGKILL, never a replacement before the old PID is reaped, and storage's 30 s allowance for a slow flush. The decisions below settle what DESIGN.md left open.

## Decisions (Mechanism E)
- **`sup.sock` is AF_UNIX `SOCK_DGRAM`** (decided 2026-12-01). Each heartbeat is one `sendto()` from an unbound socket, with `MSG_DONTWAIT | MSG_NOSIGNAL`. There is no connection, so a child has nothing to reconnect: after a supervisor restart, the next beat reaches the new `sup.sock`. A stopped or slow supervisor can only fill its receive buffer, and then `sendto()` returns `EAGAIN` and the beat is dropped, so a child never blocks on the supervisor. **Rejected:** `SOCK_SEQPACKET` like `hub.sock`. It works, but every child would need connect, reconnect and backoff state, and the supervisor an accept loop and a connection table, all to carry one fire-and-forget message a second. (DESIGN.md's *Heartbeat channel lost* row is updated to match.)
- **The heartbeat is 16 B, encoded byte by byte, little-endian,** in the same style and header order as the sensor → hub message (magic, **version, type**), with its own magic, so a heartbeat can never pass as a reading or a record:

  | Off | Size | Field | Value |
  |---|---|---|---|
  | 0 | 1 | magic | `GT_HB_MAGIC` = `0xA8` (message `0xA6`, record `0xA7`) |
  | 1 | 1 | version | `GT_HB_VERSION` = 1 |
  | 2 | 1 | type | `GT_HB_BEAT` = 1 (the only type for now) |
  | 3 | 1 | child_id | 1 storage, 2 hub, 3 light, 4 soil (process roles, separate from `gt_sensor_id`) |
  | 4 | 4 | pid | the sender's `getpid()` |
  | 8 | 4 | progress | a work count, for the logs: light / soil readings taken, hub messages accepted, storage records committed |
  | 12 | 4 | stall_ms | ms since the child's background worker last finished a pass; 0 for a child with one thread |

- **The supervisor accepts a beat only from the child's current PID.** A beat with a bad magic, version, type, length or `child_id`, or with an old PID (a killed child's last beat still in the buffer), is dropped and logged as `heartbeat_bad` WARN with a `reason=`. Trusting `pid` from the payload is fine: every sender is a local process the supervisor started.
- **Hang rule: beats, then `stall_ms`** (decided 2026-12-01). Light, soil and the hub each do all their work on one thread and send the beat from that same loop, so a stuck loop stops the beats and the 5 s timeout catches it (`heartbeat_timeout`). Storage is the only process with two threads. Its rx thread sends the beat (PF-10), and `stall_ms` says how long the flush thread has gone without finishing a pass (normally ≤ 1 s). Over 30 s means a stalled `fsync()` or a deadlocked flush thread, and the supervisor treats it as a hang (`heartbeat_stalled`). **Rejected:** "the progress counter stopped advancing", DESIGN.md's first wording. Soil's counter moves once a minute, and storage's committed count legitimately stands still whenever the hub is quiet, so that rule either kills healthy children or needs a different window per child. `progress` stays in the beat because it's useful in `heartbeat_timeout`, `heartbeat_stalled` and `child_exit` lines.
- **PF-10 confirmed (2026-12-01, Lily):** storage's beat comes from the rx thread. `gt_storage_serve`'s `poll()` gets a 1000 ms timeout, and `gt_storage_stats` gains the time of the flush thread's last finished pass, for `stall_ms`. Storage's 120 s clock wait (PF-20) also beats once a second, so a storage waiting for the clock isn't mistaken for a hung one.
- **The heartbeat client makes its own socket calls** (decided 2026-12-01, step E6), in `src/common/heartbeat_client.c`, instead of going through `ipc_sock.c`'s seam. PF-16 put client sockets behind that seam so SEQPACKET connect, reconnect and ring logic could be tested against a fake; a beat has none of that (no connection, no buffer, no backoff), so, as PF-16 already allows for servers, it is tested over a real socket in `/tmp` (HBC).
- **Children learn the address from `GT_SUP_SOCK`.** The supervisor sets this environment variable for each child. With it unset (a process started by hand on the Pi, as in every run so far), the child sends no beats and behaves exactly as today.
- **A child's beat failures are logged once per spell:** `heartbeat_send_error errno=N` (WARN) on the first failed `sendto()`, then `heartbeat_reconnect` (INFO) on the next one that succeeds. Beat failures never stop or slow the child's real work.
- **Every child's loop wakes at least once a second,** so it can beat on time. That means the hub's and storage's `poll()` timeouts become ≤ 1000 ms, and the soil process sleeps in ≤ 1 s steps between its 60 s samples. These are E7's changes.
- **The supervisor is one thread with one `poll()` loop** (DESIGN.md's diagram). It watches three descriptors: `sup.sock`, a SIGCHLD self-pipe and a stop self-pipe (SIGTERM / SIGINT). The loop runs at least every 100 ms, so timers fire on time, and each pass pings the systemd watchdog. **Self-pipe, not `signalfd`:** `hub_main.c` already uses the self-pipe pattern, and it behaves the same in WSL and on the Pi. On a SIGCHLD byte, the loop reaps with `waitpid(-1, WNOHANG)` until no child is left to reap (DESIGN.md: signals merge).
- **Start order:** fork storage, then the hub, then light, then soil. Each one starts when the one before it sends its first beat, or 5 s after its fork, whichever comes first. Every process already tolerates a missing peer, so the order only makes start-up quieter.
- **Restarts touch only the failed child.** Any exit or kill counts as one failure. The next start waits `min(1000 × 2^(failures − 1), 30000)` ms, logged as `child_backoff delay_ms=`. 60 s of accepted beats resets failures to 0. At 10 failures, `child_degraded` is logged once and the wait becomes 5 min. An exit status of 127 (exec failed) or an exit within 1 s of fork also logs `child_start_failed`. A SIGKILL the supervisor didn't send logs `child_exit signal=9 cause=external` (the OOM killer).
- **Hung children get SIGKILL straight away** (DESIGN.md *Hub* row: "SIGKILL first if hung"). A child still not reaped 5 s after SIGKILL logs `child_unkillable` every 5 s, and no replacement starts until it is reaped.
- **Shutdown runs in reverse order:** soil, light, hub, storage. Each gets SIGTERM, and the supervisor waits for it to exit (SIGKILL after 5 s, `child_kill_forced`) before stopping the next. So the hub drains its queue into a storage that is still running, and storage stops last and flushes everything. The worst case is 20 s, so systemd's stop timeout must allow 30 s (E9).
- **The supervisor creates the run directory,** given as an argument (normally `/run/plantpi`, mode 0755), and logs `rundir_created` if it had to. It takes `gt_listen_lock("<rundir>/sup.sock")`, so a second supervisor exits with `already running`, then binds `sup.sock` itself (servers call the socket API directly, PF-16). `gt_listen_bind` is for `SOCK_SEQPACKET` only and stays unchanged.
- **Testable without processes:** `now_ms` is passed in. Starting, killing and reaping go through a small `gt_sup_proc_ops` seam (spawn, kill, reap), so start order, backoff and hang handling are tested against a fake. Beats are handed in as decoded structs (`gt_sup_beat`), so those tests need no socket. Only the real process ops are tested with real `fork()`s (SRP), and only `supervisor_main.c` touches `sup.sock`. `include/supervisor/supervisor.h` keeps its shape (create / add_child / step / destroy) and gains the ops argument and `gt_sup_beat`.
- **The child sets `PR_SET_PDEATHSIG` (SIGTERM) between `fork` and `exec`,** as DESIGN.md's *Supervisor itself crashes* row asks, so no child outlives a supervisor killed outside systemd.
- **Deferred to E9:** storage's low `oom_score_adj` (a negative value needs root, so it goes in the systemd unit, not the code).
- **Test ID prefixes:** `HBE` heartbeat encode, `HBD` heartbeat decode, `SBO` supervisor backoff, `SDL` supervisor deadline (timeout and stall), `SST` supervisor start order, `SRS` supervisor restarts, `SDN` supervisor shutdown, `SRP` supervisor reap (real fork), `HBC` heartbeat client, `SLG` supervisor log wording. Step E7 added `HRX-07`, `SSV-08` and `FTK-13` to existing files.
- **A shutdown exit is logged at INFO with `cause=shutdown`** (decided 2026-12-02, step E8), so a clean end of a soak logs no WARN `child_exit` and the soak target "0 `child_exit` in an undisturbed soak" counts only real failures. An EXIT during shutdown is the only one whose restart wait is 0.

## Steps (Mechanism E)
| Step | What | Tests |
|---|---|---|
| E0 | These decisions (docs only) | — |
| E1 | `include/common/heartbeat.h`: `gt_hb` + encode / decode | `test_hb_encode.c` (HBE), `test_hb_decode.c` (HBD) |
| E2 | Backoff and degraded policy | `test_sup_backoff.c` (SBO) |
| E3 | Heartbeat deadline: timeout, stall, PID check | `test_sup_deadline.c` (SDL) |
| E4 | Supervisor object, `gt_sup_proc_ops` seam + `tests/fake_proc.h`, `gt_sup_add_child`, start order | `test_sup_start.c` (SST) |
| E4b | Through the fake ops: exits, kills on TIMEOUT / STALLED, restarts with backoff, the 60 s failure reset, `child_unkillable` (split from E4, 2026-12-01) | `test_sup_restart.c` (SRS) |
| E4c | Through the fake ops: shutdown in reverse order (SIGTERM, SIGKILL after 5 s), no restarts or failures while stopping; also DEGRADED after 10 spawn errors (SRS-12) | `test_sup_shutdown.c` (SDN) |
| E5 | Real process ops: fork / exec, PDEATHSIG, kill, reap | `test_sup_reap.c` (SRP) |
| E6 | Heartbeat client: 1 Hz `sendto`, never blocks, `GT_SUP_SOCK` unset = off | `test_hb_client.c` (HBC) |
| E7 | Beats wired into `hub_main`, `light_sensor_main`, `soil_sensor_main`, `storage_main` (rx thread + clock wait); poll / sleep ≤ 1 s | existing tests stay green |
| E8 | `src/supervisor/supervisor_main.c` + `make supervisor`; event → log line wording in `src/supervisor/supervisor_log.c`. WSL end-to-end run (kill -9 hub, kill -STOP storage, SIGTERM shutdown) passed 2026-12-02 | `test_sup_log.c` (SLG) |
| E9 | `tools/green-thumb.service` (`Type=notify`, `Restart=always`, `WatchdogSec=10`, `TimeoutStopSec=30`, `OOMScoreAdjust=-500`); READY / WATCHDOG / STOPPING to systemd from `supervisor_main` via `src/supervisor/sd_notify.c` (no libsystemd). WSL check with a stand-in NOTIFY_SOCKET passed 2026-12-02 | `test_sd_notify.c` (SNF) |
| E10 | On the Pi: a supervised run of all four children, one `kill -9` and one `SIGSTOP`; then C4. ✅ 2026-12-03: start order storage → hub → light → soil; hub `kill -9` → `cause=external`, restart 1.0 s later, seq resumed at 213; storage `SIGSTOP` → `heartbeat_timeout` → restart, `recovery_gap` covering 311–328 (18 readings uncommitted at the kill); `log_verify --sent 0..779` PASS, `lost=0`, over 2 segments. Found and fixed: `KillMode=mixed` (the default `control-group` SIGTERMed every child at once, skipping the ordered stop); `soil_stop` now logs `counter=` (SLN) | — |
| C4 | On the Pi under the service, the full fault-isolation campaign (SoakTargets.md C4): 4 × 50 `kill -9`, 4 × 20 `SIGSTOP`, 4 restart storms, 5 disconnect runs, at `eeb7161` | ◐ 2026-12-07: 16/17 runs with 0 failed checks. 280/280 detected, restarted and contained; restart p99 ≤ 1612 ms; hang detection ≤ 5064 ms; peer reconnect ≤ 992 ms; 17/17 `log_verify` PASS `lost=0`. ❌ light reconnect 2001 ms after a 90 s hold (target ≤ 2000). See *C4 fault-isolation evaluation* |
| C6 | On the Pi under the service, SoakTargets.md C6 runs (2026-12-05): undisturbed runs and one hang and one kill | ✅ Every start in order storage → hub → light → soil, `child_ready` at 2–4 ms (storage, light), about 100 ms (hub) and about 515 ms (soil: its 500 ms seesaw reset). Undisturbed runs (S1, S2a–c): 0 restarts, every exit `cause=shutdown`. **S2d** hub `SIGSTOP`: `heartbeat_timeout child=hub progress=373` → `signal=9 cause=supervisor` → new hub 1.0 s later, ready in 104 ms. **S2e** storage `kill -9`: `cause=external` → new storage 1.0 s later, ready in 3 ms. Ordered stop every time (soil, light, hub, storage). ☐ S3 (one `kill -9` per child, then a service restart) |

### Install on the Pi (step E9)
Run from the repo directory on the Pi, as the user the service should run as (it must be in group `i2c`; `light_probe` working shows it is).
1. Build: `make supervisor`
2. Install the unit: `tools/install-service.sh`. It fills `@REPO@` and `@USER@` itself, checks the unit (no placeholder left, `supervisor_main` built, `KillMode=mixed`, user in group `i2c`) before touching `/etc/systemd/system`, then runs `daemon-reload` and prints the `User` and `KillMode` systemd now uses. It never starts the service. `--check` runs the checks only. Rerun it after any change to `tools/green-thumb.service`: systemd reads its own copy, not the repo's (added 2026-12-03, after the hand-typed `sed | tee` line lost its `$` signs and once emptied the installed unit).
3. Start it, and start it at every boot: `sudo systemctl enable --now green-thumb`
4. Check it: `systemctl status green-thumb` (should say `active (running)` once READY=1 arrives) and `journalctl -u green-thumb -f` (every process's log lines; Ctrl-C to leave)
5. Stop it (ordered shutdown, storage last): `sudo systemctl stop green-thumb`. `sudo systemctl disable green-thumb` stops it starting at boot.

Hand-run tests with `hub_main`, `storage_main` etc. must not run while the service does: the locks make a second copy exit with "already running" (`/run/plantpi` belongs to the service).

`/run/plantpi/hub.state` (56 bytes) appears once the hub has had a message. It's expected, and safe to delete while the service is stopped. The supervisor deletes it at every start anyway (`hub_state_cleared`).

### Hub state across a hub restart (step 2, 2026-12-04)
SoakTargets.md path 3: messages a sensor already handed to the kernel die with a killed hub's socket, and a new hub used to start with no counters, so it couldn't see the hole.
- **What's saved:** after every accepted message the hub writes `<run>/hub.state` (`include/hub/hub_state.h`). The file is 56 bytes:
  - magic `0xA9`, version 1;
  - for light and soil: known, expected counter, has_data, last DATA read time, last receive time;
  - a CRC-32.

  It goes to `hub.state.tmp` and is renamed over the old file, so it's always whole. There's no fsync, because the file is on tmpfs. A failed write logs `hub_state_write_error` once and costs no data.
- **Loading it:** `hub_main HUB_SOCK STORAGE_SOCK [STATE_PATH]` loads the file at start and logs one of these:
  - `hub_state_loaded light_expected=N soil_expected=M`;
  - `hub_state_invalid`;
  - `hub_state_read_error`;
  - nothing, if there was no file.

  Each known sensor's first message is then judged against the saved counter on a new connection:
  - a jump gives `sensor_seq_gap` and a stored GAP (PF-26);
  - a counter that went back gives `sensor_restart`.
- **Scope:** the supervisor passes `<run>/hub.state` and deletes any old copy right after taking its lock (`hub_state_cleared`, or `hub_state_clear_error`, which doesn't stop start-up). Only a hub restarted within one supervisor run carries on. A fresh start, or a reboot that wipes `/run`, behaves as before.
- **Tests:** HSE-01–03, HSF-01–04, HAC-23–27, HRD-08–09, SUO-08, SUS-07–08.
- **Seen in WSL (2026-12-05 UTC):** under `supervisor_main -x light -x soil` with a fake light sensor:
  1. A stale file was cleared at start.
  2. Light sent 0–4, then the hub was killed with `kill -9`. The supervisor restarted it 1 s later.
  3. The new hub logged `hub_state_loaded light_expected=5`. Light then sent 8–9, and the hub logged `sensor_seq_gap expected=5 got=8`.
  4. `log_verify --sent 0..7` gave PASS with `data=7 gaps=1 gap_readings=3`.
- **Seen on the Pi (2026-12-05), twice under the service:**
  - Lily's check (SoakTargets path 3): a hub `SIGSTOP` was killed at `heartbeat_timeout`. The new hub logged `hub_state_loaded light_expected=1025 soil_expected=18` and `sensor_seq_gap … expected=1025 got=1030`, and a GAP of 5 was stored; `log_verify --sent 0..2512` PASS.
  - C6 S2d: the same steps gave `hub_state_loaded light_expected=366 soil_expected=7` and `sensor_seq_gap … expected=366 got=371`, a stored GAP of 5, and light `counter=1213` = 1208 DATA + 5. `log_verify --sent 0..1229` PASS `lost=0`. Both times the frozen hub was holding 5 light readings, about the 5 s until `heartbeat_timeout`.

**Decided with E9 (2026-12-02):** `OOMScoreAdjust=-500` for the whole service rather than storage alone (DESIGN.md's wording). Lowering one child's `oom_score_adj` needs root; the service runs as a normal user.

### Soak monitor (SoakTargets L5)
`tools/soak_monitor.sh [-i SECONDS] [--once] OUT_CSV [LOG_DIR]` appends one CSV line every 60 s for `soak_report.sh` to read. Each line holds the time (UTC, epoch, uptime), `clk_tck`, NTP sync (O4), the service's state, SoC temperature and `get_throttled` flags, free disk space (O5), the log's size, segment count and newest segment, then for each of `sup`, `storage`, `hub`, `light` and `soil` its PID, cumulative utime/stime ticks, VmRSS and VmHWM. Values are raw, with no rates or pass/fail; a value it can't read is left empty. A new PID means the process restarted. Since 2026-12-08 a `notify` group (`plant_notify`) follows `soil` at the end of each line (empty without `-N`), so a CSV begun earlier needs a new file. CPU % over any span is Δ(utime + stime) / `clk_tck` / Δ`uptime_s`.
- The CSV must not go in `/var/lib/plantpi` (storage scans that directory; the script refuses). A restarted monitor appends to the same file without writing the header again.
- Start (detached, so it survives the SSH session closing): `mkdir -p ~/soak` then `setsid nohup ~/The-Green-Thumb/tools/soak_monitor.sh ~/soak/monitor.csv > ~/soak/monitor.out 2>&1 < /dev/null &`
- Check: `tail -n 3 ~/soak/monitor.csv`. Errors, if any, go to `~/soak/monitor.out`.
- Stop: `pkill -f soak_monitor.sh`
- `--once` writes one line and exits; `-i 10` is for short checks. It doesn't restart after a reboot (a reboot mid-soak is already a failure).
- Checked in WSL 2026-12-04 (M1, M2): 37 columns on every line; against a running `supervisor_main`, the five PIDs match `child_start`, and a hub `kill -9` shows as a new `hub_pid` with the other four unchanged. **✅ On the Pi (2026-12-05, SoakTargets L5):** `-i 10` for about 25 min under the service: `temp_c` 41–43, `throttled=0x0`, `service=active`, `ntp_sync=yes`; 80 lines in 13.5 min with none missing across an SSH close and reconnect. It first failed with `Permission denied`, because git had no executable bit for the script (fixed in PR #162).

### C4 fault-isolation evaluation (2026-12-07, Lucas)
This is the full campaign from SoakTargets.md C4 and DESIGN.md's *Fault isolation and restart (Mechanism E)* evaluation rows. It comprised 17 runs on one commit:
- 200 crashes (`kill -9`);
- 80 hangs (`SIGSTOP`);
- 4 restart storms;
- 21 socket cuts.

**Result:** 16/17 runs had 0 failed checks. One check failed: in `disconnect light 3 --hold 90`, reconnect took 2001 ms against the ≤ 2000 ms target (see *Failed check* below). Every run's `log_verify` gave PASS with `corrupt_files=0` and `lost=0`.

**Setup:**
- **Commit:** `eeb7161` (merge of PR #189, auto-socket), recorded in `commit.txt`.
- **Pi:** `greenthumb`, Linux 6.18.65+rpt-rpi-v8 aarch64 (Debian, `pi.txt`).
- **Build and install:** `make supervisor log_verify log_dump fault_shim`, then `tools/install-service.sh`.
- **Script settings:** all defaults (injections 65–90 s apart, `STORM_FAIL=exit`, `BACKOFF_TOL_MS=1000`).
- **Run times:** all runs were on 2026-12-07, about 13:15–21:40 local time, one after another.
- **Log start:** kill and stop runs ran against the `green-thumb` service, each on an empty `/var/lib/plantpi` (the script moved the previous log aside). Storm and disconnect runs used their own supervisor on scratch directories.
- **Raw output:** each run's stdout (`*.txt`) plus the CSV of every passing run. They are in `~/c4-evaluation/{kill,stop,storm,disconnect}/` on the Pi and in a copy in `../c4-evaluation/`, next to the repo.
- **Older files in that folder, not part of this evaluation:**
  - `storm/*-20261207-0100*` and `*-0110*` CSVs: the morning storm runs.
  - `disconnect/*-5.txt`, `*-3.txt`, `*-3-hold*.txt` and the `12xxxx` CSVs: the earlier disconnect runs. Their outputs begin with "Unit green-thumb.service not loaded".
  - `disconnect/…-hub-20261207-115220.csv`: the WSL `--local` run, byte-identical to the copy in the repo root.

**Reproduce** (from `~/The-Green-Thumb` on the Pi, at `eeb7161`, one run at a time):
```
tools/child_faults.sh kill  light|soil|hub|storage 50
tools/child_faults.sh stop  light|soil|hub|storage 20
tools/child_faults.sh storm soil|hub|light|storage 600
tools/child_faults.sh disconnect light 5
tools/child_faults.sh disconnect soil 3
tools/child_faults.sh disconnect hub 5
tools/child_faults.sh disconnect hub 3 --hold 30
tools/child_faults.sh disconnect light 3 --hold 90
```

#### Crash and hang: latency and containment
All 280 injections were detected and restarted. In every one, only the target's PID changed (`contained=1`), and no other child logged `child_exit`. Latency columns are p50 / p99 / max in ms.

| Run | n | Detected | Detection | Restart (to `child_ready`) | fork → ready | Peer reconnect |
|---|---|---|---|---|---|---|
| kill light | 50 | 50/50 | exit 0 / 1 / 1 | 1013 / 1101 / 1101 | 2 / 3 / 3 | (`sensor_restart` counted) |
| kill soil | 50 | 50/50 | exit 0 / 1 / 1 | 1553 / 1612 / 1612 | 513 / 517 / 517 | (`sensor_restart` counted) |
| kill hub | 50 | 50/50 | exit 0 / 1 / 1 | 1103 / 1104 / 1104 | 102 / 102 / 102 | light 699 / 829 / 829 |
| kill storage | 50 | 50/50 | exit 0 / 1 / 1 | 1043 / 1097 / 1097 | 2 / 3 / 3 | hub 699 / 867 / 867 |
| stop light | 20 | 20/20 | timeout 4639 / 4805 / 4805 | 1004 / 1005 / 1005 after timeout | 3 / 4 / 4 | — |
| stop soil | 20 | 20/20 | timeout 4572 / 4725 / 4725 | 1517 / 1614 / 1614 after timeout | 516 / 519 / 519 | — |
| stop hub | 20 | 20/20 | timeout 4463 / 5030 / 5030 | 1104 / 1105 / 1105 after timeout | 103 / 104 / 104 | light 566 / 992 / 992 |
| stop storage | 20 | 20/20 | timeout 4108 / 5064 / 5064 | 1003 / 1103 / 1103 after timeout | 3 / 4 / 4 | hub 601 / 701 / 701 |

- **Restart time breakdown:** the 1 s backoff, plus the child's start-up. Soil's 500 ms seesaw reset is why it is the slowest.
- **Hang detection range:** 4.0–5.1 s, not a fixed 5 s. The supervisor's 5 s clock runs from the last beat before the `SIGSTOP`, which came up to 1 s before it, and the loop polls every 100 ms.
- **Peer reconnect** is timed from the new `child_start`, so it is an upper bound.

#### Data integrity
Every run's `log_verify --sent 0..last_seq` gave PASS with `corrupt_files=0`, `lost=0` and `dropped=0`. For each sensor that wasn't the target, its `*_stop counter=` equals its DATA + GAP readings.

| Run | Records (seqs) | GAPs / readings | Counter check |
|---|---|---|---|
| kill light | 4014 | 0 | soil 67 = 67 |
| kill soil | 4358 | 1 / 1 (soil, see *Open items*) | light 4256 = 4256 |
| kill hub | 4221 | 0 | light 4151 = 4151, soil 70 = 70 |
| kill storage | 4127 | 50 / 937 (`all`, one `recovery_gap` per kill) | light 4059 + soil 68 = 3136 + 54 + 937 |
| stop light | 1673 | 0 | soil 30 = 30 |
| stop soil | 1809 | 0 | light 1767 = 1767 |
| stop hub | 1695 | 20 / 90 (light, one per hang) | light 1736 = 1736, soil 29 = 29 |
| stop storage | 1716 | 20 / 383 (`all`, one `recovery_gap` per hang) | light 1687 + soil 29 = 1309 + 24 + 383 |

- **Hub kills (DESIGN.md *Readings survive a hub restart*):** 0 GAPs and 0 lost readings across 50 kills.
- **Hub hangs:** each hang cost about 4.5 light readings (90 over 20 hangs), stored as GAPs through `hub.state`. These are the readings already in the frozen hub's socket when it was killed. This is the same mechanism as C6 S2d, and the loss is never silent.
- **Storage kills and hangs:** each kill and each hang left exactly one `recovery_gap`, averaging 18.7 readings per kill and 19.2 per hang (DESIGN.md: at most the unsynced batch, 64 records or 60 s). C6 S2e saw no `recovery_gap` after its single kill. Over 70 faults here, every one left one.
- **Sampling:** the cadence lines show the targets' expected disruptions: light `off_period` 50 (kill) and 20 (stop), and soil's restart readings. The sensor that wasn't the target stayed on period: `off_period=0`, light intervals 998.7–1001.3 ms, soil 59999.3–60000.8 ms.

#### Restart storm (600 s each, the target exits 1 on every start)
| Target | Starts / restarts | Gaps within policy | Worst gap overshoot | `child_degraded` | Others |
|---|---|---|---|---|---|
| soil | 11 / 10 | 11/11 | +97 ms | once, t = 151 s | unchanged; light 601 = 601, intervals 999.0–1001.0 ms |
| hub | 11 / 10 | 11/11 | +102 ms | once, t = 151 s | unchanged (data check skipped by design) |
| light | 11 / 10 | 11/11 | +65 ms | once, t = 151 s | unchanged; soil 10 = 10, intervals 59999.99–60000.08 ms |
| storage | 11 / 10 | 11/11 | +99 ms | once, t = 151 s | unchanged (data check skipped by design) |

The gaps followed 1, 2, 4, 8, 16, then 30 s four times, then 300 s, every `restart_in_ms` exactly as the policy gives. That is 10 restarts in 10 min against DESIGN.md's ≤ 25.

#### Socket disconnect
| Run | Cuts | Detected (client / peer) | Reconnect after hold, ms (max) | Data |
|---|---|---|---|---|
| light 5 | 5 | 0 / 0 ms | 1000 | 456 records, 0 GAP |
| soil 3 | 3 | 0 / 0 ms | 105 (cut 35–49 s after trigger, at soil's next send) | 439 records, 0 GAP |
| hub 5 | 5 | 0 / 0 ms | 200 | 470 records, 0 GAP, `seq_resume` each time |
| hub 3 --hold 30 | 3 | 0 / 0 ms | 1499 | 407 records, hub `refused=0`, 0 GAP |
| light 3 --hold 90 | 3 | 0 / 0 ms | **2001** (2001, 1, 2) ❌ | 507 records; light `refused=80` = 80 GAP readings in 3 GAPs; ring overflowed once per cut |

In every run, no PID changed and there were no restarts or heartbeat faults.

#### Against DESIGN.md
| DESIGN.md row | Target | Measured | |
|---|---|---|---|
| Containment | only the target's PID changes | 280/280 injections; 4 storms and 21 cuts left every other PID unchanged | ✅ |
| Crash detection and restart | 100% detected; p99 < 2 s kill → first heartbeat | 200/200; worst p99 1612 ms (soil) | ✅ |
| Hang detection | 100%; ≤ 6 s; healthy < 2 s after detection | 80/80; max 5064 ms; max 1614 ms | ✅ |
| Peer reconnect after a hub or storage kill | 100%, ≤ 2 s | 100/100 kills and 40/40 hangs reconnected; max 992 ms | ✅ |
| Readings survive a hub restart | 0 lost light or soil readings | 50 hub kills: 0 GAP, counters = stored | ✅ |
| Log integrity, and storage kills during logging | 0 corrupt records | 17/17 `log_verify` PASS, `corrupt_files=0` | ✅ |
| No restart storm | 1 → 2 → 4 … 30 s; ≤ 25 restarts in 10 min; peers healthy | 10 restarts each, every gap within policy | ✅ |
| Visible failures | 100% produce a process-specific event | every injection matched by PID: `child_exit` (kill), `heartbeat_timeout` (stop), `ipc_disconnect` / `storage_unreachable` plus the peer's end (cut) | ✅ |
| Reconnect after a socket cut (client backoff cap) | ≤ 2000 ms | max 2001 ms (light, 90 s hold) | ❌ |

#### Failed check: light reconnect 2001 ms after a 90 s hold
- **Missing CSV:** the script copies its CSV next to the repo only on a pass, so this run produced no CSV. It kept its work directory instead, `/tmp/gt-child-faults-1QO2iY` on the Pi, which holds `disconnects.csv`, `shim.log` and the run's logs.
- **What happened:**
  - Cut #1 reconnected 2001 ms after the hold ended. Cuts #2 and #3 reconnected 1 and 2 ms after.
  - Containment, detection, data and accounting all passed: `lost=0`, and `refused=80` equals the GAP readings.
  - The earlier run of the same test gave 1002, 1 and 2 ms.
- **Cause (code reading):**
  - The light client attempts a connect only from `gt_light_loop_tick`, which runs once per 1 s sampling tick (`src/light/light_loop.c:270-281`).
  - By the end of a 90 s hold its backoff has reached the 2000 ms cap (`GT_IPC_BACKOFF_MAX_MS`, `include/common/ipc.h:84`). Each refused attempt sets `next_attempt_ms = now_ms + 2000` (`src/common/ipc_client.c:81`).
  - So attempts fall on every second tick. If the tick nearest the end of the hold comes just before it (the shim measures the hold on `CLOCK_MONOTONIC`, `sock_fault_shim.c:243`), the next attempt is about 2000 ms later.
  - The extra 1 ms is the difference between the two tick times, cut and reconnect, each stamped in µs.
  - #2 and #3 fell on the other side of the boundary: their tick came 1–2 ms after the hold ended.
- **Not yet confirmed:** `try_connect` skips an attempt when `now_ms < next_attempt_ms` (`ipc_client.c:98`). A tick that reads the clock 1 ms earlier than the one that set `next_attempt_ms` would therefore wait one more tick, 3 s in all. That would allow a reconnect of up to about 3000 ms. This run doesn't show one, and `shim.log` only logs the first refused connect per hold, so it can't confirm or rule this out.
- **Status:** open. Nothing was changed in code, tests or thresholds. See *Open items*.

#### Open items (C4)
1. **Decide on the light reconnect result** (the failed check above). Copy `/tmp/gt-child-faults-1QO2iY` off the Pi before a reboot can clear `/tmp`.
2. **The soil GAP of 1 in `kill soil 50`:** soil's cadence line shows `skipped=1`, so the GAP is soil's own skip GAP (PF-24: a failed read, offline, or an overrun), not a hub GAP. Soil was the target, so the script doesn't check it. To find the cause, look in the run's log (moved aside to `/var/lib/plantpi.before-20261207-153635` when the hub run started) and in the journal from 14:25–15:36 for soil's `i2c_*`, `sensor_*` or `sample_overrun` lines.
3. **DESIGN.md rows `child_faults.sh` doesn't run:**
   - *Collection continues while a peer is down*: storage killed or `SIGSTOP`ped for 60 s. `stop` mode is detected and killed at about 5 s, so it isn't a 60 s freeze.
   - *Cold start*: 20 power pulls.
   - *Protocol fuzz*: 10,000 messages.
   - C6 S3.

## SMS notifications and watering detection (`plant_notify`)

### Goal
Text the plant's carer when the plant needs something, when it is watered, and when things are back to normal, without ever disturbing the sensor pipeline. Until now the alerts existed only in `plant_analyze`, run by hand on a stored log.

`plant_notify` is a fifth supervised child (`GT_CHILD_NOTIFY`, started with `supervisor_main -N DIR`). Every 60 s it reads the log's new records (read only) and feeds them to two pure engines:
- the existing analysis engine (`analysis.c`);
- a new watering detector (`watering_detect.c`).

What they find goes through a notification policy into a saved outbox, which sends one text at a time through Twilio, using a `curl` child process.

### Decisions (SMS)
| Question | Decision | Why |
|---|---|---|
| Provider | Twilio, REST `Messages.json` | Verified trial numbers make a real end-to-end test free |
| HTTPS client | The `curl` program in a child process (`curl -K -`), not libcurl | No new library to link. The child can be killed at any moment, so a hung network can never stall the notifier's loop or its heartbeat |
| Secrets | `/etc/green-thumb/sms.conf` (root, 600), handed to the service by systemd `LoadCredential=sms:` and read from `CREDENTIALS_DIRECTORY/sms` | Never in the repo, argv or a log. The token reaches curl on its standard input (the `-K -` options); phone numbers are logged masked (`***1234`) |
| Process | One new child for analysis, detection and sending; it starts last and stops first | It only reads what the others store. A crash or hang in it restarts only it (Mechanism E) |
| Log access | `gt_file_ops_linux_readonly`: opens with `O_RDONLY`; create, rename and delete are refused | It can never change the log (Mechanism D) |
| Its own state | `/var/lib/plantpi-notify/notify.state`, 1132 B with a CRC, written to a temp file, fsynced and renamed, then the directory fsynced | Survives restarts and power cuts; separate from the log |
| At most once | A text is saved as "in flight" before curl starts. A text still in flight at the next start is logged `sms_uncertain` and dropped | A crash mid-send may lose a text but never sends it twice |
| Restart | Re-read the newest 4 days (the too-wet rule needs 48 h of history). Records up to the saved cursor are *replay*: they rebuild the engines' state but are never texted. On a first run (no state) everything already in the log is replay | A restart never repeats or back-fills texts |
| Missing settings | Log `notify_config_missing` once and keep running. Texts queue and fail to start, so they wait up to 24 h for a restart with good settings | No restart storm, and no texts lost to a typo fixed within the day |
| Network | No `After=network-online.target`. Each send runs curl with `connect-timeout 10` and `max-time 20`, and is killed at 25 s. Retries after 1, 5, 15 and 60 min, then hourly; given up after 24 h (`sms_gave_up`) | The sensors never wait for Wi-Fi; a dead network only delays texts |

### What gets texted
| Text (exact start) | When | Guard |
|---|---|---|
| "the soil is dry (reading R, dry below D). Time to water your plant." | engine `soil_dry` | once per crossing; 6 h cooldown per kind |
| "the soil has stayed too wet for over 48 h …" | engine `soil_overwatered` | once per crossing; 6 h cooldown |
| "your plant got too little light on DATE …" | engine `low_light` | at most once per UTC day. `analysis_insufficient_data` is logged, never texted |
| "watering detected (moisture A -> B)." (plus "The soil is back in the recommended range." when it ended a dry spell) | detector WATERED | one per watering session (2 h lockout). A dry clear within 10 min is folded into this text |
| "soil moisture is back in the recommended range" / "the soil is no longer too wet" | `soil_dry_cleared` / `soil_overwatered_cleared` | only if the problem text was sent; if the problem text was still queued, both are dropped (`superseded`) |
| "the light/soil sensor has sent no data for N min. Check its cable." / "… is sending data again." | engine `sensor_offline` held for 10 min of log time / `sensor_online` | a shorter blip is `debounce`; recovery only after a sent offline text |
| "no new readings stored for 10 min …" / "readings are being stored again." | no new record for 10 min of monotonic time (a dead hub or storage) | once per silence |
| "test message. Plant alerts by SMS are working." | `plant_notify -t` | — |

Every text starts "Green Thumb: " and is ASCII, at most 160 characters. A plant-care alert more than 2 h older than the wall clock (found after a long notifier outage) is `stale` and not texted.

Watering detection (`include/analysis/watering_detect.h`):
- **Baseline:** the median of the last 5 soil readings with no GAP between them.
- **Candidate:** a reading at least 30% of the dry..wet span above the baseline.
- **Confirm:** the next 3 readings stay at or above that threshold. The event is raised on the last of them, about 4 min after the pour at 1 reading/min.
- **Not waterings:** a spike that falls back is dropped. A soil GAP, or a GAP for all sensors, empties the baseline, so a rise across missing data is never a watering.
- **Offline view:** `plant_analyze` prints the same events as `WATERED` lines.

### Code map and steps
| Step | What | Tests |
|---|---|---|
| N1 | Watering detector, `src/analysis/watering_detect.c`; `WATERED` lines in `plant_analyze` | AWI-01–04, AWD-01–07, AWS-01–05, AWG-01–05, AWL-01–04 |
| N2 | Log tail over `gt_file_ops`, `src/notify/log_tail.c`: whole records only, partial tail waits, bad record skipped (after 3 passes at the tail), truncation rewinds, lost segment skipped, never feeds a seq twice | NTR-01–07, NTP-01–05, NTO-01–05, NTT-01–05 |
| N3 | Texts and policy: `notify_msg.c`, `notify_policy.c` | NMS-01–07, NDD-01–07, NCD-01–04, NOF-01–06, NSL-01–05, NPS-01–06, NRC-01–08 |
| N4 | Outbox and saved state: `notify_outbox.c`, `notify_state.c` | NOB-01–07, NRT-01–05, NSC-01–07, NSF-01–08 |
| N5 | Transport: `sms_config.c`, `sms_curl.c`, `sms_spawn.c` | SCF-01–08, SCA-01–05, SCL-01–04, SSP-01–07 |
| N6 | Read-only log layer (`storage_file.c`), `sms_transport.c`, the work loop `notify_runner.c`, the process `plant_notify_main.c` | SLB-11, STR-01–04, NRN-01–08, NRS-01–06 |
| N7 | Fifth supervised child, `-N`, unit file, `install-service.sh`, `child_faults.sh` and `soak_monitor.sh` | SST-11, SDN-08, SUO-09, SRS-13 (now all five), SLG-02 |

All of these pass `make test`, `make asan` and `make memcheck` in WSL (151 test programs, 2026-12-08).

### Set up on the Pi
1. **Twilio:** make an account at console.twilio.com, verify your own phone number (a trial account can only text verified numbers) and get a Twilio number to send from. Note the Account SID and Auth Token from the console's front page.
2. **Settings file** (from `~/The-Green-Thumb`):
   ```
   sudo mkdir -p /etc/green-thumb
   sudo chmod 755 /etc/green-thumb
   sudo nano /etc/green-thumb/sms.conf
   sudo chown root:root /etc/green-thumb/sms.conf
   sudo chmod 600 /etc/green-thumb/sms.conf
   ```
   The file holds four lines (format in `include/notify/sms_config.h`):
   ```
   TWILIO_ACCOUNT_SID=AC...
   TWILIO_AUTH_TOKEN=...
   TWILIO_FROM=+1...
   NOTIFY_TO=+1...
   ```
3. **Test text:** `make supervisor`, then `sudo ./build/plant_notify -t -c /etc/green-thumb/sms.conf`. It exits 0 and logs `sms_sent … http=201` when Twilio took the message. A 401 means a wrong SID or token. `sudo` is only needed because the file is root's; the service itself never runs as root.
4. **Install:** `tools/install-service.sh`. It checks `build/plant_notify` exists and that the file is `root 600`. Without the file it warns and installs without `LoadCredential=`, and the notifier then only logs. Then `sudo systemctl restart green-thumb`.
5. **Check:** `sudo journalctl -u green-thumb --no-pager -n 40` shows `child_ready child=notify`, `notify_config_loaded to=***NNNN` and `notify_start`. Its texts and decisions are the `plant_notify` lines: `notify_queued`, `notify_suppressed reason=…`, `sms_attempt`, `sms_sent`, `sms_failed`.

To try it without texting anyone: `./build/plant_notify -n LOG_DIR STATE_DIR` logs each text as `sms_dry_run`. `./build/plant_notify -n -r LOG_DIR` replays a recorded log from its start, with record times as "now", and logs what it would have sent.

### Seen in WSL (2026-12-08)
- **Supervisor run:** `supervisor_main -N` started storage → hub → light → soil → notify, each `child_ready`. With no settings file the notifier logged `notify_config_missing` and ran on. SIGTERM stopped notify → soil → light → hub → storage, every exit `cause=shutdown`.
- **Kill campaign:** `child_faults.sh kill notify 1 --local` gave 0 failed checks: kill → `child_ready` 1065 ms, contained, `log_verify` PASS `lost=0`.

### Evaluation on the Pi (not run yet)
| # | Check | How | Target | Result |
|---|---|---|---|---|
| P1 | Real test text | `sudo ./build/plant_notify -t -c /etc/green-thumb/sms.conf` | text arrives; exit 0; `http=201` | ☐ |
| P2 | Real watering | Service running with settings; water the dry pot | one "watering detected" text within about 5 min of the pour; one `watering_detected` line | ☐ |
| P3 | Restart does not resend | After a sent text: `sudo systemctl restart green-thumb`, and separately `sudo kill -9` the `plant_notify` PID | no second text; `notify_replay_done` after each start | ☐ |
| P4 | Network failure is isolated | Unplug the network (or block api.twilio.com) while a text is due, for 10 min, then restore it | `sms_failed` and retries, then one `sms_sent`; no `sensor_timeout`; `log_verify --sent 0..B` PASS `lost=0` | ☐ |
| P5 | Fault isolation | `tools/child_faults.sh kill notify 20` and `tools/child_faults.sh stop notify 10` | 0 failed checks; only the notifier's PID changes | ☐ |
| P6 | Missing data | Unplug the soil sensor for 15 min | one "soil sensor has sent no data" text and one "sending data again" text; no dry or watering text | ☐ |

### Open items (SMS)
1. **The thresholds** (dry 400, wet 1200, 6000 lux-hours) are still the analysis engine's placeholders until O6 and the soak set them. The texts use whatever `plant_notify -d / -w / -l` are given; the service gives none yet.
2. **Scripted conditions on the Pi** (too wet for 48 h, low light) can't happen on demand on a real plant. The unit tests drive the real engine and detector through the policy (NDD-06, NRC-08, NRN-01). A replay on the Pi would need a synthetic-log generator, which doesn't exist yet.
