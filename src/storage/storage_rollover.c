/* Storage rollover: the daily segment switch and retention (see
 * storage.h, gt_storage_rollover).
 *
 * Purpose: move the log forward one UTC day at a time: flush the old
 * day's records into its own segment, start today's, then delete the
 * oldest segments outside the retention window.
 *
 * Runs on the flushing thread only, like storage_flush.c, so handle,
 * active_name and committed_offset are changed here without the lock;
 * the segments_deleted counter, which the stats read, is changed under it.
 * All file access goes through the gt_file_ops seam (storage_io.h), so
 * tests run on tests/fake_file.h. */
#include "storage_internal.h"

#include <string.h>

/* Step 3 of rollover: delete segments that are both before the window
 * (older than `cutoff`, the name of the window's first day) and not among
 * the newest retention_days segments. The active segment is never one of
 * them, but it is checked anyway. A failed delete is reported and the
 * others still go. */
static void delete_old_segments(gt_storage *storage, const char *cutoff,
                                unsigned retention_days, unsigned *events)
{
    char segments[GT_FILE_LIST_MAX][GT_FILE_NAME_MAX];
    size_t segment_count = 0;
    int marker_present = 0;   /* not used here: the marker is never deleted by retention */
    if (gt_storage_list_segments(storage->ops, storage->ctx, segments, &segment_count,
                      &marker_present) != GT_OK) {
        *events |= GT_STORAGE_EV_RETENTION_ERROR;
        return;
    }
    if (segment_count <= retention_days) {
        return;   /* every segment is among the newest N */
    }

    /* Sorted oldest first, so the newest N are the last N: only
     * segments[0 .. segment_count - retention_days - 1] may go.
     * invariant: every candidate before old_index has been deleted or
     * reported */
    for (size_t old_index = 0; old_index < segment_count - retention_days; old_index++) {
        const char *name = segments[old_index];
        if (strcmp(name, cutoff) >= 0 || strcmp(name, storage->active_name) == 0) {
            continue;
        }
        if (storage->ops->unlink(storage->ctx, name) != GT_OK) {
            *events |= GT_STORAGE_EV_RETENTION_ERROR;
            continue;
        }
        pthread_mutex_lock(&storage->lock);
        storage->segments_deleted++;
        pthread_mutex_unlock(&storage->lock);
    }
}

/* Steps 1 and 2 of rollover, once the UTC day has moved past the active
 * segment's: finish the old segment, make `today` the active one, then
 * apply retention. Events are added to *events. */
static gt_status switch_segment(gt_storage *storage, const char *today, uint64_t now_us,
                                unsigned retention_days, unsigned *events)
{
    /* Records received before midnight belong in the old day's segment
     * (PF-06), so flush them there first. If this flush fails, storage
     * is degraded and the tail cut below runs as usual; the records stay
     * pending and go into the new segment. */
    unsigned flush_events = 0;
    gt_storage_flush(storage, &flush_events);
    *events |= flush_events;
    if (storage->degraded
        && (storage->ops->ftruncate(storage->ctx, storage->handle,
                                    storage->committed_offset) != GT_OK
            || storage->ops->fsync(storage->ctx, storage->handle) != GT_OK)) {
        /* A failed flush may have left torn bytes at the end of the old
         * segment. Once it stops being the newest, recovery never looks
         * at it again, so the tail must be cut now or not at all. */
        *events |= GT_STORAGE_EV_WRITE_ERROR;
        return GT_ERR_IO;
    }
    int new_handle = -1;
    if (gt_storage_create_segment(storage->ops, storage->ctx, today, now_us,
                                  &new_handle) != GT_OK) {
        *events |= GT_STORAGE_EV_SEGMENT_CREATE_ERROR;
        return GT_ERR_IO;
    }
    storage->ops->close(storage->ctx, storage->handle);
    storage->handle = new_handle;
    memcpy(storage->active_name, today, GT_FILE_NAME_MAX);
    storage->committed_offset = GT_SEG_HEADER_SZ;
    *events |= GT_STORAGE_EV_ROLLOVER;

    /* The window's first day: today minus (days - 1), never before the
     * epoch. */
    unsigned days = retention_days != 0 ? retention_days : GT_RETENTION_DAYS;
    uint64_t window_us = (uint64_t)(days - 1) * 86400u * 1000000u;
    char cutoff[GT_FILE_NAME_MAX];
    gt_segment_name(now_us > window_us ? now_us - window_us : 0, cutoff);
    delete_old_segments(storage, cutoff, days, events);
    return GT_OK;
}

/* Rollover and retention (DESIGN.md "With what retention"):
 *   1. If clock_synced is 0, do nothing and report RETENTION_SKIPPED
 *      (DESIGN.md: skip rollover and retention while the clock is
 *      unsynced; keep appending to the current segment). Storage can't
 *      tell for itself: storage_main passes what adjtimex says.
 *   2. If the UTC day of now_us is later than the active segment's, first
 *      flush every pending record into the old segment (gt_storage_flush,
 *      its events included), so a day's records stay in that day's file
 *      (PF-06). Records that arrive between midnight and this call still
 *      count as the old day's: at most one flusher period (1 s). Then
 *      create today's segment (header, fsync, fsync_dir, as in open) and
 *      make it active: ROLLOVER. If the pre-flush failed, the records stay
 *      pending and go into the new segment at the next flush. If the day is
 *      the same or earlier (the clock went back), keep the active segment.
 *      If storage is degraded (including after a failed pre-flush), the old
 *      segment may end in torn bytes, and recovery only ever repairs the
 *      newest segment, so the old one is first cut back to its committed
 *      offset and fsynced. If that cut fails, there is no rollover this
 *      time (WRITE_ERROR, GT_ERR_IO); the next call tries again.
 *   3. Only right after a rollover, delete old segments. A segment is
 *      deleted only if BOTH its date is before the window (today and the
 *      retention_days - 1 days before it) AND it is not one of the newest
 *      retention_days segments. The second rule means a clock that jumps
 *      years ahead can't wipe out the history. The active segment,
 *      .corrupt files and other non-segment files are never deleted. A
 *      failed delete adds RETENTION_ERROR and the rest go on.
 *
 * Known limitation: a Pi that boots with no network time and an empty log
 * would start writing log-19700101.bin. storage_main waits up to 120 s for
 * the clock on an empty log (gt_storage_log_empty, PF-20), so this only
 * happens with no network for that long. Such a file is outside the window
 * at once, but the newest-N rule keeps it until N newer segments exist.
 *
 * handle, active_name and committed_offset belong to the flushing thread
 * (see flush), so the switch to the new segment needs no lock: append
 * never reads them. */
gt_status gt_storage_rollover(gt_storage *storage, uint64_t now_us, int clock_synced,
                              unsigned retention_days, unsigned *events_out)
{
    unsigned events = 0;
    gt_status status = GT_OK;
    char today[GT_FILE_NAME_MAX];

    if (storage == NULL || gt_segment_name(now_us, today) != GT_OK) {
        status = GT_ERR_INVAL;
    } else if (!clock_synced) {
        events |= GT_STORAGE_EV_RETENTION_SKIPPED;
    } else if (strcmp(today, storage->active_name) > 0) {
        status = switch_segment(storage, today, now_us, retention_days, &events);
    }
    if (events_out != NULL) {
        *events_out = events;
    }
    return status;
}
