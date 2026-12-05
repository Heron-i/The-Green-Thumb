/* storage_run_log: storage_main's start and stop log lines (see
 * storage_run_log.h). Each builds a "key=value" fields string and hands
 * it to the caller's log callback. */
#include <stdio.h>

#include "storage_run_log.h"

/* Log what recovery did to one segment: segment_corrupt if it was renamed
 * to .corrupt, otherwise recovery_event with what was cut (WARN if
 * anything was). */
static void log_recovery(gt_storage_log_fn log, void *log_ctx, const char *name,
                         const gt_recover_report *report)
{
    char fields[160];
    if (report->outcome == GT_RECOVER_RENAMED) {
        snprintf(fields, sizeof fields, "segment=%s bytes=%llu", name,
                 (unsigned long long)report->bytes_removed);
        log(log_ctx, GT_LOG_ERROR, "segment_corrupt", fields);
    } else {
        snprintf(fields, sizeof fields, "segment=%s bytes_removed=%llu records_removed=%lu",
                 name, (unsigned long long)report->bytes_removed,
                 (unsigned long)report->records_removed);
        log(log_ctx, report->records_removed > 0 ? GT_LOG_WARN : GT_LOG_INFO,
            "recovery_event", fields);
    }
}

void gt_storage_log_open_info(gt_storage_log_fn log, void *log_ctx,
                              const gt_storage_open_info *info,
                              unsigned long batch_records, unsigned long batch_age_s,
                              unsigned long pending_capacity, unsigned long recover_ms)
{
    if (log == NULL) {
        return;
    }
    char fields[160];
    if (info->unclean_shutdown) {
        log(log_ctx, GT_LOG_WARN, "unclean_shutdown", NULL);
    }
    if (info->recovered) {
        log_recovery(log, log_ctx, info->recovered_name, &info->recovery);
    }
    /* Older segments the walk back for the last seq changed (PF-14). */
    for (size_t older_index = 0; older_index < info->older_count; older_index++) {
        log_recovery(log, log_ctx, info->older[older_index].name,
                     &info->older[older_index].report);
    }
    if (info->older_unlisted > 0) {
        snprintf(fields, sizeof fields, "segments=%lu", (unsigned long)info->older_unlisted);
        log(log_ctx, GT_LOG_WARN, "recovery_unlisted", fields);
    }
    if (info->has_last) {
        snprintf(fields, sizeof fields, "segment=%s created=%d last_seq=%lu batch_n=%lu batch_t_s=%lu cap=%lu"
                 " recover_ms=%lu",
                 info->active_name, info->created, (unsigned long)info->last_seq,
                 batch_records, batch_age_s, pending_capacity, recover_ms);
    } else {
        snprintf(fields, sizeof fields, "segment=%s created=%d last_seq=none batch_n=%lu batch_t_s=%lu cap=%lu"
                 " recover_ms=%lu",
                 info->active_name, info->created, batch_records, batch_age_s,
                 pending_capacity, recover_ms);
    }
    log(log_ctx, GT_LOG_INFO, "storage_start", fields);
}

void gt_storage_log_stop(gt_storage_log_fn log, void *log_ctx, const gt_storage *storage,
                         gt_status shutdown_status)
{
    if (log == NULL) {
        return;
    }
    gt_storage_stats stats;
    gt_storage_read_stats(storage, &stats);
    /* The segment and last committed seq say where the log ended (PF-14),
     * matching storage_start's fields. */
    char last_seq[16] = "none";
    if (stats.has_last_committed) {
        snprintf(last_seq, sizeof last_seq, "%lu", (unsigned long)stats.last_committed_seq);
    }
    char segment[GT_FILE_NAME_MAX] = "none";
    gt_storage_active_segment(storage, segment);
    char fields[160];
    snprintf(fields, sizeof fields, "clean=%d segment=%s last_seq=%s committed=%llu refused=%llu",
             shutdown_status == GT_OK, segment, last_seq,
             (unsigned long long)stats.committed_records, (unsigned long long)stats.refused);
    log(log_ctx, shutdown_status == GT_OK ? GT_LOG_INFO : GT_LOG_ERROR, "storage_stop", fields);
}

void gt_first_accept_init(gt_first_accept_watch *watch, const gt_storage_open_info *info)
{
    if (watch == NULL || info == NULL) {
        return;
    }
    watch->has_open_last = info->has_last;
    watch->open_last_seq = info->last_seq;
    watch->done = 0;
}

int gt_first_accept_due(gt_first_accept_watch *watch, const gt_storage_stats *stats)
{
    if (watch == NULL || stats == NULL || watch->done || !stats->has_last_accepted) {
        return 0;
    }
    if (watch->has_open_last && stats->last_accepted_seq == watch->open_last_seq) {
        return 0;   /* still only what was on disk at open */
    }
    watch->done = 1;
    return 1;
}

void gt_storage_log_first_accept(gt_storage_log_fn log, void *log_ctx,
                                 unsigned long since_start_ms, unsigned long since_scan_ms,
                                 uint32_t seq)
{
    if (log == NULL) {
        return;
    }
    char fields[96];
    snprintf(fields, sizeof fields, "since_start_ms=%lu since_scan_ms=%lu seq=%lu",
             since_start_ms, since_scan_ms, (unsigned long)seq);
    log(log_ctx, GT_LOG_INFO, "first_accept", fields);
}
