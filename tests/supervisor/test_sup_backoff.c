/* Unit tests for the supervisor's restart backoff and degraded policy
 * (src/supervisor/supervisor.c): gt_sup_backoff_ms and gt_sup_is_degraded.
 *
 * Purpose: prove the wait before each restart follows DESIGN.md's
 * Supervisor rows (1 -> 2 -> 4 ... capped at 30 s; after 10 failures in a
 * row, persistently degraded and retried every 5 min), that a huge
 * failure count can't overflow into a short wait, and that the policy
 * meets the Evaluation plan's "No restart storm" bound. Pure arithmetic:
 * no processes, clocks or sockets. Run under make test / asan / memcheck.
 * Implements SBO-01 through SBO-07.
 *
 * What these tests cannot prove: that the supervisor actually waits this
 * long, counts failures correctly, or resets them after 60 s healthy.
 * Those arrive with start order and restarts (steps E4 and E5). */
#include <stddef.h>
#include <stdint.h>

#include "check.h"
#include "supervisor.h"

/* ---- SBO-01: the first start is immediate ----
 * A child that has never failed (0 failures) waits 0 ms, so the system
 * comes up at boot without a backoff delay. */
static void test_sbo01_first_start_immediate(void)
{
    CHECK_EQ(gt_sup_backoff_ms(0), 0u);
}

/* ---- SBO-02: the wait doubles from 1 s ----
 * 1..5 failures give 1, 2, 4, 8, 16 s. Written out as a table rather than
 * computed, so a doubling that starts one step early or late fails. */
static void test_sbo02_wait_doubles_from_1s(void)
{
    const uint32_t expected_wait_ms[] = { 1000u, 2000u, 4000u, 8000u, 16000u };
    size_t expected_count = sizeof expected_wait_ms / sizeof expected_wait_ms[0];

    /* Invariant: entry wait_index holds the wait after wait_index + 1
     * failures. */
    for (size_t wait_index = 0; wait_index < expected_count; wait_index++) {
        uint32_t failures = (uint32_t)wait_index + 1u;
        CHECK_EQ(gt_sup_backoff_ms(failures), expected_wait_ms[wait_index]);
    }
}

/* ---- SBO-03: the wait is capped at 30 s ----
 * 6 failures is the first count where doubling would pass the cap
 * (32 s), and 9 is the last count before the degraded state. */
static void test_sbo03_wait_capped_at_30s(void)
{
    CHECK_EQ(gt_sup_backoff_ms(6), GT_SUP_BACKOFF_MAX_MS);
    CHECK_EQ(gt_sup_backoff_ms(9), GT_SUP_BACKOFF_MAX_MS);
}

/* ---- SBO-04: degraded children retry every 5 min ----
 * From 10 failures in a row the child is persistently degraded: the
 * supervisor still retries (no manual step is ever needed), but only
 * every 5 min. 10 is the boundary; 11 shows it stays there. */
static void test_sbo04_degraded_retry_5min(void)
{
    CHECK_EQ(gt_sup_backoff_ms(GT_SUP_DEGRADED_AFTER), GT_SUP_DEGRADED_RETRY_MS);
    CHECK_EQ(gt_sup_backoff_ms(GT_SUP_DEGRADED_AFTER + 1u), GT_SUP_DEGRADED_RETRY_MS);
}

/* ---- SBO-05: degraded starts at exactly 10 failures ----
 * 0 and 9 are not degraded, 10 and 11 are. The supervisor logs
 * child_degraded when this first turns 1, so the boundary decides when
 * that line appears. */
static void test_sbo05_degraded_at_10(void)
{
    CHECK_EQ(gt_sup_is_degraded(0), 0);
    CHECK_EQ(gt_sup_is_degraded(GT_SUP_DEGRADED_AFTER - 1u), 0);
    CHECK_EQ(gt_sup_is_degraded(GT_SUP_DEGRADED_AFTER), 1);
    CHECK_EQ(gt_sup_is_degraded(GT_SUP_DEGRADED_AFTER + 1u), 1);
}

/* ---- SBO-06: huge failure counts don't overflow ----
 * A naive 1000 << (failures - 1) shifts the 1000 out of 32 bits after
 * about 22 failures and wraps to a short (or zero) wait: a restart storm.
 * 22, 32, 64 and UINT32_MAX all still give the 5 min retry. (Shifting by
 * 32 or more is also undefined behaviour in C, which make ubsan flags.) */
static void test_sbo06_huge_counts_no_overflow(void)
{
    const uint32_t huge_failures[] = { 22u, 32u, 64u, UINT32_MAX };
    size_t huge_count = sizeof huge_failures / sizeof huge_failures[0];

    for (size_t huge_index = 0; huge_index < huge_count; huge_index++) {
        CHECK_EQ(gt_sup_backoff_ms(huge_failures[huge_index]), GT_SUP_DEGRADED_RETRY_MS);
    }
}

/* ---- SBO-07: a crash loop restarts at most 25 times in 10 min ----
 * DESIGN.md Evaluation plan, "No restart storm": point a child at a
 * binary that exits at once and run for 10 min; at most 25 restarts.
 * Simulated here with the waits alone (the child's own run time is taken
 * as 0, the worst case). The loop must also reach the degraded state
 * inside the 10 min, so the backoff isn't simply too slow to matter. */
static void test_sbo07_restart_storm_bounded(void)
{
    const uint64_t run_length_ms = 10u * 60u * 1000u;
    uint64_t elapsed_ms = 0;        /* uint64_t: a 64-bit sum can't wrap */
    uint32_t failures = 1;          /* the first start already failed */
    uint32_t restarts = 0;

    /* Invariant: `restarts` restarts have happened by `elapsed_ms`, and
     * the child has failed `failures` times in a row (every start fails). */
    while (elapsed_ms + gt_sup_backoff_ms(failures) <= run_length_ms) {
        elapsed_ms += gt_sup_backoff_ms(failures);
        restarts++;
        failures++;
    }

    CHECK(restarts <= 25u);
    CHECK(restarts >= GT_SUP_DEGRADED_AFTER);
}

static const test_case_t tests[] = {
    {"SBO-01", "the first start is immediate", test_sbo01_first_start_immediate},
    {"SBO-02", "the wait doubles from 1 s", test_sbo02_wait_doubles_from_1s},
    {"SBO-03", "the wait is capped at 30 s", test_sbo03_wait_capped_at_30s},
    {"SBO-04", "degraded children retry every 5 min", test_sbo04_degraded_retry_5min},
    {"SBO-05", "degraded starts at exactly 10 failures", test_sbo05_degraded_at_10},
    {"SBO-06", "huge failure counts don't overflow", test_sbo06_huge_counts_no_overflow},
    {"SBO-07", "a crash loop restarts <= 25 times in 10 min",
     test_sbo07_restart_storm_bounded},
};

int main(void)
{
    return RUN_TESTS(tests);
}
