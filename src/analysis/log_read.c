/* Read the stored log as a stream of records (see log_read.h).
 *
 * Purpose: hand plant_analyze every stored record as a decoded struct
 * (verify/log_dump.c prints records as CSV text instead). It reads one
 * header and then one 24 B record at a time through the gt_file_ops seam
 * (pread at an explicit offset), so a 30-day log never has to fit in
 * memory and tests can use tests/fake_file.h. */
#include "log_read.h"

#include <string.h>

#include "storage.h"

/* Read one segment: check its header, then hand each good record to fn.
 * Returns GT_ERR_IO if the file couldn't be opened, sized or read. */
static gt_status read_one_segment(const gt_file_ops *ops, void *ctx, const char *name,
                                  gt_log_record_fn fn, void *fn_ctx,
                                  gt_log_read_report *report)
{
    int handle = -1;
    if (ops->open(ctx, name, 0, &handle) != GT_OK) {
        return GT_ERR_IO;
    }
    uint64_t file_size = 0;
    gt_status status = ops->size(ctx, handle, &file_size);
    if (status != GT_OK) {
        ops->close(ctx, handle);
        return GT_ERR_IO;
    }
    report->segments++;

    uint8_t header_bytes[GT_SEG_HEADER_SZ];
    gt_seg_header header;
    if (file_size < GT_SEG_HEADER_SZ
        || ops->pread(ctx, handle, 0, header_bytes, sizeof header_bytes) != GT_OK
        || gt_seg_header_decode(header_bytes, &header) != GT_OK) {
        report->bad_segments++;
        ops->close(ctx, handle);
        return GT_OK;
    }

    uint64_t offset = GT_SEG_HEADER_SZ;
    /* Invariant: every whole record in [GT_SEG_HEADER_SZ, offset) was
     * either handed to fn or counted as bad. */
    while (offset + GT_REC_SIZE <= file_size && !report->stopped) {
        uint8_t record_bytes[GT_REC_SIZE];
        if (ops->pread(ctx, handle, offset, record_bytes, sizeof record_bytes) != GT_OK) {
            status = GT_ERR_IO;
            break;
        }
        gt_record record;
        if (gt_record_decode(record_bytes, &record) != GT_OK) {
            report->bad_records++;
        } else {
            report->records++;
            if (fn(fn_ctx, &record) != 0) {
                report->stopped = 1;
            }
        }
        offset += GT_REC_SIZE;
    }
    if (status == GT_OK && !report->stopped && offset < file_size) {
        report->partial_tails++;
    }
    ops->close(ctx, handle);
    return status;
}

gt_status gt_log_read_dir_ops(const gt_file_ops *ops, void *ctx, gt_log_record_fn fn,
                              void *fn_ctx, gt_log_read_report *report_out)
{
    if (ops == NULL || fn == NULL || report_out == NULL) {
        return GT_ERR_INVAL;
    }
    gt_log_read_report report;
    memset(&report, 0, sizeof report);

    char segments[GT_FILE_LIST_MAX][GT_FILE_NAME_MAX];
    size_t segment_count = 0;
    int marker_present = 0;   /* not used: the marker says nothing about the records */
    gt_status status = gt_storage_list_segments(ops, ctx, segments, &segment_count,
                                                &marker_present);
    /* Invariant: segments[0 .. segment_index - 1] have been read, oldest first. */
    for (size_t segment_index = 0;
         status == GT_OK && !report.stopped && segment_index < segment_count; segment_index++) {
        status = read_one_segment(ops, ctx, segments[segment_index], fn, fn_ctx, &report);
    }
    if (status != GT_OK) {
        return GT_ERR_IO;
    }
    *report_out = report;
    return GT_OK;
}
