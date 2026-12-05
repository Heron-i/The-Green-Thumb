#ifndef LOG_READ_H
#define LOG_READ_H

#include <stddef.h>
#include <stdint.h>
#include "ipc.h"
#include "log_record.h"
#include "storage_io.h"

/* The stored log as a stream of records, for the offline tools that need
 * the values as numbers (plant_analyze; SoakTargets.md V10). log_verify
 * checks the log and log_dump prints it as CSV; this only reads it,
 * oldest segment first, and hands
 * each good record to a callback in file order.
 *
 * Unlike the verifier it doesn't stop at damage: analysis wants every
 * reading it can get. A segment with a bad header is skipped whole, a
 * record that fails gt_record_decode (bad magic, version or CRC) is
 * skipped on its own (records are a fixed 24 B, so the next one is still
 * found), and a partial record at a segment's end is ignored. All three
 * are counted in the report. Run it with storage stopped, or the newest
 * segment may end mid-batch. Never writes. */

/* Called once per good record, in log order. `record` is valid only during
 * the call. Return 0 to go on, anything else to stop reading early. */
typedef int (*gt_log_record_fn)(void *fn_ctx, const gt_record *record);

typedef struct {
    size_t   segments;        /* segment files read */
    size_t   bad_segments;    /* skipped for a bad header */
    uint64_t records;         /* good records handed to the callback */
    uint64_t bad_records;     /* skipped: failed decode */
    uint64_t partial_tails;   /* segments that ended in a partial record */
    int      stopped;         /* 1 if the callback asked to stop */
} gt_log_read_report;

/* Read every segment in the directory behind ops/ctx (the caller keeps
 * ctx), calling fn for each good record.
 *   GT_OK         the read ran; *report_out says what it found
 *   GT_ERR_IO     the directory couldn't be listed or a segment read
 *   GT_ERR_INVAL  NULL ops, fn or report_out
 * *report_out is untouched unless GT_OK. */
gt_status gt_log_read_dir_ops(const gt_file_ops *ops, void *ctx, gt_log_record_fn fn,
                              void *fn_ctx, gt_log_read_report *report_out);

#endif
