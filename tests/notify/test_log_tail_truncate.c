/* Unit tests for a live log that shrinks or repeats seqs
 * (src/notify/log_tail.c): storage recovery cutting the newest segment
 * back, a wiped log, and duplicate seqs.
 *
 * Purpose: the notifier reads what storage has written, which after a
 * power cut can be more than what survived (DESIGN.md: a power cut loses
 * at most one unsynced batch, and recovery cuts the file back). The hub
 * may then reuse those seqs for new readings. The tail must neither stall
 * on the shorter file nor drop the new readings, and must never hand the
 * same record over twice. The rules (log_tail.h):
 *   - a file shorter than the offset, or the last record handed over no
 *     longer where the cursor says: the cursor goes back to the cut
 *     (pass.truncated): the last whole record, then back over records
 *     stamped later than last_timestamp_us; last_seq becomes the seq of
 *     the record before that point;
 *   - a record whose seq is not above last_seq is skipped (skipped_old).
 * New readings after a reboot are stamped later than the lost ones, so the
 * tests write them with tail_append_at and a later time. Run under make
 * test / asan / memcheck. Implements NTT-01 through NTT-05. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "fake_file.h"
#include "log_tail.h"
#include "log_tail_harness.h"

/* After the reboot: readings stamped an hour after the test records. */
#define AFTER_REBOOT_US (TAIL_T0_US + 3600ull * 1000000u)

/* ---- NTT-01: cut, then grown back past the cursor ----
 * Records 1..6 are read. A power cut loses 5..6 and recovery cuts the file
 * after record 4; the hub reuses seqs 5..6 for two new readings, so the
 * file is back to its old length. The next pass sees record 6 is no longer
 * the one it handed over, reports truncated, goes back to after record 4
 * and hands over the new 5..6 (not skipped as old). */
static void test_ntt01_cut_then_regrown(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 6u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);
    tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    tail_cut(TAIL_DAY_24, TAIL_RECORD_OFFSET(4));
    tail_append_at(TAIL_DAY_24, 5u, 2u, AFTER_REBOOT_US);
    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(pass.truncated, 1);
    CHECK_EQ(pass.records, 2u);
    CHECK_EQ(pass.skipped_old, 0u);
    CHECK_EQ(tail_captured.count, 8u);
    CHECK(tail_captured_at(6, 5u, 2u, AFTER_REBOOT_US));
    CHECK_EQ(tail.truncations, 1u);
}

/* ---- NTT-05: cut, then one new record (file still shorter) ----
 * Records 1..6 are read; the file is cut after record 3 and one new
 * reading (seq 4, after the reboot) is written, so the file is shorter
 * than the offset. The pass goes back past the new record to after record
 * 3, and hands it over. */
static void test_ntt05_cut_then_one_new(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 6u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);
    tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    tail_cut(TAIL_DAY_24, TAIL_RECORD_OFFSET(3));
    tail_append_at(TAIL_DAY_24, 4u, 1u, AFTER_REBOOT_US);
    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(pass.truncated, 1);
    CHECK_EQ(pass.records, 1u);
    CHECK(tail_captured_at(6, 4u, 1u, AFTER_REBOOT_US));
    CHECK_EQ(tail.cursor.last_seq, 4u);
}

/* ---- NTT-02: a cut that is shorter than the offset but nothing new yet ----
 * Records 1..5 read; the file is cut back after record 3 with nothing
 * written since. The pass reports truncated, hands over nothing, and
 * leaves the cursor at the end of record 3 with last_seq 3. */
static void test_ntt02_cut_back_nothing_new(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 5u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);
    tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    tail_cut(TAIL_DAY_24, TAIL_RECORD_OFFSET(3));
    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(pass.truncated, 1);
    CHECK_EQ(pass.records, 0u);
    CHECK_EQ(tail.cursor.offset, TAIL_RECORD_OFFSET(3));
    CHECK_EQ(tail.cursor.last_seq, 3u);
    CHECK_EQ(tail.cursor.has_seq, 1);
}

/* ---- NTT-03: the log wiped to a bare header ----
 * Records 1..4 read; the segment is cut to its header and storage starts
 * again from seq 0 with new readings. The cursor goes back to the header's
 * end with last_seq forgotten, and the new 0..2 come out. */
static void test_ntt03_wiped_to_header(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 4u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);
    tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    tail_cut(TAIL_DAY_24, GT_SEG_HEADER_SZ);
    tail_append_at(TAIL_DAY_24, 0u, 3u, AFTER_REBOOT_US);
    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(pass.truncated, 1);
    CHECK_EQ(pass.records, 3u);
    CHECK(tail_captured_at(4, 0u, 3u, AFTER_REBOOT_US));
    CHECK_EQ(tail.cursor.last_seq, 2u);
}

/* ---- NTT-04: a seq that doesn't increase is never handed over ----
 * Records 1..3, then 3 again and 2 (duplicates), then 4: the pass hands
 * over 1, 2, 3, 4 and counts 2 skipped as old. */
static void test_ntt04_duplicate_seq_skipped(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 3u);
    tail_append(TAIL_DAY_24, 3u, 1u);
    tail_append(TAIL_DAY_24, 2u, 1u);
    tail_append(TAIL_DAY_24, 4u, 1u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);

    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(pass.records, 4u);
    CHECK_EQ(pass.skipped_old, 2u);
    CHECK(tail_captured_run(0, 1u, 4u));
    CHECK_EQ(tail.skipped_old, 2u);
    CHECK_EQ(tail.cursor.offset, TAIL_RECORD_OFFSET(6));
}

static const test_case_t tests[] = {
    { "NTT-01", "cut, regrown past cursor: new seqs read",  test_ntt01_cut_then_regrown },
    { "NTT-02", "cut back with nothing new yet",            test_ntt02_cut_back_nothing_new },
    { "NTT-03", "log wiped to a bare header",               test_ntt03_wiped_to_header },
    { "NTT-04", "seq that doesn't increase is skipped",     test_ntt04_duplicate_seq_skipped },
    { "NTT-05", "cut, then one new record (still shorter)", test_ntt05_cut_then_one_new },
};

int main(void)
{
    return RUN_TESTS(tests);
}
