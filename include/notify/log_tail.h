#ifndef LOG_TAIL_H
#define LOG_TAIL_H

#include <stddef.h>
#include <stdint.h>
#include "ipc.h"
#include "log_read.h"
#include "log_record.h"
#include "storage_io.h"

/* Follow the live log: each pass hands the records stored since the last
 * pass to a callback, in log order. This is what lets plant_notify analyse
 * new readings every 60 s while storage keeps writing (DESIGN.md diagram:
 * "reads new records every 60 s").
 *
 * log_read.h reads a stopped log once, from the start. A live log is
 * different: storage may be halfway through writing a batch, a new day's
 * segment can appear, and after a power cut storage's recovery can cut the
 * newest segment shorter than what was already read. So the tail keeps a
 * cursor (segment name, byte offset, last seq) and, on each pass:
 *
 *   - reads only whole 24 B records past the offset. A partial record at
 *     the end of the newest segment is left for the next pass
 *     (pass.partial_tail; DESIGN.md's planned analysis_partial_tail).
 *   - a newest segment still shorter than its 16 B header is waited for.
 *   - moves into the next segment once a newer one exists (storage has
 *     finished the old day). A partial tail left in the old segment is a
 *     torn write that will never be finished: it is counted and skipped.
 *   - a record that fails decode with more whole records after it is
 *     skipped and counted. If it is the last whole record in the file, it
 *     may be a batch caught mid-write, so the pass stops there and tries
 *     again; after GT_LOG_TAIL_BAD_TAIL_PASSES passes on the same record it
 *     is skipped and counted.
 *   - a segment with a bad header is skipped if a newer one exists (counted);
 *     the newest one is waited for.
 *   - storage's recovery cut the segment back after a power cut. That
 *     shows as a file shorter than the offset, or as the last record
 *     handed over no longer being where the cursor says (the file was cut
 *     and has already grown back past it with new records). The cursor
 *     goes back to the cut (pass.truncated): to the last whole record, then
 *     back over any records stamped later than last_timestamp_us (written
 *     after the cut), and last_seq to the record before that point. So the
 *     new records are read even though the hub reuses the lost seqs. (If
 *     the clock went backwards across the reboot, new records stamped
 *     earlier than the lost ones are taken as old and skipped.)
 *   - a record whose seq is not above last_seq is skipped (counted in
 *     skipped_old): the same record is never fed twice.
 *   - the cursor's segment gone from the directory (retention, or the log
 *     wiped) moves the cursor to the next later segment, with last_seq
 *     forgotten.
 *   - at most max_records records are handled per pass, so the caller's
 *     loop can send a heartbeat between passes (pass.more says to call
 *     again soon).
 *
 * The tail only ever calls open, size, pread, close and list: it never
 * writes, renames, cuts or deletes. Segment names "log-YYYYMMDD.bin" sort
 * by date, so "later" is plain string order. */

/* Passes a bad last record is retried before it is skipped. */
#define GT_LOG_TAIL_BAD_TAIL_PASSES 3u

/* Where the tail is. Plain data, so the notifier can save it and start
 * again from it after a restart. */
typedef struct {
    char     segment[GT_FILE_NAME_MAX];   /* "" = before the first segment */
    uint64_t offset;            /* bytes of `segment` handled; 0 = not started:
                                 * the first segment at or after `segment` is read
                                 * from its start */
    int      has_seq;           /* 1 if last_seq is set */
    uint32_t last_seq;          /* seq of the newest record handed over */
    uint64_t last_timestamp_us; /* its timestamp (0 if none yet) */
    uint64_t last_record_offset;/* where that record starts in `segment`; 0 if it
                                 * isn't in this segment (checked each pass) */
} gt_log_cursor;

/* What one pass did. */
typedef struct {
    uint32_t records;           /* handed to the callback */
    uint32_t bad_records;       /* skipped: failed decode */
    uint32_t skipped_old;       /* skipped: seq not above last_seq */
    uint32_t torn_tails;        /* partial tails left behind in a finished segment */
    uint32_t bad_segments;      /* skipped: bad header, newer segment exists */
    int      partial_tail;      /* 1: the newest segment ends mid-record (wait) */
    int      waiting_bad;       /* 1: a bad last record is being retried */
    int      truncated;         /* 1: a segment was shorter than the offset (rewound) */
    int      segment_lost;      /* 1: the cursor's segment was gone (moved on) */
    int      more;              /* 1: stopped at max_records (or the callback
                                 * asked to stop); call again */
} gt_log_tail_pass;

/* The tail's state. Public, no malloc, like gt_analysis. */
typedef struct {
    gt_log_cursor cursor;
    uint64_t      bad_tail_offset;    /* offset of the bad last record being retried */
    uint32_t      bad_tail_passes;    /* passes it has been retried */
    /* totals over every pass */
    uint64_t      records, bad_records, skipped_old, torn_tails, bad_segments;
    uint64_t      truncations, segments_lost;
} gt_log_tail;

/* Start a tail at `start` (copied in), or at the very first segment if
 * start is NULL. To start at the beginning of a given day, pass a cursor
 * with that day's segment name and offset 0. NULL tail is a no-op. */
void gt_log_tail_init(gt_log_tail *tail, const gt_log_cursor *start);

/* One pass over the directory behind ops/ctx: hand every new record to fn,
 * at most max_records of them, and report in *pass_out.
 *   GT_OK         the pass ran (it may have found nothing new)
 *   GT_ERR_IO     the directory couldn't be listed, or an open, size or
 *                 read failed; the cursor stays at the last record handed
 *                 over, so the next pass tries again
 *   GT_ERR_INVAL  NULL tail, ops, fn or pass_out, or max_records 0
 * *pass_out is filled on GT_OK and GT_ERR_IO. fn returning nonzero ends the
 * pass after that record, with pass.more set. */
gt_status gt_log_tail_pass_ops(gt_log_tail *tail, const gt_file_ops *ops, void *ctx,
                               uint32_t max_records, gt_log_record_fn fn, void *fn_ctx,
                               gt_log_tail_pass *pass_out);

#endif
