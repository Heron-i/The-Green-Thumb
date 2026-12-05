#ifndef STORAGE_RUN_LOG_H
#define STORAGE_RUN_LOG_H

/* storage_run_log: the log lines that open and close one run of
 * storage_main: what open found (DESIGN.md: unclean_shutdown,
 * recovery_event, segment_corrupt, storage_start) and where the log ended
 * (storage_stop), plus first_accept, the first record taken after start
 * (DESIGN.md Recovery time). Like gt_storage_log_events, nothing here
 * prints: every line goes to the caller's gt_storage_log_fn, so tests can
 * check them. */
#include <stdint.h>

#include "storage.h"
#include "storage_server.h"

/* Log what open found, then storage_start. storage_start carries the
 * active segment, the last seq on disk, the (N, T) batch settings, so a
 * run of the (N, T) experiment says which point it was (PF-11), the
 * pending buffer's size as cap= (storage_main -c), and recover_ms=, the
 * ms from process start until open (and its recovery) returned: DESIGN.md
 * "Storage startup and recovery scan" (SoakTargets.md C1). Each changed
 * older segment is logged too (PF-14). NULL log is a no-op. */
void gt_storage_log_open_info(gt_storage_log_fn log, void *log_ctx,
                              const gt_storage_open_info *info,
                              unsigned long batch_records, unsigned long batch_age_s,
                              unsigned long pending_capacity, unsigned long recover_ms);

/* Watches for the first record storage accepts after it starts, so
 * storage_main can log first_accept once (DESIGN.md "Time to accept new
 * data"). A struct groups the fields: what open found on disk, and
 * whether the line was already due. */
typedef struct {
    int      has_open_last;   /* open found a record on disk */
    uint32_t open_last_seq;   /* its seq, when has_open_last */
    int      done;            /* 1 once gt_first_accept_due returned 1 */
} gt_first_accept_watch;

/* Start watching, from what open reported. NULL args are a no-op. */
void gt_first_accept_init(gt_first_accept_watch *watch, const gt_storage_open_info *info);

/* 1 the first time stats show an accepted record that open didn't find
 * on disk (a newer last_accepted_seq, or any seq on an empty log); 0
 * before that, on every call after it, and for NULL args. Storage's seqs
 * only go up, so a changed seq is always a new record. */
int  gt_first_accept_due(gt_first_accept_watch *watch, const gt_storage_stats *stats);

/* Log first_accept (INFO): since_start_ms from process start,
 * since_scan_ms from the end of recovery, and the seq accepted. NULL log
 * is a no-op. */
void gt_storage_log_first_accept(gt_storage_log_fn log, void *log_ctx,
                                 unsigned long since_start_ms, unsigned long since_scan_ms,
                                 uint32_t seq);

/* Log storage_stop: whether shutdown was clean, the active segment, the
 * last committed seq, and the committed and refused counts (PF-14). Call
 * after gt_storage_shutdown and before gt_storage_close, with no other
 * thread using storage. INFO when shutdown_status is GT_OK, else ERROR.
 * NULL log is a no-op. */
void gt_storage_log_stop(gt_storage_log_fn log, void *log_ctx, const gt_storage *storage,
                         gt_status shutdown_status);

#endif
