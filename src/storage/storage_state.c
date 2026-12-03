/* Storage state: the shared side of the storage object (see storage.h).
 *
 * Purpose: what both threads use besides append and flush: the "flush is
 * due" signal the flush thread sleeps on (flush_due, wait_due, wake), the
 * settings storage_main makes before the flush thread starts (clock,
 * batch limits), and the stats and active segment name read by the
 * heartbeat, seq_resume and storage_stop. Shares the struct with
 * storage.c through storage_internal.h. */
#include "storage_internal.h"

#include <string.h>

int gt_storage_flush_due(gt_storage *storage, uint64_t now_ms)
{
    if (storage == NULL) {
        return 0;
    }
    pthread_mutex_lock(&storage->lock);
    int due = gt_pending_due(storage->pending, now_ms);
    pthread_mutex_unlock(&storage->lock);
    return due;
}

/* Why a wait (PF-11): without it the flusher only looks once a second, so
 * N = 1 could not mean one fsync per record. gt_storage_append raises the
 * "flush became due" signal when gt_storage_flush_due goes from 0 to 1. It
 * is raised on that change only, not while a flush stays due: after a
 * failed flush the records are still pending, and a waiter that returned
 * at once every time would spin retrying a broken card instead of waiting
 * for the next 1 s tick. A signal raised before the call and not yet used
 * still counts.
 *
 * pthread_cond_timedwait takes an absolute deadline on WAIT_CLOCK, not a
 * duration, so a wait that wakes early for no reason (allowed by POSIX)
 * and goes back to sleep still ends on time. It lets go of the lock while
 * asleep and takes it back before returning. */
int gt_storage_wait_due(gt_storage *storage, unsigned max_wait_ms)
{
    if (storage == NULL) {
        return 0;
    }
    struct timespec deadline;
    clock_gettime(WAIT_CLOCK, &deadline);
    deadline.tv_sec += max_wait_ms / 1000u;
    deadline.tv_nsec += (long)(max_wait_ms % 1000u) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&storage->lock);
    /* invariant: the signal was not raised at any check so far, and every
     * wake so far came before the deadline */
    while (!storage->due_signal) {
        if (pthread_cond_timedwait(&storage->due_cond, &storage->lock, &deadline) != 0) {
            break;   /* ETIMEDOUT (or an error): stop waiting */
        }
    }
    int raised = storage->due_signal;
    storage->due_signal = 0;   /* used up: the next wait sleeps again */
    pthread_mutex_unlock(&storage->lock);
    return raised;
}

/* storage_main calls this on stop, after the rx loop returns. It can't be
 * called from the signal handler, because pthread_cond_signal is not one
 * of the few calls a handler may safely make. */
void gt_storage_wake(gt_storage *storage)
{
    if (storage == NULL) {
        return;
    }
    pthread_mutex_lock(&storage->lock);
    storage->due_signal = 1;
    pthread_cond_signal(&storage->due_cond);
    pthread_mutex_unlock(&storage->lock);
}

/* No lock: active_name belongs to the flushing thread, and rollover changes
 * it there without the lock. storage_main reads it after joining that
 * thread, for its storage_stop line (PF-14). */
gt_status gt_storage_active_segment(const gt_storage *storage, char name_out[GT_FILE_NAME_MAX])
{
    if (storage == NULL || name_out == NULL) {
        return GT_ERR_INVAL;
    }
    memcpy(name_out, storage->active_name, GT_FILE_NAME_MAX);
    return GT_OK;
}

/* Commit timing (PF-08). The clock is read three times per flush that
 * writes: just before the write (or the cut back of a degraded segment),
 * just before the fsync, and just after it. last_commit_us is the first to
 * the third, last_fsync_us the second to the third.
 * No lock: this is called before the flush thread starts (see storage.h),
 * and only the flushing thread reads clock_us. */
void gt_storage_set_clock(gt_storage *storage, gt_clock_us_fn clock_us)
{
    if (storage == NULL) {
        return;
    }
    storage->clock_us = clock_us;
}

/* PF-11: storage_main sets N and T from its -n / -t options, so DESIGN.md's
 * (N, T) experiment runs on one build. Defaults are GT_BATCH_MAX_RECORDS and
 * GT_BATCH_MAX_AGE_S.
 * The limits live in the pending buffer, which checks them; storage only
 * converts T to ms and holds the lock, since gt_storage_flush_due reads
 * them under it. */
gt_status gt_storage_set_batch(gt_storage *storage, size_t batch_records, unsigned max_age_s)
{
    if (storage == NULL) {
        return GT_ERR_INVAL;
    }
    pthread_mutex_lock(&storage->lock);
    gt_status status = gt_pending_set_limits(storage->pending, batch_records,
                                             (uint64_t)max_age_s * 1000u);
    pthread_mutex_unlock(&storage->lock);
    return status;
}

/* stats_out is filled under the lock so its fields all come from the same
 * moment. The lock is changed by locking, so the `const` is cast away for
 * that one call; the storage itself was never defined const, so this is
 * allowed. */
gt_status gt_storage_read_stats(const gt_storage *storage, gt_storage_stats *stats_out)
{
    if (storage == NULL || stats_out == NULL) {
        return GT_ERR_INVAL;
    }
    pthread_mutex_t *lock = (pthread_mutex_t *)&storage->lock;
    pthread_mutex_lock(lock);
    stats_out->pending = gt_pending_count(storage->pending);
    stats_out->committed_records = storage->committed_records;
    stats_out->has_last_accepted = storage->has_last_accepted;
    stats_out->last_accepted_seq = storage->last_accepted_seq;
    stats_out->has_last_committed = storage->has_last_committed;
    stats_out->last_committed_seq = storage->last_committed_seq;
    stats_out->degraded = storage->degraded;
    stats_out->backlog_percent = storage->backlog_percent;
    stats_out->refused = storage->refused;
    stats_out->segments_deleted = storage->segments_deleted;
    stats_out->commits = storage->commits;
    stats_out->last_commit_records = storage->last_commit_records;
    stats_out->last_commit_us = storage->last_commit_us;
    stats_out->last_fsync_us = storage->last_fsync_us;
    stats_out->last_flush_pass_ms = storage->last_flush_pass_ms;
    pthread_mutex_unlock(lock);
    return GT_OK;
}

/* Record the flush thread's latest finished pass (step E7); gt_flusher_tick
 * calls it at the end of every pass. Storage's heartbeat reports
 * now - last_flush_pass_ms as stall_ms, so a flush thread stuck in fsync()
 * shows up as a growing stall. Under the lock because the rx thread reads
 * it (for the heartbeat) while the flush thread writes it. */
void gt_storage_note_flush_pass(gt_storage *storage, uint64_t now_ms)
{
    if (storage == NULL) {
        return;
    }
    pthread_mutex_lock(&storage->lock);
    storage->last_flush_pass_ms = now_ms;
    pthread_mutex_unlock(&storage->lock);
}
