/* Unit tests for the soil loop's next due time (src/soil/soil_loop.c):
 * gt_soil_loop_next_due_ms.
 *
 * Purpose: the soil process wakes on a 100 ms tick, and after a slow tick
 * (the 500 ms seesaw reset on an open or reinit) it restarts that tick
 * from "now", off the reading schedule. To keep every read on time, the
 * main also sleeps until the loop's next due time
 * (min(next tick, gt_soil_loop_next_due_ms)). These tests prove that time
 * is always on the schedule the loop was created with: create time +
 * k * period, whatever times the ticks come at, slow, off-slot, late or
 * offline. Runs against fake_i2c and fake_sock. Run under make test / asan
 * / memcheck. Implements SLD-01 through SLD-04.
 *
 * What these tests cannot prove: that the main really wakes at that time.
 * That shows on the Pi as soil sample_stats p99 < 10 ms after a replug. */
#include <stdint.h>

#include "check.h"
#include "soil_loop_harness.h"

/* ---- SLD-01: anchored at the create time ----
 * Created at 5000 ms, the first reading is due at 5000 before any tick. A
 * slow first tick at 5520 ms (as if the open's reset took 520 ms) takes
 * that reading, and the next one is due at 65000 (create + 1 period), not
 * 5520 + 60000. */
static void test_sld01_anchored_at_create_time(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 5000);
    CHECK_EQ(gt_soil_loop_next_due_ms(harness.loop), 5000);

    harness_push_raw(&harness, 400);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 5520), GT_OK);
    CHECK_EQ(harness.sock.n_sent, 1);
    CHECK_EQ(gt_soil_loop_next_due_ms(harness.loop), 65000);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLD-02: off-slot ticks don't move the due time ----
 * The open fails at 0 ms (slot 0 is skipped) and works at 5000 ms. Ticks
 * at 5000, 5537 and 30123 ms, none on the 100 ms grid the main started
 * with, all leave the next reading due at 60000. The 60000 ms read moves
 * it to 120000. */
static void test_sld02_off_slot_ticks_keep_due_time(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness.bus.fail_opens = 1;

    CHECK_EQ(gt_soil_loop_tick(harness.loop, 0), GT_OK);
    CHECK_EQ(gt_soil_loop_next_due_ms(harness.loop), HARNESS_PERIOD_MS);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, GT_HEALTH_RETRY_MS), GT_OK);
    CHECK_EQ(harness_count(&harness, "sensor_online"), 1);
    CHECK_EQ(gt_soil_loop_next_due_ms(harness.loop), HARNESS_PERIOD_MS);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 5537), GT_OK);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 30123), GT_OK);
    CHECK_EQ(gt_soil_loop_next_due_ms(harness.loop), HARNESS_PERIOD_MS);

    harness_push_raw(&harness, 390);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, HARNESS_PERIOD_MS), GT_OK);
    CHECK_EQ(gt_soil_loop_next_due_ms(harness.loop), 2 * HARNESS_PERIOD_MS);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLD-03: after an overrun, back on the schedule ----
 * A read at 0 ms, then a tick at 190000 ms: the 60000 and 120000 slots are
 * skipped, the 180000 one is read, and the next is due at 240000, a slot
 * time, not 190000 + 60000. */
static void test_sld03_overrun_back_on_schedule(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 300);
    harness_push_raw(&harness, 500);

    CHECK_EQ(gt_soil_loop_tick(harness.loop, 0), GT_OK);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 190000), GT_OK);
    CHECK_EQ(harness_count(&harness, "sample_overrun"), 1);
    CHECK_EQ(gt_soil_loop_next_due_ms(harness.loop), 240000);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLD-04: offline probes keep the schedule; NULL gives 0 ----
 * A read at 0 ms, then 10 failed reads (60000..600000 ms) take the sensor
 * offline. A slow probe tick at 605500 ms (the reinit's reset) and the
 * 660000 ms slot, skipped while offline, leave the next reading due at
 * 720000, still on the schedule. A NULL loop gives 0. */
static void test_sld04_offline_keeps_schedule_null(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 400);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 0), GT_OK);
    /* Invariant: slots 1..slot_index-1 each failed one read. */
    for (uint64_t slot_index = 1; slot_index <= GT_HEALTH_OFFLINE_AFTER; slot_index++) {
        harness_fail_next_read(&harness);
        CHECK_EQ(gt_soil_loop_tick(harness.loop, slot_index * HARNESS_PERIOD_MS), GT_OK);
    }
    CHECK_EQ(harness_count(&harness, "sensor_offline"), 1);
    const uint64_t offline_at = (uint64_t)GT_HEALTH_OFFLINE_AFTER * HARNESS_PERIOD_MS;
    CHECK_EQ(gt_soil_loop_next_due_ms(harness.loop), offline_at + HARNESS_PERIOD_MS);

    harness.bus.i2c.fail_writes = 1000;   /* still unplugged: probes fail */
    CHECK_EQ(gt_soil_loop_tick(harness.loop, offline_at + GT_HEALTH_RETRY_MS + 500), GT_OK);
    CHECK_EQ(gt_soil_loop_next_due_ms(harness.loop), offline_at + HARNESS_PERIOD_MS);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, offline_at + HARNESS_PERIOD_MS), GT_OK);
    CHECK_EQ(gt_soil_loop_next_due_ms(harness.loop), offline_at + 2 * HARNESS_PERIOD_MS);

    CHECK_EQ(gt_soil_loop_next_due_ms(NULL), 0);

    gt_soil_loop_destroy(harness.loop);
}

static const test_case_t tests[] = {
    {"SLD-01", "anchored at the create time",
     test_sld01_anchored_at_create_time},
    {"SLD-02", "off-slot ticks don't move the due time",
     test_sld02_off_slot_ticks_keep_due_time},
    {"SLD-03", "after an overrun, back on the schedule",
     test_sld03_overrun_back_on_schedule},
    {"SLD-04", "offline probes keep schedule; NULL gives 0",
     test_sld04_offline_keeps_schedule_null},
};

int main(void)
{
    return RUN_TESTS(tests);
}
