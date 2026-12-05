/* Unit tests for the soil loop's sampling schedule (src/soil/soil_loop.c):
 * gt_soil_loop_tick taking and sending readings.
 *
 * Purpose: prove the first tick opens the seesaw and sends a reading, that
 * readings follow the period exactly (one per slot, however often tick is
 * called), that missed slots are skipped with sample_overrun instead of
 * read in a burst, and that a failed read sends nothing then. Skipped and
 * failed slots still use a counter: they go out as one GAP just before the
 * next reading (PF-24). The jitter window logs one sample_stats line per
 * GT_SOIL_STATS_WINDOW_MS, and gt_soil_loop_finish logs the partial window
 * and sends any pending GAP at stop. Runs against fake_i2c and fake_sock.
 * Run under make test / asan / memcheck. Implements SLS-01 through SLS-09.
 *
 * What these tests cannot prove: real timing jitter. That's the 100 ms
 * tick in src/soil/soil_sensor_main.c, measured on the Pi. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "soil_loop_harness.h"

/* ---- SLS-01: first tick opens, reads, sends the reading ----
 * The hub gets {DATA, SOIL, counter 0, read_ms 0, raw}. */
static void test_sls01_first_tick_sends_reading(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 400);

    CHECK_EQ(gt_soil_loop_tick(harness.loop, 0), GT_OK);
    CHECK_EQ(harness.bus.open_calls, 1);
    CHECK_EQ(harness.sock.n_sent, 1);

    gt_msg message;
    CHECK_EQ(harness_sent(&harness, 0, &message), GT_OK);
    CHECK_EQ(message.type, GT_MSG_DATA);
    CHECK_EQ(message.sensor_id, GT_SENSOR_SOIL);
    CHECK_EQ(message.counter, 0);
    CHECK_EQ(message.read_ms, 0);
    CHECK_EQ(message.value, 400);
    CHECK_EQ(harness.logs.count, 0);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLS-02: one reading per period, however often tick runs ----
 * Ticking every 100 ms for two periods gives readings at 0, 60 s and
 * 120 s only, with counters 0, 1, 2. */
static void test_sls02_one_reading_per_period(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 300);
    harness_push_raw(&harness, 500);
    harness_push_raw(&harness, 700);

    /* Invariant: after the tick at now_ms, one reading per slot <= now_ms was sent. */
    for (uint64_t now_ms = 0; now_ms <= 2 * HARNESS_PERIOD_MS; now_ms += 100) {
        CHECK_EQ(gt_soil_loop_tick(harness.loop, now_ms), GT_OK);
        if (now_ms == HARNESS_PERIOD_MS - 100) {
            CHECK_EQ(harness.sock.n_sent, 1);
        }
    }
    CHECK_EQ(harness.sock.n_sent, 3);

    const uint32_t expected_raw[] = { 300, 500, 700 };
    for (size_t sent_index = 0; sent_index < 3; sent_index++) {
        gt_msg message;
        CHECK_EQ(harness_sent(&harness, sent_index, &message), GT_OK);
        CHECK_EQ(message.counter, sent_index);
        CHECK_EQ(message.value, expected_raw[sent_index]);
    }

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLS-03: missed slots are skipped, not read in a burst ----
 * The process stalls from 0 to 190 s: the 60 s and 120 s slots are gone.
 * One reading is taken for the 180 s slot, sample_overrun logs
 * skipped=2, and the schedule stays anchored (next reading at 240 s). The
 * two lost slots go out first as GAP {counter 1, 2 readings, read_ms
 * 60000} (PF-24), so the 180 s reading is counter 3 and the 240 s one 4. */
static void test_sls03_overrun_skips_missed_slots(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 300);
    harness_push_raw(&harness, 500);
    harness_push_raw(&harness, 700);

    CHECK_EQ(gt_soil_loop_tick(harness.loop, 0), GT_OK);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 190000), GT_OK);
    CHECK_EQ(harness.sock.n_sent, 3);
    CHECK_EQ(harness_count(&harness, "sample_overrun"), 1);
    int overrun = harness_find(&harness, "sample_overrun");
    CHECK(overrun >= 0 && strcmp(harness.logs.fields[overrun], "skipped=2") == 0);

    CHECK_EQ(gt_soil_loop_tick(harness.loop, 239999), GT_OK);
    CHECK_EQ(harness.sock.n_sent, 3);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 240000), GT_OK);
    CHECK_EQ(harness.sock.n_sent, 4);

    gt_msg message;
    CHECK_EQ(harness_sent(&harness, 1, &message), GT_OK);
    CHECK_EQ(message.type, GT_MSG_GAP);
    CHECK_EQ(message.counter, 1);
    CHECK_EQ(message.value, 2);
    CHECK_EQ(message.read_ms, HARNESS_PERIOD_MS);
    CHECK_EQ(harness_sent(&harness, 2, &message), GT_OK);
    CHECK_EQ(message.counter, 3);   /* skipped slots use counters 1 and 2 */
    CHECK_EQ(harness_sent(&harness, 3, &message), GT_OK);
    CHECK_EQ(message.counter, 4);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLS-04: a failed read sends nothing, keeps the counter ----
 * Slot 1's read fails: i2c_read_error is logged and nothing is sent, and
 * the counter doesn't move yet. Slot 2's reading goes out behind GAP
 * {counter 1, 1 reading} for the lost slot (PF-24) and is counter 2, so
 * the hub sees the loss as a GAP, not as a counter jump. */
static void test_sls04_failed_read_sends_nothing(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 400);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 0), GT_OK);

    harness_fail_next_read(&harness);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, HARNESS_PERIOD_MS), GT_OK);
    CHECK_EQ(harness.sock.n_sent, 1);
    CHECK_EQ(harness_count(&harness, GT_HEALTH_I2C_READ_ERROR), 1);

    CHECK_EQ(gt_soil_loop_counter(harness.loop), 1);

    harness_push_raw(&harness, 450);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 2 * HARNESS_PERIOD_MS), GT_OK);
    CHECK_EQ(harness.sock.n_sent, 3);
    gt_msg message;
    CHECK_EQ(harness_sent(&harness, 1, &message), GT_OK);
    CHECK_EQ(message.type, GT_MSG_GAP);
    CHECK_EQ(message.counter, 1);
    CHECK_EQ(message.value, 1);
    CHECK_EQ(harness_sent(&harness, 2, &message), GT_OK);
    CHECK_EQ(message.counter, 2);
    CHECK_EQ(message.value, 450);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLS-05: each DATA carries the read's time as read_ms ----
 * The soil main ticks every 100 ms, so a reading is taken on the first
 * tick at or after its slot, not exactly on it. read_ms is the time of
 * that tick, when the read really happened (PF-23): 60050 for the reading
 * due at 60000. */
static void test_sls05_data_carries_read_ms(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 400);
    harness_push_raw(&harness, 410);

    CHECK_EQ(gt_soil_loop_tick(harness.loop, 0), GT_OK);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, HARNESS_PERIOD_MS + 50), GT_OK);
    gt_msg message;
    CHECK_EQ(harness_sent(&harness, 1, &message), GT_OK);
    CHECK_EQ(message.read_ms, HARNESS_PERIOD_MS + 50);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLS-06: one sample_stats line per 60 min window ----
 * 60 reads at 0..59 min, each 110 µs late except the one at 30 min, which
 * is 4000 µs late. No line while the window is open; the tick at 60 min
 * (the window's end) logs exactly one for those 60 reads. With 60 samples
 * the nearest-rank p99 is the 60th smallest, so p99_us = max_us = 4000. */
static void test_sls06_sample_stats_per_window(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    const uint64_t reads_per_window = GT_SOIL_STATS_WINDOW_MS / HARNESS_PERIOD_MS;
    /* Invariant: ticks 0..tick_index-1 each read once, and no line was logged. */
    for (uint64_t tick_index = 0; tick_index < reads_per_window; tick_index++) {
        uint64_t now_ms = tick_index * HARNESS_PERIOD_MS;
        uint64_t lateness_us = tick_index == 30 ? 4000 : 110;
        harness_push_raw(&harness, 400);
        CHECK_EQ(gt_soil_loop_tick_us(harness.loop, now_ms, now_ms * 1000u + lateness_us), GT_OK);
    }
    CHECK_EQ(harness_count(&harness, "sample_stats"), 0);

    harness_push_raw(&harness, 400);
    CHECK_EQ(gt_soil_loop_tick_us(harness.loop, GT_SOIL_STATS_WINDOW_MS,
                                  GT_SOIL_STATS_WINDOW_MS * 1000ull + 110), GT_OK);
    CHECK_EQ(harness_count(&harness, "sample_stats"), 1);
    int line = harness_find(&harness, "sample_stats");
    CHECK(line >= 0 && strcmp(harness.logs.fields[line],
                              "samples=60 p50_us=110 p99_us=4000 max_us=4000") == 0);
    CHECK_EQ(harness.sock.n_sent, reads_per_window + 1);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLS-07: finish logs the partial window, once ----
 * A stop 3 reads into a window (95, 110 and 300 µs late) still reports
 * them: finish logs one sample_stats line for those 3. A second finish
 * has an empty window and logs nothing, and a NULL loop is a no-op. */
static void test_sls07_finish_logs_partial_window(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    const uint64_t lateness_us[3] = { 95, 110, 300 };
    /* Invariant: ticks 0..tick_index-1 each read once. */
    for (uint64_t tick_index = 0; tick_index < 3; tick_index++) {
        uint64_t now_ms = tick_index * HARNESS_PERIOD_MS;
        harness_push_raw(&harness, 400);
        CHECK_EQ(gt_soil_loop_tick_us(harness.loop, now_ms,
                                      now_ms * 1000u + lateness_us[tick_index]), GT_OK);
    }

    gt_soil_loop_finish(harness.loop, 150000);
    CHECK_EQ(harness_count(&harness, "sample_stats"), 1);
    int line = harness_find(&harness, "sample_stats");
    CHECK(line >= 0 && strcmp(harness.logs.fields[line],
                              "samples=3 p50_us=110 p99_us=300 max_us=300") == 0);

    gt_soil_loop_finish(harness.loop, 160000);
    CHECK_EQ(harness_count(&harness, "sample_stats"), 1);
    gt_soil_loop_finish(NULL, 160000);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLS-08: finish sends the pending GAP ----
 * DATA 0 goes out at 0 s; the reads at 60, 120 and 180 s fail, so 3 slots
 * wait in the missed tracker. A stop at 200 s must not drop them (the rest
 * of loss path 1, SoakTargets.md): finish sends one GAP {counter 1,
 * 3 readings, read_ms 60000} and moves the counter to 4 = 1 DATA + 3 GAP
 * readings, so soil_stop counter= still matches the log. A second finish
 * has nothing pending and sends nothing. */
static void test_sls08_finish_sends_pending_gap(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 400);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 0), GT_OK);
    /* Invariant: slots 1..slot_index-1 each failed one read. */
    for (uint64_t slot_index = 1; slot_index <= 3; slot_index++) {
        harness_fail_next_read(&harness);
        CHECK_EQ(gt_soil_loop_tick(harness.loop, slot_index * HARNESS_PERIOD_MS), GT_OK);
    }
    CHECK_EQ(harness.sock.n_sent, 1);
    CHECK_EQ(gt_soil_loop_counter(harness.loop), 1);

    gt_soil_loop_finish(harness.loop, 200000);
    CHECK_EQ(harness.sock.n_sent, 2);
    gt_msg gap;
    CHECK_EQ(harness_sent(&harness, 1, &gap), GT_OK);
    CHECK_EQ(gap.type, GT_MSG_GAP);
    CHECK_EQ(gap.sensor_id, GT_SENSOR_SOIL);
    CHECK_EQ(gap.counter, 1);
    CHECK_EQ(gap.value, 3);
    CHECK_EQ(gap.read_ms, HARNESS_PERIOD_MS);
    CHECK_EQ(gt_soil_loop_counter(harness.loop), 4);

    gt_soil_loop_finish(harness.loop, 210000);
    CHECK_EQ(harness.sock.n_sent, 2);
    CHECK_EQ(gt_soil_loop_counter(harness.loop), 4);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLS-09: finish with nothing pending sends nothing ----
 * Two good reads (DATA 0 and 1), then a stop: no skipped slots, so finish
 * sends no message and leaves the counter at 2. */
static void test_sls09_finish_nothing_pending(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 400);
    harness_push_raw(&harness, 410);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 0), GT_OK);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, HARNESS_PERIOD_MS), GT_OK);
    CHECK_EQ(harness.sock.n_sent, 2);

    gt_soil_loop_finish(harness.loop, 90000);
    CHECK_EQ(harness.sock.n_sent, 2);
    CHECK_EQ(gt_soil_loop_counter(harness.loop), 2);

    gt_soil_loop_destroy(harness.loop);
}

static const test_case_t tests[] = {
    {"SLS-01", "first tick opens, reads, sends the reading",
     test_sls01_first_tick_sends_reading},
    {"SLS-02", "one reading per period", test_sls02_one_reading_per_period},
    {"SLS-03", "missed slots skipped, not read in a burst",
     test_sls03_overrun_skips_missed_slots},
    {"SLS-04", "failed read sends nothing, keeps counter",
     test_sls04_failed_read_sends_nothing},
    {"SLS-05", "each DATA carries the read's time as read_ms",
     test_sls05_data_carries_read_ms},
    {"SLS-06", "one sample_stats line per 60 min window",
     test_sls06_sample_stats_per_window},
    {"SLS-07", "finish logs the partial window, once",
     test_sls07_finish_logs_partial_window},
    {"SLS-08", "finish sends the pending GAP", test_sls08_finish_sends_pending_gap},
    {"SLS-09", "finish with nothing pending sends nothing",
     test_sls09_finish_nothing_pending},
};

int main(void)
{
    return RUN_TESTS(tests);
}
