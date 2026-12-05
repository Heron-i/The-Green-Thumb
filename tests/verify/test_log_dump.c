/* Unit tests for the offline log dumper (src/verify/log_dump.c):
 * gt_dump_format_record and gt_dump_dir_ops.
 *
 * Purpose: prove the dumper prints every stored record as one CSV line with
 * its real timestamp and value (the PF-23 check on the Pi reads the stored
 * times from it), segment after segment, oldest first; that it stops at a
 * partial tail after printing the good records before it; and that it only
 * ever reads. Segments are written into tests/fake_file.h by hand, as in
 * test_log_verify.c. Run under make test / asan / memcheck. Implements
 * LDP-01 through LDP-06. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "fake_file.h"
#include "log_dump.h"
#include "log_record.h"

#define DAY_25 "log-20261025.bin"
#define DAY_26 "log-20261026.bin"
#define RECORD_OFFSET(record_index) (GT_SEG_HEADER_SZ + (record_index) * GT_REC_SIZE)
#define MAX_SPECS 8
#define MAX_LINES 16

static fake_fs fs;   /* static: a fake_fs is about 70 KB (see fake_file.h) */

/* Every line the dumper emitted, in order. */
typedef struct {
    char lines[MAX_LINES][GT_DUMP_LINE_MAX];
    int  count;
} line_capture;

static line_capture captured;

/* One record to write. */
typedef struct {
    uint8_t  type;
    uint8_t  sensor_id;
    uint32_t seq;
    uint64_t timestamp_us;
    uint32_t value;
} record_spec;

/* The emit callback for tests: store the line. */
static void capture_line(void *emit_ctx, const char *line)
{
    line_capture *capture = emit_ctx;
    if (capture->count >= MAX_LINES) {
        return;
    }
    strncpy(capture->lines[capture->count], line, GT_DUMP_LINE_MAX - 1);
    capture->count++;
}

/* Write a header and the records in `specs` into the fake as `name`, plus
 * `tail_bytes` stray bytes after them. */
static void put_segment(const char *name, const record_spec *specs, size_t spec_count,
                        size_t tail_bytes)
{
    uint8_t segment[RECORD_OFFSET(MAX_SPECS) + GT_REC_SIZE];
    const gt_seg_header header = { .created_at_us = 1000 };
    memset(segment, 0xA7, sizeof segment);
    CHECK_EQ(gt_seg_header_encode(&header, segment), GT_OK);
    /* Invariant: specs[0..spec_index-1] are encoded at their offsets. */
    for (size_t spec_index = 0; spec_index < spec_count; spec_index++) {
        const gt_record record = {
            .type = specs[spec_index].type, .sensor_id = specs[spec_index].sensor_id,
            .seq = specs[spec_index].seq, .timestamp_us = specs[spec_index].timestamp_us,
            .value = specs[spec_index].value,
        };
        CHECK_EQ(gt_record_encode(&record, &segment[RECORD_OFFSET(spec_index)]), GT_OK);
    }
    CHECK_EQ(fake_fs_put(&fs, name, segment, RECORD_OFFSET(spec_count) + tail_bytes), GT_OK);
}

/* Dump the fake directory into `captured`, checking the call itself works
 * and that nothing was written, renamed, cut or deleted. */
static gt_dump_report dump(const gt_file_ops *ops)
{
    gt_dump_report report;
    memset(&report, 0x5A, sizeof report);
    memset(&captured, 0, sizeof captured);
    CHECK_EQ(gt_dump_dir_ops(ops, &fs, capture_line, &captured, &report), GT_OK);
    CHECK_EQ(fs.pwrite_calls, 0);
    CHECK_EQ(fs.ftruncate_calls, 0);
    CHECK_EQ(fs.rename_calls, 0);
    CHECK_EQ(fs.unlink_calls, 0);
    CHECK_EQ(fake_fs_open_handles(&fs), 0);
    return report;
}

/* 1 if line number `line_index` was captured and equals `expected`. */
static int line_is(int line_index, const char *expected)
{
    return line_index < captured.count && strcmp(captured.lines[line_index], expected) == 0;
}

/* ---- LDP-01: a DATA record formats as one CSV line ----
 * A light reading of 412 with seq 7, read at 1764115200123456 µs. */
static void test_ldp01_data_line(void)
{
    const gt_record record = { .type = GT_REC_DATA, .sensor_id = GT_SENSOR_LIGHT, .seq = 7,
                               .timestamp_us = 1764115200123456ull, .value = 412 };
    char line[GT_DUMP_LINE_MAX];
    CHECK_EQ(gt_dump_format_record(DAY_26, &record, line, sizeof line), GT_OK);
    CHECK(strcmp(line, "log-20261026.bin,7,DATA,light,1764115200123456,412") == 0);
}

/* ---- LDP-02: a GAP record formats with its count ----
 * A soil GAP of 30 readings, and a storage GAP (sensor "all") of 3. */
static void test_ldp02_gap_line(void)
{
    const gt_record soil_gap = { .type = GT_REC_GAP, .sensor_id = GT_SENSOR_SOIL, .seq = 40,
                                 .timestamp_us = 2000, .value = 30 };
    const gt_record storage_gap = { .type = GT_REC_GAP, .sensor_id = GT_SENSOR_ALL, .seq = 3,
                                    .timestamp_us = 1500, .value = 3 };
    char line[GT_DUMP_LINE_MAX];
    CHECK_EQ(gt_dump_format_record(DAY_26, &soil_gap, line, sizeof line), GT_OK);
    CHECK(strcmp(line, "log-20261026.bin,40,GAP,soil,2000,30") == 0);
    CHECK_EQ(gt_dump_format_record(DAY_26, &storage_gap, line, sizeof line), GT_OK);
    CHECK(strcmp(line, "log-20261026.bin,3,GAP,all,1500,3") == 0);
}

/* ---- LDP-03: two segments dump oldest first, in order ----
 * Two records on the 25th, then three on the 26th (one a GAP): five lines,
 * the 25th's first, each with its own segment name. */
static void test_ldp03_two_segments_in_order(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    const record_spec day25[] = {
        { GT_REC_DATA, GT_SENSOR_LIGHT, 1, 1000000, 100 },
        { GT_REC_DATA, GT_SENSOR_LIGHT, 2, 2000000, 101 },
    };
    const record_spec day26[] = {
        { GT_REC_DATA, GT_SENSOR_SOIL, 3, 3000000, 512 },
        { GT_REC_GAP, GT_SENSOR_LIGHT, 4, 4000000, 2 },
        { GT_REC_DATA, GT_SENSOR_LIGHT, 6, 6000000, 102 },
    };
    put_segment(DAY_26, day26, 3, 0);   /* put second: the dump must still sort by name */
    put_segment(DAY_25, day25, 2, 0);
    gt_dump_report report = dump(ops);

    CHECK(report.failure == NULL);
    CHECK_EQ(report.segments, 2);
    CHECK(report.records == 5);
    CHECK_EQ(captured.count, 5);
    CHECK(line_is(0, "log-20261025.bin,1,DATA,light,1000000,100"));
    CHECK(line_is(1, "log-20261025.bin,2,DATA,light,2000000,101"));
    CHECK(line_is(2, "log-20261026.bin,3,DATA,soil,3000000,512"));
    CHECK(line_is(3, "log-20261026.bin,4,GAP,light,4000000,2"));
    CHECK(line_is(4, "log-20261026.bin,6,DATA,light,6000000,102"));
}

/* ---- LDP-04: a partial tail stops the dump after the good records ----
 * Two records then 10 stray bytes (storage caught mid-write): both records
 * are emitted, then the report names the tail and where it starts. */
static void test_ldp04_partial_tail_stops(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    const record_spec day26[] = {
        { GT_REC_DATA, GT_SENSOR_LIGHT, 1, 1000000, 100 },
        { GT_REC_DATA, GT_SENSOR_LIGHT, 2, 2000000, 101 },
    };
    put_segment(DAY_26, day26, 2, 10);
    gt_dump_report report = dump(ops);

    CHECK_EQ(captured.count, 2);
    CHECK(report.records == 2);
    CHECK(report.failure != NULL && strcmp(report.failure, GT_VERIFY_PARTIAL_TAIL) == 0);
    CHECK(strcmp(report.failed_segment, DAY_26) == 0);
    CHECK(report.failed_offset == RECORD_OFFSET(2));
}

/* ---- LDP-05: an empty directory emits nothing ---- */
static void test_ldp05_empty_dir(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    gt_dump_report report = dump(ops);

    CHECK_EQ(captured.count, 0);
    CHECK_EQ(report.segments, 0);
    CHECK(report.records == 0);
    CHECK(report.failure == NULL);
    CHECK(strcmp(report.failed_segment, "") == 0);
}

/* ---- LDP-06: NULL args and a short buffer are rejected ----
 * The dump with a NULL ops, emit or report is GT_ERR_INVAL and leaves the
 * report untouched; formatting into a too-small buffer is GT_ERR_INVAL and
 * leaves the buffer untouched. */
static void test_ldp06_bad_args(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    gt_dump_report report, untouched;
    memset(&report, 0x5A, sizeof report);
    memset(&untouched, 0x5A, sizeof untouched);
    CHECK_EQ(gt_dump_dir_ops(NULL, &fs, capture_line, &captured, &report), GT_ERR_INVAL);
    CHECK_EQ(gt_dump_dir_ops(ops, &fs, NULL, &captured, &report), GT_ERR_INVAL);
    CHECK_EQ(gt_dump_dir_ops(ops, &fs, capture_line, &captured, NULL), GT_ERR_INVAL);
    CHECK(memcmp(&report, &untouched, sizeof report) == 0);

    const gt_record record = { .type = GT_REC_DATA, .sensor_id = GT_SENSOR_LIGHT, .seq = 7,
                               .timestamp_us = 1764115200123456ull, .value = 412 };
    char line[GT_DUMP_LINE_MAX];
    char small[16];
    memset(small, 'z', sizeof small);
    CHECK_EQ(gt_dump_format_record(DAY_26, &record, small, sizeof small), GT_ERR_INVAL);
    CHECK_EQ(small[0], 'z');
    CHECK_EQ(gt_dump_format_record(NULL, &record, line, sizeof line), GT_ERR_INVAL);
    CHECK_EQ(gt_dump_format_record(DAY_26, NULL, line, sizeof line), GT_ERR_INVAL);
    CHECK_EQ(gt_dump_format_record(DAY_26, &record, NULL, sizeof line), GT_ERR_INVAL);
    CHECK_EQ(fs.destroy_calls, 0);   /* the caller keeps ctx */
}

static const test_case_t tests[] = {
    {"LDP-01", "a DATA record formats as one CSV line", test_ldp01_data_line},
    {"LDP-02", "a GAP record formats with its count", test_ldp02_gap_line},
    {"LDP-03", "two segments dump oldest first, in order", test_ldp03_two_segments_in_order},
    {"LDP-04", "a partial tail stops after good records", test_ldp04_partial_tail_stops},
    {"LDP-05", "an empty directory emits nothing", test_ldp05_empty_dir},
    {"LDP-06", "NULL args and a short buffer rejected", test_ldp06_bad_args},
};

int main(void)
{
    return RUN_TESTS(tests);
}
