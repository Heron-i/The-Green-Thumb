/* Log names for storage's events (see storage.h, gt_storage_event).
 *
 * Purpose: one table from each GT_STORAGE_EV_* flag to the event name and
 * level DESIGN.md's failure-mode table uses, so storage_main only loops
 * over the bits it got back and logs each one. Like sensor_health.c's
 * event names, it decides nothing and does no I/O.
 *
 * Pure lookup: no files. */
#include "storage.h"

#include <stddef.h>

/* One row per flag. `reason` tells apart two events that share a name: a
 * failed write (DEGRADED) and a full buffer (QUEUE_FULL) are both
 * storage_degraded, logged with reason=write_failed or reason=queue_full;
 * it is NULL for every other event. */
static const gt_log_event_row EVENT_TABLE[] = {
    { GT_STORAGE_EV_SEQ_REJECTED,         { "seq_rejected",         GT_LOG_WARN,  NULL } },
    { GT_STORAGE_EV_RECOVERY_GAP,         { "recovery_gap",         GT_LOG_WARN,  NULL } },
    { GT_STORAGE_EV_WRITE_ERROR,          { "storage_write_error",  GT_LOG_ERROR, NULL } },
    { GT_STORAGE_EV_FSYNC_ERROR,          { "fsync_error",          GT_LOG_ERROR, NULL } },
    { GT_STORAGE_EV_DEGRADED,             { "storage_degraded",     GT_LOG_ERROR, "write_failed" } },
    { GT_STORAGE_EV_RECOVERED,            { "storage_recovered",    GT_LOG_INFO,  NULL } },
    { GT_STORAGE_EV_BACKLOG,              { "storage_backlog",      GT_LOG_WARN,  NULL } },
    { GT_STORAGE_EV_QUEUE_FULL,           { "storage_degraded",     GT_LOG_ERROR, "queue_full" } },
    { GT_STORAGE_EV_ROLLOVER,             { "segment_rollover",     GT_LOG_INFO,  NULL } },
    { GT_STORAGE_EV_SEGMENT_CREATE_ERROR, { "segment_create_error", GT_LOG_ERROR, NULL } },
    { GT_STORAGE_EV_RETENTION_SKIPPED,    { "retention_skipped",    GT_LOG_INFO,  NULL } },
    { GT_STORAGE_EV_RETENTION_ERROR,      { "retention_error",      GT_LOG_WARN,  NULL } },
    { GT_STORAGE_EV_BAD_MESSAGE,          { "ipc_bad_message",      GT_LOG_WARN,  NULL } },
};

/* The search itself is shared with the hub (gt_log.c). */
gt_status gt_storage_event_describe(unsigned flag, gt_storage_event *out)
{
    return gt_log_event_lookup(EVENT_TABLE, sizeof EVENT_TABLE / sizeof EVENT_TABLE[0],
                               flag, out);
}
