/* Unit tests for moving between daily segments in the live log
 * (src/web/log_tail.c): midnight rollover, starting at a chosen day,
 * segments that disappear, and bad headers.
 *
 * Purpose: storage starts a new segment file every UTC day and retention
 * deletes old ones, so the notifier's cursor must cross from one day to the
 * next without losing or repeating a reading, and must cope with its
 * segment going away. The rules (log_tail.h):
 *   - once a newer segment exists, the old one is finished: the tail reads
 *     the rest of it, then moves on, oldest first; a partial tail left in
 *     the finished segment is a torn write: counted (torn_tails), skipped;
 *   - a cursor with offset 0 starts at the first segment at or after its
 *     name (how the web dashboard replays only the last few days);
 *   - a cursor whose segment is gone moves to the next later segment, with
 *     last_seq forgotten (pass.segment_lost);
 *   - a bad header is skipped if a newer segment exists, and waited for in
 *     the newest one.
 * Run under make test / asan / memcheck. Implements NTO-01 through NTO-05. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "fake_file.h"
#include "log_tail.h"
#include "log_tail_harness.h"

/* ---- NTO-01: the tail crosses midnight in order ----
 * Day 24 holds 1..3, a pass reads them. At midnight storage flushes 4..5
 * into day 24, then starts day 25 with 6..7 (DESIGN.md: the old day is
 * finished before the new file is created): the next pass hands over 4..7
 * in order and the cursor ends in day 25. Then, with both days created out
 * of order in the fake (day 25 in the earlier slot), a fresh tail still
 * reads day 24 first: the order comes from the names, not the listing. */
static void test_nto01_crosses_midnight_in_order(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 3u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);
    gt_log_tail_pass first = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(first.records, 3u);

    tail_append(TAIL_DAY_24, 4u, 2u);
    tail_put_segment(TAIL_DAY_25, 6u, 2u);
    gt_log_tail_pass second = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(second.records, 4u);
    CHECK(tail_captured_run(0, 1u, 7u));
    CHECK(strcmp(tail.cursor.segment, TAIL_DAY_25) == 0);
    CHECK_EQ(tail.cursor.offset, TAIL_RECORD_OFFSET(2));

    ops = tail_reset();
    tail_put_segment(TAIL_DAY_25, 6u, 2u);
    tail_put_segment(TAIL_DAY_24, 1u, 5u);
    gt_log_tail_init(&tail, NULL);
    gt_log_tail_pass fresh = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(fresh.records, 7u);
    CHECK(tail_captured_run(0, 1u, 7u));
}

/* ---- NTO-02: a torn tail in a finished segment is skipped ----
 * Day 24 holds 1..2 plus 7 stray bytes, and day 25 holds 3..4: the old
 * day is finished, so its 7 bytes will never become a record. The pass
 * hands over 1..4, counts one torn tail, and reports no partial_tail
 * (nothing to wait for). */
static void test_nto02_torn_tail_in_old_segment(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 2u);
    const uint8_t stray[7] = { 0xA7, 1, 1, 2, 0, 0, 0 };
    tail_append_bytes(TAIL_DAY_24, stray, sizeof stray);
    tail_put_segment(TAIL_DAY_25, 3u, 2u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);

    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(pass.records, 4u);
    CHECK_EQ(pass.torn_tails, 1u);
    CHECK_EQ(pass.partial_tail, 0);
    CHECK(tail_captured_run(0, 1u, 4u));
    CHECK_EQ(tail.torn_tails, 1u);
}

/* ---- NTO-03: start at a chosen day ----
 * Days 24, 25, 26 hold 1..2, 3..4, 5..6. A cursor naming day 25 with
 * offset 0 reads 3..6 only. A cursor naming a day that doesn't exist
 * (20261025 is there, so ask for "log-20261024.bix", which sorts between
 * day 24 and day 25) starts at the next later day, 25. */
static void test_nto03_start_at_chosen_day(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 2u);
    tail_put_segment(TAIL_DAY_25, 3u, 2u);
    tail_put_segment(TAIL_DAY_26, 5u, 2u);
    gt_log_cursor start;
    memset(&start, 0, sizeof start);
    strcpy(start.segment, TAIL_DAY_25);
    gt_log_tail tail;
    gt_log_tail_init(&tail, &start);

    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(pass.records, 4u);
    CHECK(tail_captured_run(0, 3u, 4u));

    memset(&tail_captured, 0, sizeof tail_captured);
    strcpy(start.segment, "log-20261024.bix");
    gt_log_tail_init(&tail, &start);
    pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(pass.records, 4u);
    CHECK(tail_captured_run(0, 3u, 4u));
    CHECK_EQ(pass.segment_lost, 0);
}

/* ---- NTO-04: the cursor's segment disappears ----
 * The tail reads day 24 (1..3) up to record 2, then day 24 is deleted and
 * day 25 appears holding 10..11. The next pass moves to day 25
 * (segment_lost), forgets last_seq, and reads 10..11. */
static void test_nto04_cursor_segment_gone(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 1u, 3u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);
    tail_run_pass(&tail, ops, 2u);
    CHECK_EQ(tail.cursor.last_seq, 2u);

    tail_fs.files[fake_fs_find_slot(&tail_fs, TAIL_DAY_24)].used = 0;
    tail_put_segment(TAIL_DAY_25, 10u, 2u);
    gt_log_tail_pass pass = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);

    CHECK_EQ(pass.segment_lost, 1);
    CHECK_EQ(pass.records, 2u);
    CHECK(tail_captured_run(2, 10u, 2u));
    CHECK(strcmp(tail.cursor.segment, TAIL_DAY_25) == 0);
    CHECK_EQ(tail.segments_lost, 1u);
}

/* ---- NTO-05: bad headers: skipped if older, waited for if newest ----
 * Day 24 has a damaged header and day 25 holds 1..2: day 24 is skipped
 * (bad_segments 1) and 1..2 come out. Then day 26 appears with a damaged
 * header: nothing is read and the cursor waits at day 26's start. Once the
 * header is fixed and 3..4 are written, they come out. */
static void test_nto05_bad_headers(void)
{
    const gt_file_ops *ops = tail_reset();
    tail_put_segment(TAIL_DAY_24, 100u, 2u);
    tail_corrupt(TAIL_DAY_24, 0u, 0xFFu);
    tail_put_segment(TAIL_DAY_25, 1u, 2u);
    gt_log_tail tail;
    gt_log_tail_init(&tail, NULL);

    gt_log_tail_pass first = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(first.bad_segments, 1u);
    CHECK_EQ(first.records, 2u);
    CHECK(tail_captured_run(0, 1u, 2u));

    tail_put_segment(TAIL_DAY_26, 3u, 0u);
    tail_corrupt(TAIL_DAY_26, 0u, 0xFFu);
    gt_log_tail_pass second = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(second.records, 0u);
    CHECK_EQ(second.bad_segments, 0u);
    CHECK(strcmp(tail.cursor.segment, TAIL_DAY_26) == 0);
    CHECK_EQ(tail.cursor.offset, 0u);

    tail_corrupt(TAIL_DAY_26, 0u, 0xFFu);   /* XOR again: fixed */
    tail_append(TAIL_DAY_26, 3u, 2u);
    gt_log_tail_pass third = tail_run_pass(&tail, ops, TAIL_NO_LIMIT);
    CHECK_EQ(third.records, 2u);
    CHECK(tail_captured_run(0, 1u, 4u));
    CHECK_EQ(tail.bad_segments, 1u);
}

static const test_case_t tests[] = {
    { "NTO-01", "crosses midnight in order",                test_nto01_crosses_midnight_in_order },
    { "NTO-02", "torn tail in a finished segment skipped",  test_nto02_torn_tail_in_old_segment },
    { "NTO-03", "start at a chosen day",                    test_nto03_start_at_chosen_day },
    { "NTO-04", "cursor's segment disappears: next day",    test_nto04_cursor_segment_gone },
    { "NTO-05", "bad header: skip if older, wait if newest", test_nto05_bad_headers },
};

int main(void)
{
    return RUN_TESTS(tests);
}
