/* The offline log dumper (see log_dump.h).
 *
 * Purpose: show what the log on disk holds, one CSV line per record, so a
 * person or a script can read the stored times and values (the PF-23 check
 * on the Pi; later soak_report.sh and the analysis engine). It reads the
 * segments through the file seam, oldest first, with the same reader as
 * log_verify (verify_read.h), and stops at the first record it can't read.
 *
 * Read-only: it opens, sizes and reads, and never writes, cuts, renames
 * or deletes anything. */
#include "log_dump.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "storage.h"
#include "verify_read.h"

/* The type's name in a line: DATA or GAP (gt_record_decode accepts no
 * other type). */
static const char *type_name(uint8_t type)
{
    return type == GT_REC_GAP ? "GAP" : "DATA";
}

/* The sensor's name in a line: all (a storage GAP), light, soil, or
 * unknown for an id no sensor uses. */
static const char *sensor_name(uint8_t sensor_id)
{
    switch (sensor_id) {
    case GT_SENSOR_ALL:   return "all";
    case GT_SENSOR_LIGHT: return "light";
    case GT_SENSOR_SOIL:  return "soil";
    default:              return "unknown";
    }
}

/* Format one record's line (see log_dump.h). The line is built in a local
 * buffer first and copied out only if it fits whole, so buf is either the
 * full line or untouched. snprintf returns how long the text would have
 * been with unlimited room, which is how a line that didn't fit is spotted. */
gt_status gt_dump_format_record(const char *segment, const gt_record *record, char *buf,
                                size_t size)
{
    if (segment == NULL || record == NULL || buf == NULL || size == 0) {
        return GT_ERR_INVAL;
    }
    char line[GT_DUMP_LINE_MAX];
    int length = snprintf(line, sizeof line, "%s,%" PRIu32 ",%s,%s,%" PRIu64 ",%" PRIu32,
                          segment, record->seq, type_name(record->type),
                          sensor_name(record->sensor_id), record->timestamp_us, record->value);
    /* length + 1 for the '\0' that ends the text. */
    if (length < 0 || (size_t)length >= sizeof line || (size_t)length + 1 > size) {
        return GT_ERR_INVAL;
    }
    memcpy(buf, line, (size_t)length + 1);
    return GT_OK;
}

/* Record where the dump stopped and why. */
static void stop_at(gt_dump_report *report, const char *failure, const char *segment,
                    uint64_t offset)
{
    report->failure = failure;
    memcpy(report->failed_segment, segment, GT_FILE_NAME_MAX);
    report->failed_offset = offset;
}

/* Emit one line per record in one segment's bytes, stopping (and
 * reporting) at a bad header, a bad record or a partial tail. */
static void dump_segment(const char *name, const uint8_t *bytes, size_t len,
                         gt_dump_emit_fn emit, void *emit_ctx, gt_dump_report *report)
{
    gt_seg_header header;
    if (len < GT_SEG_HEADER_SZ || gt_seg_header_decode(bytes, &header) != GT_OK) {
        stop_at(report, GT_VERIFY_BAD_HEADER, name, 0);
        return;
    }
    size_t offset = GT_SEG_HEADER_SZ;
    /* Invariant: every whole record in bytes [GT_SEG_HEADER_SZ, offset) was
     * decoded and emitted, in order. */
    while (offset < len) {
        if (len - offset < GT_REC_SIZE) {
            stop_at(report, GT_VERIFY_PARTIAL_TAIL, name, offset);
            return;
        }
        gt_record record;
        char line[GT_DUMP_LINE_MAX];
        if (gt_record_decode(&bytes[offset], &record) != GT_OK
            || gt_dump_format_record(name, &record, line, sizeof line) != GT_OK) {
            stop_at(report, GT_VERIFY_BAD_RECORD, name, offset);
            return;
        }
        emit(emit_ctx, line);
        report->records++;
        offset += GT_REC_SIZE;
    }
}

/* Dump every segment, oldest first (see log_dump.h). */
gt_status gt_dump_dir_ops(const gt_file_ops *ops, void *ctx, gt_dump_emit_fn emit,
                          void *emit_ctx, gt_dump_report *report_out)
{
    if (ops == NULL || emit == NULL || report_out == NULL) {
        return GT_ERR_INVAL;
    }
    gt_dump_report report;
    memset(&report, 0, sizeof report);

    char segments[GT_FILE_LIST_MAX][GT_FILE_NAME_MAX];
    size_t segment_count = 0;
    int marker_present = 0;   /* not used: the marker says nothing about the records */
    gt_status status = gt_storage_list_segments(ops, ctx, segments, &segment_count,
                                                &marker_present);

    /* Invariant: segments[0 .. segment_index - 1] were dumped whole, in order. */
    for (size_t segment_index = 0;
         status == GT_OK && report.failure == NULL && segment_index < segment_count;
         segment_index++) {
        uint8_t *bytes = NULL;
        size_t len = 0;
        status = gt_verify_read_segment(ops, ctx, segments[segment_index], &bytes, &len);
        if (status == GT_OK) {
            report.segments++;
            dump_segment(segments[segment_index], bytes, len, emit, emit_ctx, &report);
        }
        free(bytes);
    }
    if (status == GT_OK) {
        *report_out = report;
    }
    return status;
}
