#ifndef STORAGE_RUN_LOG_H
#define STORAGE_RUN_LOG_H

/* storage_run_log: the log lines that open and close one run of
 * storage_main: what open found (DESIGN.md: unclean_shutdown,
 * recovery_event, segment_corrupt, storage_start) and where the log ended
 * (storage_stop). Like gt_storage_log_events, nothing here prints: every
 * line goes to the caller's gt_storage_log_fn, so tests can check them. */
#include "storage.h"
#include "storage_server.h"

/* Log what open found, then storage_start. storage_start carries the
 * active segment, the last seq on disk and the (N, T) batch settings, so a
 * run of the (N, T) experiment says which point it was (PF-11). Each
 * changed older segment is logged too (PF-14). NULL log is a no-op. */
void gt_storage_log_open_info(gt_storage_log_fn log, void *log_ctx,
                              const gt_storage_open_info *info,
                              unsigned long batch_records, unsigned long batch_age_s);

/* Log storage_stop: whether shutdown was clean, the active segment, the
 * last committed seq, and the committed and refused counts (PF-14). Call
 * after gt_storage_shutdown and before gt_storage_close, with no other
 * thread using storage. INFO when shutdown_status is GT_OK, else ERROR.
 * NULL log is a no-op. */
void gt_storage_log_stop(gt_storage_log_fn log, void *log_ctx, const gt_storage *storage,
                         gt_status shutdown_status);

#endif
