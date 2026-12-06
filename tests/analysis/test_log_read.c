/* Unit tests for the analysis log reader (src/analysis/log_read.c):
 * gt_log_read_dir_ops.
 *
 * Purpose: prove plant_analyze gets every good stored record as a decoded
 * struct, segment after segment, oldest first, and that damage is skipped
 * and counted rather than stopping the read (DESIGN.md, the Analysis row
 * "Reads a segment that ends mid-record, or a damaged record"): a record
 * that fails decode counts in bad_records, a segment with a bad header in
 * bad_segments, a stray tail shorter than a record in partial_tails. The
 * reader must never write. Segments are built byte for byte in
 * tests/fake_file.h with the real encoders, as in test_log_dump.c, then
 * damaged by flipping bits. Run under make test / asan / memcheck, so a read
 * past the end of malformed input shows up there. Implements LRD-01 through
 * LRD-13. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "fake_file.h"
#include "log_read.h"
#include "log_record.h"
#include "storage.h"

#define DAY_24 "log-20261024.bin"
#define DAY_25 "log-20261025.bin"
#define DAY_26 "log-20261026.bin"
#define RECORD_OFFSET(record_index) (GT_SEG_HEADER_SZ + (record_index) * GT_REC_SIZE)
#define MAX_SPECS    8
#define MAX_CAPTURED 16

/* Byte offsets inside a record and a header (see log_record.h). */
#define REC_OFF_MAGIC    0
#define REC_OFF_VERSION  2
#define REC_OFF_VALUE    16
#define HDR_OFF_MAGIC    0
#define HDR_OFF_REC_SIZE 6

static fake_fs fs;   /* static: a fake_fs is about 70 KB (see fake_file.h) */

/* One record to write. */
typedef struct {
    uint8_t  type;
    uint8_t  sensor_id;
    uint32_t seq;
    uint64_t timestamp_us;
    uint32_t value;
} record_spec;

/* Every record the reader handed over, copied (a record is valid only
 * during the callback). stop_after > 0 makes the callback ask to stop once
 * that many records have arrived; 0 never stops. */
typedef struct {
    gt_record records[MAX_CAPTURED];
    int       count;
    int       stop_after;
} record_capture;

static record_capture captured;

/* The record callback for tests: copy the record, then go on or stop. */
static int capture_record(void *fn_ctx, const gt_record *record)
{
    record_capture *capture = fn_ctx;
    if (capture->count < MAX_CAPTURED) {
        capture->records[capture->count] = *record;
    }
    capture->count++;
    return capture->stop_after > 0 && capture->count >= capture->stop_after;
}

/* Write a header and the records in `specs` into the fake as `name`, plus
 * `tail_bytes` stray 0xA7 bytes after them. */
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

/* Damage a file already in the fake: XOR the byte at `offset` with
 * `xor_mask`, so a magic, version, header field or CRC no longer matches. */
static void corrupt_byte(const char *name, size_t offset, uint8_t xor_mask)
{
    int slot = fake_fs_find_slot(&fs, name);
    CHECK(slot >= 0);
    if (slot < 0 || offset >= fs.files[slot].len) {
        CHECK(0);   /* a test sizing bug: nothing to damage there */
        return;
    }
    fs.files[slot].data[offset] ^= xor_mask;
}

/* Read the fake directory into `captured` (asking to stop after
 * `stop_after` records, 0 for never), checking the call itself works and
 * that nothing was written, renamed, cut or deleted. */
static gt_log_read_report read_all(const gt_file_ops *ops, int stop_after)
{
    gt_log_read_report report;
    memset(&report, 0x5A, sizeof report);
    memset(&captured, 0, sizeof captured);
    captured.stop_after = stop_after;
    CHECK_EQ(gt_log_read_dir_ops(ops, &fs, capture_record, &captured, &report), GT_OK);
    CHECK_EQ(fs.pwrite_calls, 0);
    CHECK_EQ(fs.ftruncate_calls, 0);
    CHECK_EQ(fs.rename_calls, 0);
    CHECK_EQ(fs.unlink_calls, 0);
    CHECK_EQ(fake_fs_open_handles(&fs), 0);
    CHECK_EQ(fs.destroy_calls, 0);   /* the caller keeps ctx */
    return report;
}

/* 1 if captured record `record_index` arrived and matches `spec` field by
 * field. */
static int record_is(int record_index, const record_spec *spec)
{
    if (record_index >= captured.count || record_index >= MAX_CAPTURED) {
        return 0;
    }
    const gt_record *record = &captured.records[record_index];
    return record->type == spec->type && record->sensor_id == spec->sensor_id
        && record->seq == spec->seq && record->timestamp_us == spec->timestamp_us
        && record->value == spec->value;
}

/* ---- LRD-01: DATA records decode with every field ----
 * One segment of three DATA records, light and soil: each arrives in file
 * order with its type, sensor, seq, timestamp and value, and nothing is
 * counted as damaged. */
static void test_lrd01_data_records(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    const record_spec day26[] = {
        { GT_REC_DATA, GT_SENSOR_LIGHT, 1, 1764115200123456ull, 412 },
        { GT_REC_DATA, GT_SENSOR_SOIL,  2, 1764115201000000ull, 2875 },
        { GT_REC_DATA, GT_SENSOR_LIGHT, 3, 1764115202000000ull, 0xFFFFFFFFu },
    };
    put_segment(DAY_26, day26, 3, 0);
    gt_log_read_report report = read_all(ops, 0);

    CHECK_EQ(captured.count, 3);
    CHECK(record_is(0, &day26[0]));
    CHECK(record_is(1, &day26[1]));
    CHECK(record_is(2, &day26[2]));
    CHECK_EQ(report.segments, 1);
    CHECK_EQ(report.records, 3);
    CHECK_EQ(report.bad_segments, 0);
    CHECK_EQ(report.bad_records, 0);
    CHECK_EQ(report.partial_tails, 0);
    CHECK_EQ(report.stopped, 0);
}

/* ---- LRD-02: GAP records come through with their counts ----
 * A soil GAP of 30 readings and a storage GAP (sensor "all") of 3, mixed
 * with DATA: all four arrive in order, GAPs as GAPs, none filtered out. */
static void test_lrd02_gap_records(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    const record_spec day26[] = {
        { GT_REC_DATA, GT_SENSOR_SOIL, 10, 1000000, 2900 },
        { GT_REC_GAP,  GT_SENSOR_SOIL, 11, 2000000, 30 },
        { GT_REC_GAP,  GT_SENSOR_ALL,  12, 3000000, 3 },
        { GT_REC_DATA, GT_SENSOR_SOIL, 13, 4000000, 2950 },
    };
    put_segment(DAY_26, day26, 4, 0);
    gt_log_read_report report = read_all(ops, 0);

    CHECK_EQ(captured.count, 4);
    CHECK(record_is(0, &day26[0]));
    CHECK(record_is(1, &day26[1]));
    CHECK(record_is(2, &day26[2]));
    CHECK(record_is(3, &day26[3]));
    CHECK_EQ(report.records, 4);
    CHECK_EQ(report.bad_records, 0);
}

/* ---- LRD-03: segments read oldest first, others ignored ----
 * Three segments put in the order 26, 24, 25, plus the clean-shutdown
 * marker and a .corrupt file: only the three segments are read, by name
 * order, so the 24th's record comes first. */
static void test_lrd03_segments_oldest_first(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    const record_spec day24[] = { { GT_REC_DATA, GT_SENSOR_LIGHT, 1, 1000000, 100 } };
    const record_spec day25[] = {
        { GT_REC_DATA, GT_SENSOR_LIGHT, 2, 2000000, 101 },
        { GT_REC_DATA, GT_SENSOR_SOIL,  3, 3000000, 2800 },
    };
    const record_spec day26[] = { { GT_REC_GAP, GT_SENSOR_ALL, 4, 4000000, 1 } };
    const uint8_t junk[] = { 1, 2, 3, 4, 5 };
    put_segment(DAY_26, day26, 1, 0);
    put_segment(DAY_24, day24, 1, 0);
    put_segment(DAY_25, day25, 2, 0);
    CHECK_EQ(fake_fs_put(&fs, GT_STORAGE_MARKER_NAME, junk, 0), GT_OK);
    CHECK_EQ(fake_fs_put(&fs, DAY_25 ".corrupt", junk, sizeof junk), GT_OK);
    gt_log_read_report report = read_all(ops, 0);

    CHECK_EQ(captured.count, 4);
    CHECK(record_is(0, &day24[0]));
    CHECK(record_is(1, &day25[0]));
    CHECK(record_is(2, &day25[1]));
    CHECK(record_is(3, &day26[0]));
    CHECK_EQ(report.segments, 3);
    CHECK_EQ(report.records, 4);
    CHECK_EQ(report.bad_segments, 0);
    CHECK_EQ(report.bad_records, 0);
}

/* ---- LRD-04: a bad CRC skips just that record ----
 * Three records; one value byte of the middle one is flipped, so its CRC
 * no longer matches. It is counted, and the records either side arrive. */
static void test_lrd04_bad_crc_skipped(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    const record_spec day26[] = {
        { GT_REC_DATA, GT_SENSOR_LIGHT, 1, 1000000, 100 },
        { GT_REC_DATA, GT_SENSOR_LIGHT, 2, 2000000, 101 },
        { GT_REC_DATA, GT_SENSOR_LIGHT, 3, 3000000, 102 },
    };
    put_segment(DAY_26, day26, 3, 0);
    corrupt_byte(DAY_26, RECORD_OFFSET(1) + REC_OFF_VALUE, 0x01);
    gt_log_read_report report = read_all(ops, 0);

    CHECK_EQ(captured.count, 2);
    CHECK(record_is(0, &day26[0]));
    CHECK(record_is(1, &day26[2]));
    CHECK_EQ(report.records, 2);
    CHECK_EQ(report.bad_records, 1);
    CHECK_EQ(report.bad_segments, 0);
    CHECK_EQ(report.partial_tails, 0);
}

/* ---- LRD-05: bad magic and bad version are skipped ----
 * Four records: the first has a bad magic, the third a bad version. Both
 * are counted, the second and fourth arrive. */
static void test_lrd05_bad_magic_version(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    const record_spec day26[] = {
        { GT_REC_DATA, GT_SENSOR_SOIL, 1, 1000000, 2800 },
        { GT_REC_DATA, GT_SENSOR_SOIL, 2, 2000000, 2810 },
        { GT_REC_DATA, GT_SENSOR_SOIL, 3, 3000000, 2820 },
        { GT_REC_DATA, GT_SENSOR_SOIL, 4, 4000000, 2830 },
    };
    put_segment(DAY_26, day26, 4, 0);
    corrupt_byte(DAY_26, RECORD_OFFSET(0) + REC_OFF_MAGIC, 0xFF);
    corrupt_byte(DAY_26, RECORD_OFFSET(2) + REC_OFF_VERSION, 0x02);
    gt_log_read_report report = read_all(ops, 0);

    CHECK_EQ(captured.count, 2);
    CHECK(record_is(0, &day26[1]));
    CHECK(record_is(1, &day26[3]));
    CHECK_EQ(report.records, 2);
    CHECK_EQ(report.bad_records, 2);
}

/* ---- LRD-06: a bad header skips the whole segment ----
 * The 24th has a bad header magic and the 26th the wrong record_size; the
 * 25th between them is good. Both bad segments are counted and none of
 * their records arrive; the 25th is read in full. */
static void test_lrd06_bad_header_skipped(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    const record_spec day24[] = { { GT_REC_DATA, GT_SENSOR_LIGHT, 1, 1000000, 100 } };
    const record_spec day25[] = {
        { GT_REC_DATA, GT_SENSOR_LIGHT, 2, 2000000, 101 },
        { GT_REC_DATA, GT_SENSOR_LIGHT, 3, 3000000, 102 },
    };
    const record_spec day26[] = { { GT_REC_DATA, GT_SENSOR_LIGHT, 4, 4000000, 103 } };
    put_segment(DAY_24, day24, 1, 0);
    put_segment(DAY_25, day25, 2, 0);
    put_segment(DAY_26, day26, 1, 0);
    corrupt_byte(DAY_24, HDR_OFF_MAGIC, 0x20);
    corrupt_byte(DAY_26, HDR_OFF_REC_SIZE, 0x08);
    gt_log_read_report report = read_all(ops, 0);

    CHECK_EQ(captured.count, 2);
    CHECK(record_is(0, &day25[0]));
    CHECK(record_is(1, &day25[1]));
    CHECK_EQ(report.segments, 3);
    CHECK_EQ(report.bad_segments, 2);
    CHECK_EQ(report.records, 2);
    CHECK_EQ(report.bad_records, 0);
}

/* ---- LRD-07: a file shorter than a header is a bad segment ----
 * A 0-byte and a 10-byte segment (cut before the header was whole), then a
 * good one: the short two are counted as bad segments without reading past
 * their end, and the good one is read. */
static void test_lrd07_short_segment(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    const uint8_t partial_header[10] = { 'G', 'T', 'L', 'G', 1, 0, GT_REC_SIZE, 0, 0, 0 };
    const record_spec day26[] = { { GT_REC_DATA, GT_SENSOR_SOIL, 1, 1000000, 2800 } };
    CHECK_EQ(fake_fs_put(&fs, DAY_24, partial_header, 0), GT_OK);
    CHECK_EQ(fake_fs_put(&fs, DAY_25, partial_header, sizeof partial_header), GT_OK);
    put_segment(DAY_26, day26, 1, 0);
    gt_log_read_report report = read_all(ops, 0);

    CHECK_EQ(captured.count, 1);
    CHECK(record_is(0, &day26[0]));
    CHECK_EQ(report.segments, 3);
    CHECK_EQ(report.bad_segments, 2);
    CHECK_EQ(report.records, 1);
    CHECK_EQ(report.partial_tails, 0);
}

/* ---- LRD-08: a partial tail is counted, reading goes on ----
 * The 25th has two records then 10 stray bytes (storage cut mid-write);
 * the 26th has one record. All three records arrive and one partial tail
 * is counted. */
static void test_lrd08_partial_tail(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    const record_spec day25[] = {
        { GT_REC_DATA, GT_SENSOR_LIGHT, 1, 1000000, 100 },
        { GT_REC_DATA, GT_SENSOR_LIGHT, 2, 2000000, 101 },
    };
    const record_spec day26[] = { { GT_REC_DATA, GT_SENSOR_LIGHT, 3, 3000000, 102 } };
    put_segment(DAY_25, day25, 2, 10);
    put_segment(DAY_26, day26, 1, 0);
    gt_log_read_report report = read_all(ops, 0);

    CHECK_EQ(captured.count, 3);
    CHECK(record_is(0, &day25[0]));
    CHECK(record_is(1, &day25[1]));
    CHECK(record_is(2, &day26[0]));
    CHECK_EQ(report.segments, 2);
    CHECK_EQ(report.records, 3);
    CHECK_EQ(report.partial_tails, 1);
    CHECK_EQ(report.bad_records, 0);
}

/* ---- LRD-09: header-only or a whole bad record isn't a tail ----
 * The 25th is a header with no records; the 26th has one record then 24
 * stray bytes, a whole record's worth. Neither is a partial tail: the
 * header-only segment is just empty, and the 24 bytes fail decode (type
 * 0xA7) so they count as one bad record. */
static void test_lrd09_not_partial_tails(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    const record_spec day26[] = { { GT_REC_DATA, GT_SENSOR_SOIL, 1, 1000000, 2800 } };
    put_segment(DAY_25, NULL, 0, 0);
    put_segment(DAY_26, day26, 1, GT_REC_SIZE);
    gt_log_read_report report = read_all(ops, 0);

    CHECK_EQ(captured.count, 1);
    CHECK(record_is(0, &day26[0]));
    CHECK_EQ(report.segments, 2);
    CHECK_EQ(report.bad_segments, 0);
    CHECK_EQ(report.records, 1);
    CHECK_EQ(report.bad_records, 1);
    CHECK_EQ(report.partial_tails, 0);
}

/* ---- LRD-10: an empty directory reads nothing ---- */
static void test_lrd10_empty_dir(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    gt_log_read_report report = read_all(ops, 0);

    CHECK_EQ(captured.count, 0);
    CHECK_EQ(report.segments, 0);
    CHECK_EQ(report.bad_segments, 0);
    CHECK_EQ(report.records, 0);
    CHECK_EQ(report.bad_records, 0);
    CHECK_EQ(report.partial_tails, 0);
    CHECK_EQ(report.stopped, 0);
    CHECK_EQ(fs.open_calls, 0);
}

/* ---- LRD-11: the callback can stop the read early ----
 * The 25th has three records and a partial tail, the 26th one more. The
 * callback stops after two: stopped is set, records is 2, the tail isn't
 * counted (it was never reached) and the 26th is never opened. */
static void test_lrd11_callback_stops(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    const record_spec day25[] = {
        { GT_REC_DATA, GT_SENSOR_LIGHT, 1, 1000000, 100 },
        { GT_REC_DATA, GT_SENSOR_LIGHT, 2, 2000000, 101 },
        { GT_REC_DATA, GT_SENSOR_LIGHT, 3, 3000000, 102 },
    };
    const record_spec day26[] = { { GT_REC_DATA, GT_SENSOR_LIGHT, 4, 4000000, 103 } };
    put_segment(DAY_25, day25, 3, 10);
    put_segment(DAY_26, day26, 1, 0);
    gt_log_read_report report = read_all(ops, 2);

    CHECK_EQ(captured.count, 2);
    CHECK(record_is(0, &day25[0]));
    CHECK(record_is(1, &day25[1]));
    CHECK_EQ(report.stopped, 1);
    CHECK_EQ(report.records, 2);
    CHECK_EQ(report.segments, 1);
    CHECK_EQ(report.partial_tails, 0);
    CHECK_EQ(fs.open_calls, 1);
}

/* ---- LRD-12: a failed list or open is GT_ERR_IO ----
 * The directory listing fails, then (separately) opening the second of
 * two segments fails: both return GT_ERR_IO, leave the report untouched
 * and leave no handle open. */
static void test_lrd12_io_errors(void)
{
    const record_spec day25[] = { { GT_REC_DATA, GT_SENSOR_LIGHT, 1, 1000000, 100 } };
    const record_spec day26[] = { { GT_REC_DATA, GT_SENSOR_LIGHT, 2, 2000000, 101 } };
    gt_log_read_report report, untouched;
    memset(&untouched, 0x5A, sizeof untouched);
    memset(&captured, 0, sizeof captured);   /* never stop early: reach the failing open */

    const gt_file_ops *ops = fake_fs_ops(&fs);
    put_segment(DAY_25, day25, 1, 0);
    fs.fail_list_call = 1;
    memset(&report, 0x5A, sizeof report);
    CHECK_EQ(gt_log_read_dir_ops(ops, &fs, capture_record, &captured, &report), GT_ERR_IO);
    CHECK(memcmp(&report, &untouched, sizeof report) == 0);
    CHECK_EQ(fake_fs_open_handles(&fs), 0);

    ops = fake_fs_ops(&fs);
    put_segment(DAY_25, day25, 1, 0);
    put_segment(DAY_26, day26, 1, 0);
    fs.fail_open_call = 2;
    memset(&report, 0x5A, sizeof report);
    CHECK_EQ(gt_log_read_dir_ops(ops, &fs, capture_record, &captured, &report), GT_ERR_IO);
    CHECK(memcmp(&report, &untouched, sizeof report) == 0);
    CHECK_EQ(fs.open_calls, 2);
    CHECK_EQ(fake_fs_open_handles(&fs), 0);
}

/* ---- LRD-13: NULL ops, fn or report is GT_ERR_INVAL ----
 * Each leaves the report untouched and never destroys the caller's ctx. */
static void test_lrd13_bad_args(void)
{
    const gt_file_ops *ops = fake_fs_ops(&fs);
    gt_log_read_report report, untouched;
    memset(&report, 0x5A, sizeof report);
    memset(&untouched, 0x5A, sizeof untouched);
    memset(&captured, 0, sizeof captured);
    CHECK_EQ(gt_log_read_dir_ops(NULL, &fs, capture_record, &captured, &report), GT_ERR_INVAL);
    CHECK_EQ(gt_log_read_dir_ops(ops, &fs, NULL, &captured, &report), GT_ERR_INVAL);
    CHECK_EQ(gt_log_read_dir_ops(ops, &fs, capture_record, &captured, NULL), GT_ERR_INVAL);
    CHECK(memcmp(&report, &untouched, sizeof report) == 0);
    CHECK_EQ(fs.list_calls, 0);
    CHECK_EQ(fs.destroy_calls, 0);
}

static const test_case_t tests[] = {
    {"LRD-01", "DATA records decode with every field", test_lrd01_data_records},
    {"LRD-02", "GAP records come through with counts", test_lrd02_gap_records},
    {"LRD-03", "segments read oldest first, others ignored", test_lrd03_segments_oldest_first},
    {"LRD-04", "a bad CRC skips just that record", test_lrd04_bad_crc_skipped},
    {"LRD-05", "bad magic and bad version are skipped", test_lrd05_bad_magic_version},
    {"LRD-06", "a bad header skips the whole segment", test_lrd06_bad_header_skipped},
    {"LRD-07", "a file shorter than a header is bad", test_lrd07_short_segment},
    {"LRD-08", "a partial tail is counted, reading goes on", test_lrd08_partial_tail},
    {"LRD-09", "header-only or whole bad record: no tail", test_lrd09_not_partial_tails},
    {"LRD-10", "an empty directory reads nothing", test_lrd10_empty_dir},
    {"LRD-11", "the callback can stop the read early", test_lrd11_callback_stops},
    {"LRD-12", "a failed list or open is GT_ERR_IO", test_lrd12_io_errors},
    {"LRD-13", "NULL ops, fn or report is GT_ERR_INVAL", test_lrd13_bad_args},
};

int main(void)
{
    return RUN_TESTS(tests);
}
