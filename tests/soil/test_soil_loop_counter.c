/* Unit tests for gt_soil_loop_counter (src/soil/soil_loop.c): the
 * sensor-side counter the soil process logs as soil_stop counter=N.
 *
 * Purpose: prove the counter a caller reads is the counter the next
 * reading will carry. It starts at 0, goes up by one per reading handed to
 * the client, and stays put when a read fails, so a soak can check
 * counter = data + GAP readings for soil (SoakTargets.md). Runs against
 * fake_i2c and fake_sock. Implements SLN-01 and SLN-02. */
#include <stdint.h>

#include "check.h"
#include "soil_loop_harness.h"

/* ---- SLN-01: a new loop reads 0, and NULL reads 0 ---- */
static void test_sln01_starts_at_zero(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);

    CHECK_EQ(gt_soil_loop_counter(harness.loop), 0);
    CHECK_EQ(gt_soil_loop_counter(NULL), 0);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLN-02: counts readings sent, not failed reads ----
 * Slot 0 sends counter 0, slot 1's read fails, slot 2 sends counter 1.
 * The counter is then 2: the counter the next reading would carry. */
static void test_sln02_counts_sent_not_failed(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 400);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 0), GT_OK);
    CHECK_EQ(gt_soil_loop_counter(harness.loop), 1);

    harness_fail_next_read(&harness);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, HARNESS_PERIOD_MS), GT_OK);
    CHECK_EQ(gt_soil_loop_counter(harness.loop), 1);

    harness_push_raw(&harness, 450);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 2 * HARNESS_PERIOD_MS), GT_OK);
    CHECK_EQ(harness.sock.n_sent, 2);
    CHECK_EQ(gt_soil_loop_counter(harness.loop), 2);

    gt_soil_loop_destroy(harness.loop);
}

static const test_case_t tests[] = {
    {"SLN-01", "new loop and NULL read counter 0", test_sln01_starts_at_zero},
    {"SLN-02", "counts readings sent, not failed reads",
     test_sln02_counts_sent_not_failed},
};

int main(void)
{
    return RUN_TESTS(tests);
}
