/* Follow the live log, pass after pass (see log_tail.h).
 *
 * Purpose: give the web dashboard each record storage has stored since its last
 * look, exactly once and in log order, while storage keeps appending,
 * rolls over at midnight, and after a power cut cuts the newest segment
 * back. Like log_read.c it reads through the gt_file_ops seam (pread at an
 * explicit offset), so tests use tests/fake_file.h, and it only ever reads.
 *
 * One pass: list the segments (oldest first), find the cursor's segment,
 * read whole records past the cursor, and move on to the next segment
 * while a newer one exists. Everything the tail knows between passes is in
 * gt_log_tail, mostly its cursor. */
#include "log_tail.h"

#include <string.h>

#include "storage.h"

/* How a pass over one segment ended. */
typedef enum {
    SEG_END,          /* read every whole record; the rest (if any) is a partial tail */
    SEG_WAIT,         /* stop the pass: header not written yet, or a bad last record */
    SEG_BAD_HEADER,   /* the header doesn't decode */
    SEG_STOP          /* max_records reached, or the callback asked to stop */
} seg_result;

void gt_log_tail_init(gt_log_tail *tail, const gt_log_cursor *start)
{
    if (tail == NULL) {
        return;
    }
    memset(tail, 0, sizeof *tail);
    if (start != NULL) {
        tail->cursor = *start;
        tail->cursor.segment[GT_FILE_NAME_MAX - 1] = '\0';
    }
}

/* Point the cursor at the start of segment `name` (not read yet). */
static void cursor_enter(gt_log_tail *tail, const char *name)
{
    memcpy(tail->cursor.segment, name, GT_FILE_NAME_MAX);
    tail->cursor.offset = 0;
    tail->cursor.last_record_offset = 0;   /* the last record is in an older segment */
    tail->bad_tail_passes = 0;
}

/* The index in names[0..count) (sorted oldest first) of the segment to read
 * now, or -1 for none. A cursor not started in its segment (offset 0)
 * takes the first name at or after its own; a started one keeps its
 * segment while it exists, else takes the next later name (*lost_out = 1). */
static long find_segment(const gt_log_tail *tail, char names[][GT_FILE_NAME_MAX], size_t count,
                         int *lost_out)
{
    *lost_out = 0;
    int started = tail->cursor.offset != 0;
    /* Invariant: no name in names[0..name_index) is the one to read. */
    for (size_t name_index = 0; name_index < count; name_index++) {
        int order = strcmp(names[name_index], tail->cursor.segment);
        if (order == 0 || (order > 0 && !started)) {
            return (long)name_index;
        }
        if (order > 0) {
            *lost_out = 1;   /* passed where the cursor's segment would be: it's gone */
            return (long)name_index;
        }
    }
    return -1;
}

/* Read the record starting at `offset` into *record. Returns GT_ERR_IO if
 * the read failed; *good_out is 1 if it decoded. */
static gt_status read_record(const gt_file_ops *ops, void *ctx, int handle, uint64_t offset,
                             gt_record *record, int *good_out)
{
    uint8_t bytes[GT_REC_SIZE];
    *good_out = 0;
    if (ops->pread(ctx, handle, offset, bytes, sizeof bytes) != GT_OK) {
        return GT_ERR_IO;
    }
    *good_out = gt_record_decode(bytes, record) == GT_OK;
    return GT_OK;
}

/* Remember `record`, starting at `offset`, as the last one handed over or
 * known to be before the cursor. */
static void cursor_remember(gt_log_tail *tail, const gt_record *record, uint64_t offset)
{
    tail->cursor.has_seq = 1;
    tail->cursor.last_seq = record->seq;
    tail->cursor.last_timestamp_us = record->timestamp_us;
    tail->cursor.last_record_offset = offset;
}

/* 1 if storage's recovery has cut this segment back since the last pass:
 * it is shorter than the offset, or the last record handed over is no
 * longer the one at last_record_offset. */
static gt_status segment_was_cut(const gt_log_tail *tail, const gt_file_ops *ops, void *ctx,
                                 int handle, uint64_t file_size, int *cut_out)
{
    const gt_log_cursor *cursor = &tail->cursor;
    *cut_out = file_size < cursor->offset;
    if (*cut_out || !cursor->has_seq || cursor->last_record_offset < GT_SEG_HEADER_SZ) {
        return GT_OK;
    }
    if (cursor->last_record_offset + GT_REC_SIZE > file_size) {
        *cut_out = 1;
        return GT_OK;
    }
    gt_record record;
    int good = 0;
    if (read_record(ops, ctx, handle, cursor->last_record_offset, &record, &good) != GT_OK) {
        return GT_ERR_IO;
    }
    *cut_out = !good || record.seq != cursor->last_seq
               || record.timestamp_us != cursor->last_timestamp_us;
    return GT_OK;
}

/* Move the cursor back to where the cut is: the last whole record within
 * both the file and the old offset, then back over records stamped later
 * than the last one handed over (written after the cut). last_seq becomes
 * the record before the new offset, or is forgotten if there is none. */
static gt_status rewind_to_cut(gt_log_tail *tail, const gt_file_ops *ops, void *ctx, int handle,
                               uint64_t file_size, gt_log_tail_pass *pass)
{
    pass->truncated = 1;
    tail->truncations++;
    tail->bad_tail_passes = 0;
    uint64_t end = file_size < tail->cursor.offset ? file_size : tail->cursor.offset;
    if (end < GT_SEG_HEADER_SZ) {
        /* Cut inside the header: start the segment again from its header. */
        tail->cursor.offset = 0;
        tail->cursor.has_seq = 0;
        tail->cursor.last_record_offset = 0;
        return GT_OK;
    }
    end = GT_SEG_HEADER_SZ + (end - GT_SEG_HEADER_SZ) / GT_REC_SIZE * GT_REC_SIZE;
    uint64_t last_timestamp_us = tail->cursor.last_timestamp_us;
    gt_record before;
    int good = 0;
    /* Invariant: every record in [end, old end) is stamped after last_timestamp_us. */
    while (end > GT_SEG_HEADER_SZ) {
        if (read_record(ops, ctx, handle, end - GT_REC_SIZE, &before, &good) != GT_OK) {
            return GT_ERR_IO;
        }
        if (!good || before.timestamp_us <= last_timestamp_us) {
            break;
        }
        end -= GT_REC_SIZE;
    }
    tail->cursor.offset = end;
    if (end > GT_SEG_HEADER_SZ && good) {
        cursor_remember(tail, &before, end - GT_REC_SIZE);
    } else {
        tail->cursor.has_seq = 0;
        tail->cursor.last_record_offset = 0;
    }
    return GT_OK;
}

/* A record at the cursor failed decode. Skip it (counted) unless it is the
 * last whole record in the file and hasn't been retried enough: then it
 * may be a batch caught mid-write, so return 1 to wait for the next pass. */
static int wait_for_bad_record(gt_log_tail *tail, uint64_t file_size, gt_log_tail_pass *pass)
{
    uint64_t offset = tail->cursor.offset;
    if (offset + 2u * GT_REC_SIZE <= file_size) {
        return 0;   /* whole records follow it: it is damage, not a write in progress */
    }
    if (tail->bad_tail_passes > 0 && tail->bad_tail_offset == offset) {
        tail->bad_tail_passes++;
    } else {
        tail->bad_tail_offset = offset;
        tail->bad_tail_passes = 1;
    }
    if (tail->bad_tail_passes < GT_LOG_TAIL_BAD_TAIL_PASSES) {
        pass->waiting_bad = 1;
        return 1;
    }
    return 0;
}

/* Read the cursor's segment, open as `handle` and `file_size` bytes long,
 * from the cursor on. *budget is how many more records this pass may
 * handle (handed over or skipped). */
static gt_status read_records(gt_log_tail *tail, const gt_file_ops *ops, void *ctx, int handle,
                              uint64_t file_size, uint32_t *budget, gt_log_record_fn fn,
                              void *fn_ctx, gt_log_tail_pass *pass, seg_result *result)
{
    *result = SEG_END;
    /* Invariant: every whole record before cursor.offset was handed over or skipped. */
    while (tail->cursor.offset + GT_REC_SIZE <= file_size) {
        if (*budget == 0) {
            *result = SEG_STOP;
            return GT_OK;
        }
        uint64_t offset = tail->cursor.offset;
        gt_record record;
        int good = 0;
        if (read_record(ops, ctx, handle, offset, &record, &good) != GT_OK) {
            return GT_ERR_IO;
        }
        if (!good && wait_for_bad_record(tail, file_size, pass)) {
            *result = SEG_WAIT;
            return GT_OK;
        }
        tail->cursor.offset = offset + GT_REC_SIZE;
        tail->bad_tail_passes = 0;
        (*budget)--;
        if (!good) {
            pass->bad_records++;
            tail->bad_records++;
            continue;
        }
        if (tail->cursor.has_seq && record.seq <= tail->cursor.last_seq) {
            pass->skipped_old++;
            tail->skipped_old++;
            continue;
        }
        cursor_remember(tail, &record, offset);
        pass->records++;
        tail->records++;
        if (fn(fn_ctx, &record) != 0) {
            *result = SEG_STOP;
            return GT_OK;
        }
    }
    return GT_OK;
}

/* Open the cursor's segment and read on from the cursor: the header first
 * if it hasn't been read, a check that recovery didn't cut the file back,
 * then the records. *size_out is the file's length. */
static gt_status read_segment(gt_log_tail *tail, const gt_file_ops *ops, void *ctx,
                              uint32_t *budget, gt_log_record_fn fn, void *fn_ctx,
                              gt_log_tail_pass *pass, seg_result *result, uint64_t *size_out)
{
    int handle = -1;
    if (ops->open(ctx, tail->cursor.segment, 0, &handle) != GT_OK) {
        return GT_ERR_IO;
    }
    uint64_t file_size = 0;
    gt_status status = ops->size(ctx, handle, &file_size);
    *size_out = file_size;
    *result = SEG_END;
    if (status == GT_OK && tail->cursor.offset < GT_SEG_HEADER_SZ) {
        uint8_t header_bytes[GT_SEG_HEADER_SZ];
        gt_seg_header header;
        if (file_size < GT_SEG_HEADER_SZ) {
            *result = SEG_WAIT;   /* storage is still creating the file */
        } else if (ops->pread(ctx, handle, 0, header_bytes, sizeof header_bytes) != GT_OK) {
            status = GT_ERR_IO;
        } else if (gt_seg_header_decode(header_bytes, &header) != GT_OK) {
            *result = SEG_BAD_HEADER;
        } else {
            tail->cursor.offset = GT_SEG_HEADER_SZ;
        }
    } else if (status == GT_OK) {
        int cut = 0;
        status = segment_was_cut(tail, ops, ctx, handle, file_size, &cut);
        if (status == GT_OK && cut) {
            status = rewind_to_cut(tail, ops, ctx, handle, file_size, pass);
            if (tail->cursor.offset < GT_SEG_HEADER_SZ) {
                *result = SEG_WAIT;   /* re-read the header next pass */
            }
        }
    }
    if (status == GT_OK && *result == SEG_END) {
        status = read_records(tail, ops, ctx, handle, file_size, budget, fn, fn_ctx, pass,
                              result);
    }
    ops->close(ctx, handle);
    return status;
}

gt_status gt_log_tail_pass_ops(gt_log_tail *tail, const gt_file_ops *ops, void *ctx,
                               uint32_t max_records, gt_log_record_fn fn, void *fn_ctx,
                               gt_log_tail_pass *pass_out)
{
    if (tail == NULL || ops == NULL || fn == NULL || pass_out == NULL || max_records == 0) {
        return GT_ERR_INVAL;
    }
    gt_log_tail_pass pass;
    memset(&pass, 0, sizeof pass);

    char names[GT_FILE_LIST_MAX][GT_FILE_NAME_MAX];
    size_t count = 0;
    int marker_present = 0;   /* not used: the marker says nothing about the records */
    gt_status status = gt_storage_list_segments(ops, ctx, names, &count, &marker_present);
    uint32_t budget = max_records;

    /* Invariant: every segment before the cursor's has been read to its end
     * (or skipped); each turn either stops the pass or moves the cursor to a
     * later segment, so there are at most count + 1 turns. */
    for (size_t turn = 0; status == GT_OK && turn <= count; turn++) {
        int lost = 0;
        long found = find_segment(tail, names, count, &lost);
        if (found < 0) {
            break;
        }
        size_t index = (size_t)found;
        if (lost) {
            pass.segment_lost = 1;
            tail->segments_lost++;
            tail->cursor.has_seq = 0;
        }
        if (lost || strcmp(names[index], tail->cursor.segment) != 0) {
            cursor_enter(tail, names[index]);
        }
        int newest = index + 1 == count;

        seg_result result = SEG_END;
        uint64_t file_size = 0;
        status = read_segment(tail, ops, ctx, &budget, fn, fn_ctx, &pass, &result, &file_size);
        if (status != GT_OK || result == SEG_WAIT) {
            break;
        }
        if (result == SEG_STOP) {
            pass.more = 1;
            break;
        }
        if (result == SEG_BAD_HEADER) {
            if (newest) {
                break;   /* storage's recovery deals with it; check again next pass */
            }
            pass.bad_segments++;
            tail->bad_segments++;
            cursor_enter(tail, names[index + 1]);
            continue;
        }
        /* SEG_END: every whole record is read. */
        int has_partial = tail->cursor.offset < file_size;
        if (newest) {
            pass.partial_tail = has_partial;
            break;
        }
        if (has_partial) {
            pass.torn_tails++;   /* storage finished this day: it will never complete */
            tail->torn_tails++;
        }
        cursor_enter(tail, names[index + 1]);
    }
    *pass_out = pass;
    return status == GT_OK ? GT_OK : GT_ERR_IO;
}
