/* Unit tests for half-written data in the live log
 * (src/notify/log_tail.c): partial records, a header not yet written, and
 * records that fail decode.
 *
 * Purpose: storage may be in the middle of writing a batch when the
 * notifier looks, so the end of the newest segment can be incomplete. That
 * must never reach the analysis as a reading, and must never make the
 * notifier lose the record once it is complete. The rules (log_tail.h):
 *   - a partial record at the end of the newest segment is left for the
 *     next pass (pass.partial_tail = 1) and read once complete;
 *   - a newest segment shorter than its 16 B header is waited for;
 *   - a bad record with whole records after it is skipped and counted;
 *   - a bad last record is retried on later passes and only skipped
 *     (counted) on the GT_LOG_TAIL_BAD_TAIL_PASSES-th pass.
 * Run under make test / asan / memcheck. Implements NTP-01 through NTP-05. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "fake_file.h"
#include "log_tail.h"
#include "log_tail_harness.h"

/* ---- NTP-01: a partial last record waits for the next pass ----
 * Records 1..3 plus the first 10 bytes of record 4: the pass hands over
 * 1..3 and reports partial_tail. Storage writes the other 14 bytes: the
 * next pass hands over record 4, once. */
static void test_ntp01_partial_record_waits(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 3u);
    uint8_t bytes[GT_REC_SIZE];
    gt_record fourth = tail_record(4u);
    CHECK_EQ(gt_record_encode(&fourth, bytes), GT_OK);
    tail_append_bytes(TAIL_DAY_24, bytes, 10u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);

    gt_log_tail_pass first = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(first.records, 3u);
    CHECK_EQ(first.partial_tail, 1);
    CHECK_EQ(tail.cursor.offset, TAIL_RECORD_OFFSET(3));

    tail_append_bytes(TAIL_DAY_24, &bytes[10], GT_REC_SIZE - 10u);
    gt_log_tail_pass second = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(second.records, 1u);
    CHECK_EQ(second.partial_tail, 0);
    CHECK_EQ(tail_captured.count, 4u);
    CHECK(tail_captured_run(0, 1u, 4u));
}

/* ---- NTP-02: a segment shorter than its header is waited for ----
 * A new day's file holding only 6 bytes of its header: the pass reads
 * nothing and keeps the cursor at the file's start. Storage writes the
 * rest of the header and records 1..2: the next pass reads them. */
static void test_ntp02_header_not_written_yet(void)
{
    const gt_file_ops *ops = tail_reset();
    uint8_t header_bytes[GT_SEG_HEADER_SZ];
    const gt_seg_header header = { .created_at_us = TAIL_T0_US };
    CHECK_EQ(gt_seg_header_encode(&header, header_bytes), GT_OK);
    CHECK_EQ(fake_fs_put(&tail_fs, TAIL_DAY_24, header_bytes, 6u), GT_OK);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);

    gt_log_tail_pass first = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(first.records, 0u);
    CHECK_EQ(tail.cursor.offset, 0u);

    tail_append_bytes(TAIL_DAY_24, &header_bytes[6], GT_SEG_HEADER_SZ - 6u);
    tail_append(TAIL_DAY_24, 1u, 2u);
    gt_log_tail_pass second = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(second.records, 2u);
    CHECK(tail_captured_run(0, 1u, 2u));
}

/* ---- NTP-03: a bad record in the middle is skipped and counted ----
 * Records 1..5 with record 3's magic damaged: 1, 2, 4, 5 come out, one
 * bad record counted, and nothing waits. */
static void test_ntp03_bad_middle_record_skipped(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 5u);
    tail_corrupt(TAIL_DAY_24, TAIL_RECORD_OFFSET(2), 0xFFu);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);

    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(pass.records, 4u);
    CHECK_EQ(pass.bad_records, 1u);
    CHECK_EQ(pass.waiting_bad, 0);
    CHECK(tail_captured_run(0, 1u, 2u));
    CHECK(tail_captured_run(2, 4u, 2u));
    CHECK_EQ(tail.bad_records, 1u);
}

/* ---- NTP-04: a bad last record is retried, then read once fixed ----
 * Records 1..4 with record 4 damaged (a batch caught mid-write): the pass
 * hands over 1..3 and waits (waiting_bad, nothing counted bad). Same on a
 * second pass. Then the bytes settle (damage undone): the third pass hands
 * over record 4. */
static void test_ntp04_bad_last_record_retried(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 4u);
    tail_corrupt(TAIL_DAY_24, TAIL_RECORD_OFFSET(3), 0xFFu);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);

    gt_log_tail_pass first = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(first.records, 3u);
    CHECK_EQ(first.waiting_bad, 1);
    CHECK_EQ(first.bad_records, 0u);
    gt_log_tail_pass second = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(second.records, 0u);
    CHECK_EQ(second.waiting_bad, 1);

    tail_corrupt(TAIL_DAY_24, TAIL_RECORD_OFFSET(3), 0xFFu);   /* XOR again: fixed */
    gt_log_tail_pass third = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(third.records, 1u);
    CHECK_EQ(third.waiting_bad, 0);
    CHECK(tail_captured_run(0, 1u, 4u));
    CHECK_EQ(tail.bad_records, 0u);
}

/* ---- NTP-05: a bad last record that stays bad is skipped on pass 3 ----
 * Records 1..3 with record 3 damaged for good: passes 1 and 2 wait; pass 3
 * (GT_LOG_TAIL_BAD_TAIL_PASSES) skips it and counts it. Records 4..5
 * appended afterwards come out normally. */
static void test_ntp05_bad_last_record_given_up(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 3u);
    tail_corrupt(TAIL_DAY_24, TAIL_RECORD_OFFSET(2), 0xFFu);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);

    gt_log_tail_pass first = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(first.waiting_bad, 1);
    gt_log_tail_pass second = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(second.waiting_bad, 1);
    CHECK_EQ(GT_LOG_TAIL_BAD_TAIL_PASSES, 3u);
    gt_log_tail_pass third = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(third.waiting_bad, 0);
    CHECK_EQ(third.bad_records, 1u);
    CHECK_EQ(tail.cursor.offset, TAIL_RECORD_OFFSET(3));

    tail_append(TAIL_DAY_24, 4u, 2u);
    gt_log_tail_pass fourth = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(fourth.records, 2u);
    CHECK_EQ(tail_captured.count, 4u);
    CHECK(tail_captured_run(0, 1u, 2u));
    CHECK(tail_captured_run(2, 4u, 2u));
}

static const test_case_t tests[] = {
    { "NTP-01", "partial last record waits for next pass",  test_ntp01_partial_record_waits },
    { "NTP-02", "segment shorter than header is waited for", test_ntp02_header_not_written_yet },
    { "NTP-03", "bad record in the middle skipped, counted", test_ntp03_bad_middle_record_skipped },
    { "NTP-04", "bad last record retried, read once fixed", test_ntp04_bad_last_record_retried },
    { "NTP-05", "bad last record that stays bad: skip on 3", test_ntp05_bad_last_record_given_up },
};

int main(void)
{
    return RUN_TESTS(tests);
}
