#ifndef STORAGE_CLOCK_WAIT_H
#define STORAGE_CLOCK_WAIT_H

/* storage_clock_wait: storage_main's heartbeat to the supervisor
 * (Mechanism E) and its wait for a trusted wall clock before naming the
 * first segment (PF-20). The two live together because the wait has to
 * keep beating: a supervisor must not take a 120 s clock wait for a hang. */
#include <stdint.h>

#include "heartbeat.h"
#include "storage.h"
#include "storage_server.h"

/* 2026-10-01 00:00 UTC: no correct clock can read earlier than the start
 * of this project, so an earlier reading means the Pi booted with no
 * network time and no RTC (DESIGN.md: "a timestamp earlier than the build
 * date"). */
#define GT_EARLIEST_VALID_S 1790812800u

/* How long an empty log waits for the clock before the first segment is
 * named (gt_storage_wait_for_clock, PF-20). */
#define GT_CLOCK_WAIT_MAX_S 120

/* Everything storage's heartbeat needs: the client, the storage whose
 * stats give the beat's progress and stall_ms (NULL until it has been
 * opened), and where to log heartbeat trouble. */
typedef struct {
    gt_hb_client      client;
    gt_storage       *storage;
    gt_storage_log_fn log;       /* NULL: heartbeat trouble is not logged */
    void             *log_ctx;
} gt_storage_heartbeat;

/* What a beat at now_ms reports. *progress_out is the records committed so
 * far (low 32 bits: logs only). *stall_ms_out is how long the flush thread
 * has gone without finishing a pass, capped at UINT32_MAX; 0 when storage
 * is NULL, before its first pass, or if now_ms is not after that pass. */
void gt_storage_beat_values(const gt_storage *storage, uint64_t now_ms,
                            uint32_t *progress_out, uint32_t *stall_ms_out);

/* Beat if one is due, and log a failed spell (with its errno) once and the
 * first good beat after it. pass_ctx is a gt_storage_heartbeat. Also the
 * rx loop's per-pass hook (gt_storage_serve_with_pass), so it runs on the
 * rx thread, never the flush thread (PF-10). */
void gt_storage_beat_on_pass(void *pass_ctx, uint64_t now_ms);

/* 1 if wall_s (seconds since 1970) is not before GT_EARLIEST_VALID_S. */
int gt_storage_clock_plausible(uint64_t wall_s);

/* 1 if the wall clock can be trusted for naming segments, rollover and
 * retention: it is plausible, and (Linux only) the kernel says NTP has
 * synced it. Matches gt_flusher_run's clock_synced_fn. */
int gt_storage_clock_synced(void);

/* On an empty log, wait up to GT_CLOCK_WAIT_MAX_S for the clock before open
 * names the first segment, so a Pi that booted without network time
 * doesn't start log-19700101.bin (PF-20), beating once a second meanwhile.
 * Returns at once, logging nothing, if the log holds a segment (open
 * reuses the newest, and rollover is skipped while unsynced), cannot be
 * listed, or the clock is already synced. If the clock is still unsynced
 * at the end, open goes ahead with the time it has (logged at WARN). */
void gt_storage_wait_for_clock(const char *log_dir, gt_storage_heartbeat *heartbeat);

#endif
