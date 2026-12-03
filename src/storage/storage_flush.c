/* The flushing thread's side of storage (see storage.h).
 *
 * Purpose: everything that puts records on the card: flush (write +
 * fsync, the durability point, with the cut back to the committed offset
 * after a failure) and shutdown (a final flush, then the clean-shutdown
 * marker). Rollover, which also runs on this thread, is in
 * storage_rollover.c.
 *
 * Only one thread ever calls these, so handle, active_name and
 * committed_offset are read and changed here without the lock; everything
 * append also touches is changed under it.
 *
 * All file access goes through the gt_file_ops seam (storage_io.h), so
 * tests run on tests/fake_file.h. */
#include "storage_internal.h"

#include <string.h>

/* The storage clock in us, or 0 when none was set. */
static uint64_t read_clock(const gt_storage *storage)
{
    return storage->clock_us != NULL ? storage->clock_us() : 0;
}

/* Step 2 of flush: put byte_count bytes of the flush buffer on the card.
 * After a failed flush (degraded), the file may end in torn bytes past
 * the committed offset, or hold a full copy that was never fsynced, so
 * it is first cut back to the committed offset. Writing on top of torn
 * bytes is never allowed: if the cut fails, nothing is written. Returns
 * GT_OK, or GT_ERR_IO with WRITE_ERROR or FSYNC_ERROR added to *events.
 * On GT_OK, *commit_us_out is the whole step's time and *fsync_us_out the
 * fsync's (PF-08); the clock is read before the cut/write, before the
 * fsync and after it. */
static gt_status write_batch(gt_storage *storage, size_t byte_count, unsigned *events,
                             uint64_t *commit_us_out, uint64_t *fsync_us_out)
{
    const gt_file_ops *ops = storage->ops;
    uint64_t start_us = read_clock(storage);

    if (storage->degraded
        && ops->ftruncate(storage->ctx, storage->handle, storage->committed_offset) != GT_OK) {
        *events |= GT_STORAGE_EV_WRITE_ERROR;
        return GT_ERR_IO;
    }
    if (ops->pwrite(storage->ctx, storage->handle, storage->committed_offset,
                    storage->flush_buf, byte_count) != GT_OK) {
        *events |= GT_STORAGE_EV_WRITE_ERROR;
        return GT_ERR_IO;
    }
    uint64_t fsync_start_us = read_clock(storage);
    if (ops->fsync(storage->ctx, storage->handle) != GT_OK) {
        *events |= GT_STORAGE_EV_FSYNC_ERROR;
        return GT_ERR_IO;
    }
    uint64_t end_us = read_clock(storage);
    *commit_us_out = end_us - start_us;
    *fsync_us_out = end_us - fsync_start_us;
    return GT_OK;
}

/* Commit sequence (DESIGN.md "Commit sequence"):
 *   1. lock, copy the pending records into the flush buffer, unlock;
 *   2. write them at the end of the active segment, then fsync;
 *   3. lock, drop them from the pending buffer and advance the committed
 *      offset and seq, unlock.
 * Records appended while the write is running stay pending for the next
 * flush. A failed write or fsync keeps every record pending and marks
 * storage degraded; the next flush first truncates the segment back to the
 * committed offset, cutting off any partly written (torn) bytes, then
 * writes the records again and fsyncs, so the file never holds a partial
 * record or the same record twice. With nothing pending, nothing is
 * written or fsynced.
 *
 * handle, committed_offset and degraded are read outside the lock: only
 * the one flushing thread ever changes them (see storage.h), and it
 * changes degraded under the lock so read_stats sees a consistent value.
 * Everything append touches is changed under the lock. */
gt_status gt_storage_flush(gt_storage *storage, unsigned *events_out)
{
    unsigned events = 0;
    if (events_out != NULL) {
        *events_out = 0;
    }
    if (storage == NULL) {
        return GT_ERR_INVAL;
    }

    /* 1. Copy the pending records out under the lock. */
    size_t record_count = 0;
    pthread_mutex_lock(&storage->lock);
    const uint8_t *pending_bytes = gt_pending_peek(storage->pending, &record_count);
    if (record_count > 0) {
        memcpy(storage->flush_buf, pending_bytes, record_count * GT_REC_SIZE);
    }
    pthread_mutex_unlock(&storage->lock);
    if (record_count == 0) {
        return GT_OK;
    }

    /* 2. Write and fsync with no lock held, so append never waits on the card. */
    size_t byte_count = record_count * GT_REC_SIZE;
    uint64_t commit_us = 0, fsync_us = 0;
    if (write_batch(storage, byte_count, &events, &commit_us, &fsync_us) != GT_OK) {
        /* The records are still pending; mark degraded (reported once). */
        pthread_mutex_lock(&storage->lock);
        if (!storage->degraded) {
            storage->degraded = 1;
            events |= GT_STORAGE_EV_DEGRADED;
        }
        pthread_mutex_unlock(&storage->lock);
        if (events_out != NULL) {
            *events_out = events;
        }
        return GT_ERR_IO;
    }

    /* 3. They are committed: drop them and move the counters on. Every
     * pending record was checked by append, so the last one decodes. */
    gt_record last_record;
    gt_status decoded = gt_record_decode(&storage->flush_buf[byte_count - GT_REC_SIZE],
                                         &last_record);
    pthread_mutex_lock(&storage->lock);
    gt_pending_commit(storage->pending, record_count);
    /* A commit only removes records, so the level can only go down, and
     * going down is silent; it re-arms the thresholds for the next rise. */
    storage->backlog_percent = gt_storage_backlog_level(gt_pending_count(storage->pending),
                                                        storage->capacity);
    storage->committed_offset += byte_count;
    storage->committed_records += record_count;
    storage->commits++;
    storage->last_commit_records = record_count;
    storage->last_commit_us = commit_us;
    storage->last_fsync_us = fsync_us;
    if (decoded == GT_OK) {
        storage->has_last_committed = 1;
        storage->last_committed_seq = last_record.seq;
    }
    if (storage->degraded) {
        storage->degraded = 0;
        events |= GT_STORAGE_EV_RECOVERED;
    }
    pthread_mutex_unlock(&storage->lock);
    if (events_out != NULL) {
        *events_out = events;
    }
    return GT_OK;
}

/* DESIGN.md "On SIGTERM, the flush thread commits whatever is buffered,
 * then writes a clean-shutdown marker". The marker is written only if the
 * flush succeeded, so it never claims a shutdown lost nothing when it did.
 * If only the marker fails, the records are committed but the next open
 * reports an unclean shutdown that wasn't one.
 * The marker is an empty file, so only its directory entry has to be
 * made durable: fsync_dir, no fsync of the file itself. */
gt_status gt_storage_shutdown(gt_storage *storage, unsigned *events_out)
{
    if (events_out != NULL) {
        *events_out = 0;
    }
    if (storage == NULL) {
        return GT_ERR_INVAL;
    }

    gt_status status = gt_storage_flush(storage, events_out);
    if (status != GT_OK) {
        return status;   /* no marker: this shutdown lost records */
    }

    int marker_handle = -1;
    if (storage->ops->open(storage->ctx, GT_STORAGE_MARKER_NAME, GT_FILE_CREATE,
                           &marker_handle) != GT_OK) {
        status = GT_ERR_IO;
    } else {
        storage->ops->close(storage->ctx, marker_handle);
        if (storage->ops->fsync_dir(storage->ctx) != GT_OK) {
            status = GT_ERR_IO;
        }
    }
    if (status != GT_OK && events_out != NULL) {
        *events_out |= GT_STORAGE_EV_WRITE_ERROR;
    }
    return status;
}
