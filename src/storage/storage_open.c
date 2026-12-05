/* Opening storage (see storage.h).
 *
 * Purpose: everything that happens before the first append: reading and
 * deleting the clean-shutdown marker, recovering the newest segment and
 * walking back for the last seq on disk, then choosing the active segment.
 * The memory side (allocate, free, close) is in storage_alloc.c, and
 * opening or durably creating the active segment in storage_active.c.
 *
 * All file access goes through the gt_file_ops seam (storage_io.h), so
 * tests run on tests/fake_file.h. */
#include "storage_internal.h"

#include <string.h>

#include "storage_recover.h"

/* Step 0 of open: note whether the last run ended cleanly (a log with
 * segments but no marker did not), then delete the marker durably at
 * once, so a crash from here on reads as unclean next time. */
static gt_status take_marker(const gt_file_ops *ops, void *ctx, int marker_present,
                             size_t segment_count, gt_storage_open_info *info)
{
    info->unclean_shutdown = !marker_present && segment_count > 0;
    if (!marker_present) {
        return GT_OK;
    }
    if (ops->unlink(ctx, GT_STORAGE_MARKER_NAME) != GT_OK || ops->fsync_dir(ctx) != GT_OK) {
        return GT_ERR_IO;
    }
    return GT_OK;
}

/* Put one segment's recovery report into info. The newest segment's
 * always goes in `recovery`. An older one is listed only if recovery
 * changed it (PF-14), and only counted once the list is full. */
static void note_recovery(gt_storage_open_info *info, int is_newest, const char *name,
                          const gt_recover_report *report)
{
    if (is_newest) {
        info->recovered = 1;
        memcpy(info->recovered_name, name, GT_FILE_NAME_MAX);
        info->recovery = *report;
        return;
    }
    if (report->outcome == GT_RECOVER_CLEAN) {
        return;
    }
    if (info->older_count >= GT_OPEN_OLDER_MAX) {
        info->older_unlisted++;
        return;
    }
    gt_older_recovery *older = &info->older[info->older_count++];
    memcpy(older->name, name, GT_FILE_NAME_MAX);
    older->report = *report;
}

/* Steps 2 and 3 of open: recover the newest segment, then walk back until
 * a segment with records gives the newest seq on disk. Older segments
 * were complete when the day rolled over, so recovering them normally
 * changes nothing; it is just how their last seq is read. On return,
 * *newest_out is the index of the newest segment that still exists, or
 * -1 if every segment visited was renamed .corrupt (or there are none). */
static gt_status find_newest(gt_storage *storage,
                             char segments[GT_FILE_LIST_MAX][GT_FILE_NAME_MAX],
                             size_t count, gt_storage_open_info *info, long *newest_out)
{
    long newest = -1;
    /* invariant: segments[visit .. count - 1] have been recovered, and
     * none of them that still exists holds a record */
    for (size_t visit = count; visit > 0; visit--) {
        const char *name = segments[visit - 1];
        gt_recover_report report;
        gt_status status = gt_storage_recover_ops(storage->ops, storage->ctx, name, &report);
        if (status != GT_OK) {
            return status;
        }
        note_recovery(info, visit == count, name, &report);
        if (report.outcome == GT_RECOVER_RENAMED) {
            continue;
        }
        if (newest < 0) {
            newest = (long)(visit - 1);
        }
        if (report.has_records) {
            info->has_last = 1;
            info->last_seq = report.last_seq;
            info->last_timestamp_us = report.last_timestamp_us;
            break;
        }
    }
    *newest_out = newest;
    return GT_OK;
}

/* Recovery runs before anything else (DESIGN.md "recovery runs before
 * storage.sock accepts any data"):
 *   0. Check for the clean-shutdown marker (DESIGN.md recovery step 1).
 *      Missing while segments exist means unclean_shutdown; a brand-new
 *      directory has nothing to recover, so that is not reported. A marker
 *      that is there is deleted and fsync_dir'd at once, so it can't
 *      survive into a run that might itself end in a crash. The marker
 *      only decides what is logged: recovery always runs.
 *   1. List the directory and keep only segment names, oldest first.
 *   2. Recover the newest segment with gt_storage_recover_ops. Only the
 *      file being appended to can have a damaged tail.
 *   3. Find the newest seq on disk: if the newest segment has no records
 *      (header-only, or renamed .corrupt), look back through the older
 *      ones until one does. Older segments this walk changes are reported
 *      in info.older (PF-14); the newest one's GAP timestamp is PF-07.
 *   4. Append to the newest remaining segment if its name is today's or
 *      later; otherwise create today's. "Or later" keeps the log in date
 *      order when the clock is behind (a Pi that booted without network
 *      time thinks it is 1970).
 *   5. A new segment gets its header written, then fsync, then fsync_dir,
 *      so it can't vanish in a power cut. A half-made file left by a
 *      failure here is renamed .corrupt by the next open's recovery.
 * Ownership follows gt_ipc_client_open_ops: once args->ops is non-NULL,
 * ops->destroy(ctx) is called exactly once, from gt_storage_close or
 * before returning on any failure. pending_capacity 0 is the 1 MB default;
 * tests pass a small number. */
gt_status gt_storage_open_ops(const gt_storage_open_args *args, gt_storage **storage_out,
                              gt_storage_open_info *info_out)
{
    if (args == NULL || args->ops == NULL) {
        return GT_ERR_INVAL;   /* no destroy to call: the caller keeps ctx */
    }
    const gt_file_ops *ops = args->ops;
    void *ctx = args->ctx;
    uint64_t now_us = args->now_us;
    char today[GT_FILE_NAME_MAX];
    if (storage_out == NULL || gt_segment_name(now_us, today) != GT_OK) {
        ops->destroy(ctx);
        return GT_ERR_INVAL;
    }

    gt_storage *storage = NULL;
    gt_status status = gt_storage_alloc(ops, ctx, args->pending_capacity, &storage);
    if (status != GT_OK) {
        return status;   /* gt_storage_alloc already destroyed ctx */
    }

    gt_storage_open_info info;
    memset(&info, 0, sizeof info);
    char segments[GT_FILE_LIST_MAX][GT_FILE_NAME_MAX];
    size_t segment_count = 0;
    int marker_present = 0;
    long newest = -1;

    status = gt_storage_list_segments(ops, ctx, segments, &segment_count, &marker_present);
    if (status == GT_OK) {
        status = take_marker(ops, ctx, marker_present, segment_count, &info);
    }
    if (status == GT_OK) {
        status = find_newest(storage, segments, segment_count, &info, &newest);
    }
    if (status == GT_OK) {
        /* Reuse the newest segment if it is today's or later (the clock may
         * be behind); otherwise start today's. */
        int reuse = newest >= 0 && strcmp(segments[newest], today) >= 0;
        info.created = !reuse;
        status = gt_storage_open_active(storage, reuse ? segments[newest] : today, !reuse, now_us);
    }
    if (status != GT_OK) {
        gt_storage_free(storage);
        return status;
    }

    memcpy(info.active_name, storage->active_name, GT_FILE_NAME_MAX);
    storage->has_last_accepted = storage->has_last_committed = info.has_last;
    storage->last_accepted_seq = storage->last_committed_seq = info.last_seq;
    storage->last_accepted_us = info.last_timestamp_us;
    if (info_out != NULL) {
        *info_out = info;
    }
    *storage_out = storage;
    return GT_OK;
}

/* The real directory: the Linux file ops, then the same open as tests use
 * (tests call gt_storage_open_ops with tests/fake_file.h instead). This is
 * what storage_main calls. If storage_out is NULL, gt_storage_open_ops
 * still destroys the ctx. */
gt_status gt_storage_open(const char *dir, uint64_t now_us, gt_storage **storage_out,
                          gt_storage_open_info *info_out)
{
    return gt_storage_open_cap(dir, now_us, 0, storage_out, info_out);
}

/* The same over the real directory, with the pending buffer's size chosen
 * by the caller (storage_main -c); 0 keeps the 1 MB default. */
gt_status gt_storage_open_cap(const char *dir, uint64_t now_us, size_t pending_capacity,
                              gt_storage **storage_out, gt_storage_open_info *info_out)
{
    const gt_file_ops *ops = NULL;
    void *ctx = NULL;
    gt_status status = gt_file_ops_linux(dir, &ops, &ctx);
    if (status != GT_OK) {
        return status;
    }
    gt_storage_open_args args = { .ops = ops, .ctx = ctx, .now_us = now_us,
                                  .pending_capacity = pending_capacity };
    return gt_storage_open_ops(&args, storage_out, info_out);
}
