#ifndef STORAGE_H
#define STORAGE_H

#include <stddef.h>
#include <stdint.h>
#include "ipc.h"
#include "log_record.h"
#include "gt_log.h"
#include "storage_io.h"
#include "storage_proto.h"
#include "storage_recover.h"

#define GT_BATCH_MAX_RECORDS 64   /* N */
#define GT_BATCH_MAX_AGE_S   60   /* T */

/* Segment files: one per UTC day, "log-YYYYMMDD.bin", so name order is date order. */

/* Write the segment name for now_us's UTC day into name_out.
 * GT_ERR_INVAL for NULL name_out or a year past 9999; name_out untouched then. */
gt_status gt_segment_name(uint64_t now_us, char name_out[GT_FILE_NAME_MAX]);

/* 1 if `name` has the shape "log-" + 8 digits + ".bin", else 0 (NULL too). */
int       gt_is_segment_name(const char *name);

/* List only the segment names behind ops/ctx, oldest first; *marker_out = 1 if
 * the clean-shutdown marker is there. GT_OK, or GT_ERR_IO if listing fails. */
gt_status gt_storage_list_segments(const gt_file_ops *ops, void *ctx,
                                   char segments[GT_FILE_LIST_MAX][GT_FILE_NAME_MAX],
                                   size_t *count_out, int *marker_out);

typedef struct gt_storage gt_storage;

/* Empty file written by gt_storage_shutdown and deleted by open; missing at
 * open means the last run did not shut down cleanly. */
#define GT_STORAGE_MARKER_NAME "clean_shutdown"

/* How many changed older segments open reports by name; more are only counted. */
#define GT_OPEN_OLDER_MAX 8

/* One older segment that recovery truncated or renamed. */
typedef struct {
    char              name[GT_FILE_NAME_MAX];
    gt_recover_report report;   /* outcome TRUNCATED or RENAMED */
} gt_older_recovery;

/* What gt_storage_open_ops found and did, for logging and seq_resume. */
typedef struct {
    int      unclean_shutdown;               /* 1: segments exist but the marker was missing */
    char     active_name[GT_FILE_NAME_MAX];  /* the segment new records go to */
    int      created;                        /* 1 if open made that segment */
    int      recovered;                      /* 1 if a segment existed and was recovered */
    char     recovered_name[GT_FILE_NAME_MAX];  /* the newest segment, if recovered */
    gt_recover_report recovery;              /* valid when recovered is 1 */
    int      has_last;                       /* 1 if any segment holds a record */
    uint32_t last_seq;                       /* seq of the newest record on disk */
    uint64_t last_timestamp_us;              /* its timestamp; stamps a GAP after restart */
    size_t   older_count;                    /* older segments changed, newest first */
    gt_older_recovery older[GT_OPEN_OLDER_MAX];
    size_t   older_unlisted;                 /* changed ones past GT_OPEN_OLDER_MAX */
} gt_storage_open_info;

/* Counters for tests, heartbeats and seq_resume. Each has_* flag says whether
 * the *_seq after it is set, since seq 0 is a valid value. */
typedef struct {
    size_t   pending;              /* records accepted, not yet committed */
    uint64_t committed_records;    /* records fsynced since open */
    int      has_last_accepted;
    uint32_t last_accepted_seq;    /* newest record accepted (maybe still pending) */
    int      has_last_committed;
    uint32_t last_committed_seq;   /* newest record on disk */
    int      degraded;             /* 1 from a failed flush until one succeeds */
    unsigned backlog_percent;      /* highest threshold reached now: 0, 50, 75 or 90 */
    uint64_t refused;              /* readings refused because the buffer was full */
    uint64_t segments_deleted;     /* old segments removed by retention since open */
    uint64_t commits;              /* successful flushes since open */
    size_t   last_commit_records;  /* records in the latest commit */
    uint64_t last_commit_us;       /* latest commit: write + fsync, in us (0 without a clock) */
    uint64_t last_fsync_us;        /* latest commit: the fsync alone, in us */
    uint64_t last_flush_pass_ms;   /* flush thread's last finished pass; 0 before the first */
} gt_storage_stats;

/* A pointer to a function that takes nothing and returns monotonic time in us. */
typedef uint64_t (*gt_clock_us_fn)(void);

/* Arguments to gt_storage_open_ops, grouped into one struct. */
typedef struct {
    const gt_file_ops *ops;     /* NULL: GT_ERR_INVAL, caller keeps ctx */
    void *ctx;
    uint64_t now_us;            /* wall clock, us since the epoch */
    size_t pending_capacity;    /* 0 means GT_PENDING_MAX_RECORDS */
} gt_storage_open_args;

/* Open storage over args->ops/ctx, running recovery first, and pick the active
 * segment (today's, or a newer existing one). info_out may be NULL.
 * Ownership: once args->ops is non-NULL, storage owns ctx and destroys it from
 * gt_storage_close, or before returning on failure.
 * storage_out is a pointer-to-pointer (`**`): set on GT_OK, untouched otherwise.
 *   GT_OK, GT_ERR_IO, GT_ERR_NOMEM,
 *   GT_ERR_INVAL (NULL args/ops/storage_out, or now_us past year 9999) */
gt_status   gt_storage_open_ops(const gt_storage_open_args *args, gt_storage **storage_out,
                                gt_storage_open_info *info_out);

/* Copy the counters into *stats_out. GT_ERR_INVAL for NULL args. */
gt_status   gt_storage_read_stats(const gt_storage *storage, gt_storage_stats *stats_out);

/* Record that the flush thread finished a pass at now_ms (monotonic). NULL: no-op. */
void        gt_storage_note_flush_pass(gt_storage *storage, uint64_t now_ms);

/* *empty_out = 1 if the directory holds no segment yet, else 0. Touches nothing.
 * GT_ERR_IO if listing fails, GT_ERR_INVAL for NULL ops/empty_out. */
gt_status   gt_storage_log_empty_ops(const gt_file_ops *ops, void *ctx, int *empty_out);

/* gt_storage_log_empty_ops over the real directory `dir`. */
gt_status   gt_storage_log_empty(const char *dir, int *empty_out);

/* Copy the active segment's name into name_out. Call only from the flush thread
 * or after it has been joined. GT_ERR_INVAL for NULL args. */
gt_status   gt_storage_active_segment(const gt_storage *storage, char name_out[GT_FILE_NAME_MAX]);

/* Give storage a monotonic clock so commits are timed. Call right after open,
 * before the flush thread starts. NULL clock_us turns timing off. */
void        gt_storage_set_clock(gt_storage *storage, gt_clock_us_fn clock_us);

/* Flush at batch_records pending (N) or once the oldest is max_age_s old (T).
 * Call right after open, before the flush thread starts.
 *   GT_OK, or GT_ERR_INVAL (NULL, 0 batch/age, batch > buffer; nothing changes) */
gt_status   gt_storage_set_batch(gt_storage *storage, size_t batch_records, unsigned max_age_s);

/* gt_storage_open_ops over the real directory `dir`, default 1 MB buffer. */
gt_status   gt_storage_open(const char *dir, uint64_t now_us, gt_storage **storage_out,
                            gt_storage_open_info *info_out);

/* gt_storage_open with a pending buffer of pending_capacity records instead
 * of 1 MB (storage_main -c, for the small-test-cap outage run). 0 means
 * GT_PENDING_MAX_RECORDS, as in gt_storage_open_args. */
gt_status   gt_storage_open_cap(const char *dir, uint64_t now_us, size_t pending_capacity,
                                gt_storage **storage_out, gt_storage_open_info *info_out);

/* Event flags: one bit each, OR'd into *events_out; the caller logs each one. */
/* From gt_storage_append: */
#define GT_STORAGE_EV_SEQ_REJECTED 0x1u   /* a duplicate or old seq: log seq_rejected */
#define GT_STORAGE_EV_RECOVERY_GAP 0x2u   /* seqs were missing: log recovery_gap */
/* From gt_storage_flush: */
#define GT_STORAGE_EV_WRITE_ERROR  0x4u   /* write or truncate failed: storage_write_error */
#define GT_STORAGE_EV_FSYNC_ERROR  0x8u   /* fsync failed: fsync_error */
#define GT_STORAGE_EV_DEGRADED     0x10u  /* just became degraded: storage_degraded */
#define GT_STORAGE_EV_RECOVERED    0x20u  /* first good flush after degraded: storage_recovered */
/* From gt_storage_append, buffer filling: */
#define GT_STORAGE_EV_BACKLOG      0x40u  /* just crossed 50/75/90% going up: storage_backlog */
#define GT_STORAGE_EV_QUEUE_FULL   0x80u  /* first refusal while full: storage_degraded */
/* From gt_storage_rollover: */
#define GT_STORAGE_EV_ROLLOVER             0x100u  /* a new day's segment was created */
#define GT_STORAGE_EV_SEGMENT_CREATE_ERROR 0x200u  /* it could not be: segment_create_error */
#define GT_STORAGE_EV_RETENTION_SKIPPED    0x400u  /* clock unsynced: retention_skipped */
#define GT_STORAGE_EV_RETENTION_ERROR      0x800u  /* an old segment could not be deleted */

#define GT_RETENTION_DAYS 30   /* segments kept: today and the 29 days before it */
/* From gt_storage_rx: */
#define GT_STORAGE_EV_BAD_MESSAGE          0x1000u /* wrong length or bad bytes: ipc_bad_message */

/* How one GT_STORAGE_EV_* flag is logged. A typedef gives an existing type a
 * second name: this is gt_log_event from gt_log.h. */
typedef gt_log_event gt_storage_event;

/* Describe exactly one flag. GT_ERR_INVAL for 0, an unknown bit, several bits,
 * or NULL out; *out untouched on failure. */
gt_status   gt_storage_event_describe(unsigned flag, gt_storage_event *out);

/* Accept one 24 B record from storage.sock into the pending buffer.
 * now_ms (monotonic) starts its flush clock.
 *   GT_OK          accepted; + RECOVERY_GAP if a GAP record went in before it
 *   GT_ERR_CORRUPT refused: SEQ_REJECTED (old seq) or no event (bad bytes)
 *   GT_ERR_FULL    refused, no room; + QUEUE_FULL on the first refusal
 *   GT_ERR_INVAL   NULL storage or record
 * Nothing is stored on a refusal. + BACKLOG when crossing 50/75/90%.
 * *events_out is set to 0 first; NULL to ignore. */
gt_status   gt_storage_append(gt_storage *storage, const uint8_t record[GT_REC_SIZE],
                              uint64_t now_ms, unsigned *events_out);
/* What to do with the hub's connection after one received frame. */
typedef enum {
    GT_RX_KEEP,    /* go on reading from it */
    GT_RX_CLOSE    /* close it; the hub reconnects and gets a fresh seq_resume */
} gt_rx_action;

/* Handle one frame from storage.sock. `len` is recv()'s signed return value;
 * recv() into a GT_REC_SIZE + 1 buffer so an oversized frame shows as 25.
 *   len -1 or 0   CLOSE, no event (disconnect)
 *   len != 24     CLOSE + BAD_MESSAGE
 *   len 24        append: bad bytes are CLOSE + BAD_MESSAGE, else KEEP
 * NULL storage/buf: CLOSE. *events_out is set to 0 first; NULL to ignore. */
gt_rx_action gt_storage_rx(gt_storage *storage, const uint8_t *buf, long len,
                           uint64_t now_ms, unsigned *events_out);

/* Fill *resume_out for a newly connected hub (the last accepted seq).
 * GT_ERR_INVAL for NULL args. */
gt_status   gt_storage_resume(const gt_storage *storage, gt_resume *resume_out);

/* 1 if a flush is due (N pending, or the oldest is T old), else 0 (also NULL). */
int         gt_storage_flush_due(gt_storage *storage, uint64_t now_ms);

/* Sleep up to max_wait_ms until append makes a flush due, or gt_storage_wake.
 * Returns 1 if signalled (the signal is used up), 0 on timeout or NULL. */
int         gt_storage_wait_due(gt_storage *storage, unsigned max_wait_ms);

/* Wake a waiting flush thread at once. Not safe from a signal handler. NULL: no-op. */
void        gt_storage_wake(gt_storage *storage);

/* Commit every pending record to the active segment and fsync. Flush thread only.
 * A failure keeps every record pending (never lost or duplicated).
 *   GT_OK        committed (or nothing pending); + RECOVERED if was degraded
 *   GT_ERR_IO    + WRITE_ERROR or FSYNC_ERROR; + DEGRADED the first time
 *   GT_ERR_INVAL NULL storage
 * *events_out is set to 0 first; NULL to ignore. */
gt_status   gt_storage_flush(gt_storage *storage, unsigned *events_out);
/* Daily rollover and retention, called by the flush thread before each flush.
 * On a new UTC day: flush into the old segment, start today's, then delete
 * segments that are both outside the window and beyond the newest
 * retention_days (0 means GT_RETENTION_DAYS). clock_synced 0 skips all of it.
 *   GT_OK        done or nothing to do; may add ROLLOVER, RETENTION_SKIPPED,
 *                RETENTION_ERROR and flush's events
 *   GT_ERR_IO    SEGMENT_CREATE_ERROR or WRITE_ERROR; retried next call
 *   GT_ERR_INVAL NULL storage, or now_us past year 9999
 * *events_out is set to 0 first; NULL to ignore. */
gt_status   gt_storage_rollover(gt_storage *storage, uint64_t now_us, int clock_synced,
                                unsigned retention_days, unsigned *events_out);

/* Clean shutdown: flush, then write the clean-shutdown marker (only if the
 * flush worked). Call once, right before gt_storage_close.
 *   GT_OK        all committed, marker on disk
 *   GT_ERR_IO    flush failed (its events), or marker failed (+ WRITE_ERROR)
 *   GT_ERR_INVAL NULL storage
 * *events_out is set to 0 first; NULL to ignore. */
gt_status   gt_storage_shutdown(gt_storage *storage, unsigned *events_out);

/* Close, free everything and destroy ctx. Writes nothing: pending records are
 * dropped (call gt_storage_shutdown first). NULL: no-op. */
void        gt_storage_close(gt_storage *storage);

#endif
