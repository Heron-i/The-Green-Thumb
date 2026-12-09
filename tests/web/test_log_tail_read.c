/* Unit tests for following the live log (src/web/log_tail.c):
 * gt_log_tail_pass_ops reading new records pass after pass.
 *
 * Purpose: the web dashboard analyses the readings stored since its last look,
 * every 10 s, without re-reading the whole log and without ever handing a
 * record to the analysis twice. The rules (log_tail.h):
 *   - a pass hands over every whole record past the cursor, in file order,
 *     and moves the cursor past them (offset, last_seq, last_timestamp_us);
 *   - records storage appends between passes come out on the next pass;
 *   - at most max_records records per pass (pass.more = 1 when it stopped
 *     early), and the next pass carries on from exactly there;
 *   - a tail can start from a saved cursor;
 *   - the tail never writes, cuts, renames or deletes, and closes every
 *     file (checked on every pass by tail_run_pass).
 * Segments are built byte by byte in tests/fake_file.h with the real
 * encoders. Run under make test / asan / memcheck. Implements NTR-01
 * through NTR-07. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "fake_file.h"
#include "log_tail.h"
#include "log_tail_harness.h"

/* ---- NTR-01: one pass reads every record, in order ----
 * A segment with records 1..5: all five come out with their fields, and
 * the cursor ends after the 5th (offset of record 5, last_seq 5). */
static void test_ntr01_reads_all_in_order(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 5u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);

    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(pass.records, 5u);
    CHECK_EQ(pass.more, 0);
    CHECK_EQ(pass.partial_tail, 0);
    CHECK(tail_captured_run(0, 1u, 5u));
    CHECK(strcmp(tail.cursor.segment, TAIL_DAY_24) == 0);
    CHECK_EQ(tail.cursor.offset, TAIL_RECORD_OFFSET(5));
    CHECK_EQ(tail.cursor.has_seq, 1);
    CHECK_EQ(tail.cursor.last_seq, 5u);
    CHECK_EQ(tail.cursor.last_timestamp_us, tail_record(5u).timestamp_us);
    CHECK_EQ(tail.records, 5u);
}

/* ---- NTR-02: a pass with nothing new hands over nothing ----
 * After reading records 1..3, a second pass finds no new bytes: 0
 * records, cursor unchanged. */
static void test_ntr02_nothing_new(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 3u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);
    tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(pass.records, 0u);
    CHECK_EQ(tail_captured.count, 3u);
    CHECK_EQ(tail.cursor.offset, TAIL_RECORD_OFFSET(3));
}

/* ---- NTR-03: records appended between passes come out next pass ----
 * Records 1..3, a pass; storage appends 4..6; the next pass hands over
 * exactly 4..6, so 1..6 each arrive once. */
static void test_ntr03_appended_records(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 3u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);
    tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    tail_append(TAIL_DAY_24, 4u, 3u);
    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(pass.records, 3u);
    CHECK_EQ(tail_captured.count, 6u);
    CHECK(tail_captured_run(0, 1u, 6u));
    CHECK_EQ(tail.cursor.last_seq, 6u);
}

/* ---- NTR-04: max_records bounds a pass; the next carries on ----
 * Records 1..10 with a limit of 4: passes give 4 (more), 4 (more), then 2
 * (no more), and 1..10 arrive once each, in order. */
static void test_ntr04_limit_per_pass(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 10u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);

    gt_log_tail_pass first = tail_run_pass(&tail, ops, 4u);
    CHECK_EQ(first.records, 4u);
    CHECK_EQ(first.more, 1);
    gt_log_tail_pass second = tail_run_pass(&tail, ops, 4u);
    CHECK_EQ(second.records, 4u);
    CHECK_EQ(second.more, 1);
    gt_log_tail_pass third = tail_run_pass(&tail, ops, 4u);
    CHECK_EQ(third.records, 2u);
    CHECK_EQ(third.more, 0);

    CHECK_EQ(tail_captured.count, 10u);
    CHECK(tail_captured_run(0, 1u, 10u));
}

/* ---- NTR-05: the callback can end a pass early ----
 * Records 1..6, the callback asks to stop at the 2nd: the pass ends after
 * record 2 with more = 1; the next pass (no stop) hands over 3..6. */
static void test_ntr05_callback_stops_pass(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 6u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);

    tail_captured.stop_after = 2;
    gt_log_tail_pass first = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(first.records, 2u);
    CHECK_EQ(first.more, 1);
    CHECK_EQ(tail.cursor.last_seq, 2u);

    tail_captured.stop_after = 0;
    gt_log_tail_pass second = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(second.records, 4u);
    CHECK(tail_captured_run(0, 1u, 6u));
}

/* ---- NTR-06: a tail started from a saved cursor reads only past it ----
 * Records 1..8; a cursor saved after record 5 (offset of record 5,
 * last_seq 5). The first pass hands over 6..8 only. */
static void test_ntr06_resume_from_cursor(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 8u);
    gt_log_cursor saved;
    memset(&saved, 0, sizeof saved);
    strcpy(saved.segment, TAIL_DAY_24);
    saved.offset = TAIL_RECORD_OFFSET(5);
    saved.has_seq = 1;
    saved.last_seq = 5u;
    gt_log_tail tail;
    gt_log_tail_init(&tail, &saved);

    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(pass.records, 3u);
    CHECK(tail_captured_run(0, 6u, 3u));
}

/* ---- NTR-07: empty directory, then a segment appears; bad args ----
 * No segments: a pass finds nothing and the cursor stays empty. Storage
 * creates a segment with 1..2: the next pass reads them. NULL tail, ops,
 * fn or pass_out, or max_records 0, is GT_ERR_INVAL; a NULL init is a
 * no-op. */
static void test_ntr07_empty_then_segment(void)
{
    const gt_file_ops *ops = tail_reset();
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);
    gt_log_tail_init(NULL, NULL);

    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(pass.records, 0u);
    CHECK_EQ(tail.cursor.segment[0], '\0');

    tail_put_segment(TAIL_DAY_24, 1u, 2u);
    pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(pass.records, 2u);

    gt_log_tail_pass out;
    CHECK_EQ(gt_log_tail_pass_ops(NULL, ops, &tail_fs, 10u, tail_capture_record,
                                  &tail_captured, &out), GT_ERR_INVAL);
    CHECK_EQ(gt_log_tail_pass_ops(&tail, NULL, &tail_fs, 10u, tail_capture_record,
                                  &tail_captured, &out), GT_ERR_INVAL);
    CHECK_EQ(gt_log_tail_pass_ops(&tail, ops, &tail_fs, 10u, NULL, &tail_captured, &out),
             GT_ERR_INVAL);
    CHECK_EQ(gt_log_tail_pass_ops(&tail, ops, &tail_fs, 10u, tail_capture_record,
                                  &tail_captured, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_log_tail_pass_ops(&tail, ops, &tail_fs, 0u, tail_capture_record,
                                  &tail_captured, &out), GT_ERR_INVAL);
}

static const test_case_t tests[] = {
    { "NTR-01", "one pass reads every record in order",     test_ntr01_reads_all_in_order },
    { "NTR-02", "nothing new: nothing handed over",         test_ntr02_nothing_new },
    { "NTR-03", "appended records come out next pass",      test_ntr03_appended_records },
    { "NTR-04", "max_records bounds a pass, next continues", test_ntr04_limit_per_pass },
    { "NTR-05", "callback can end a pass early",            test_ntr05_callback_stops_pass },
    { "NTR-06", "resume from a saved cursor",               test_ntr06_resume_from_cursor },
    { "NTR-07", "empty dir, then a segment; bad args",      test_ntr07_empty_then_segment },
};

int main(void)
{
    return RUN_TESTS(tests);
}
