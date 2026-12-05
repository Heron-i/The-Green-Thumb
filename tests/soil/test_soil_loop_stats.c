/* Unit tests for the soil loop's jitter window and stop (src/soil/soil_loop.c):
 * gt_soil_loop_tick_us, gt_soil_loop_tick and gt_soil_loop_finish.
 *
 * Purpose: prove the soil process can report sampling jitter the way the
 * light process does (SoakTargets.md C2; DESIGN.md Evaluation plan,
 * "Sampling jitter": p99 < 10 ms). Each read the loop tries adds its
 * lateness, now_us minus the slot's due time in µs, to a 60 min window. The
 * first tick at or past the window's end logs one `sample_stats samples=N
 * p50_us=A p99_us=B max_us=C` line; finish logs the partial window at stop
 * and sends any GAP still pending, so soil_stop counter= matches the log.
 * Each sample_stats line, and finish, also logs `i2c_stats reads=N
 * first_fail=F failed=S` (DESIGN.md "I2C read failure rate"), counting
 * attempted sample reads only: the offline probe's reinit never counts.
 * Time is passed in, so nothing waits. Runs against fake_i2c and fake_sock.
 * Run under make test / asan / memcheck. Implements SLT-01 through SLT-09.
 *
 * At 1 read per 60 s a window holds 60 samples, so its nearest-rank p99 is
 * the 60th smallest: the window's max (SLT-01). The soak report pools the
 * windows for a finer p99.
 *
 * What these tests cannot prove: real jitter on the Pi. That's the main's
 * sleep, measured from the soil sample_stats lines under the service. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "soil_loop_harness.h"

/* Microseconds in one millisecond, for building now_us from a slot time. */
#define US_PER_MS 1000u

/* Tick the loop at `slot_ms + lateness_us`, reading the clock once the way
 * the main does: now_us is the exact time, now_ms is it cut to whole ms. */
static gt_status tick_late(soil_harness *harness, uint64_t slot_ms, uint64_t lateness_us)
{
    uint64_t now_us = slot_ms * US_PER_MS + lateness_us;
    return gt_soil_loop_tick_us(harness->loop, now_us / US_PER_MS, now_us);
}

/* The fields of the only sample_stats line logged, or NULL if there is
 * none or more than one. */
static const char *stats_fields(const soil_harness *harness)
{
    if (harness_count(harness, "sample_stats") != 1) {
        return NULL;
    }
    return harness->logs.fields[harness_find(harness, "sample_stats")];
}

/* ---- SLT-01: one sample_stats line per 60 min window ----
 * 60 reads at 0..3540000 ms, each 3000 µs late except slot 30's, 7000 µs
 * late. No line while the window is open; the tick at 3600000 ms (the
 * window's end) logs exactly one, at INFO, for those 60 reads. p50 is 3000;
 * p99 by nearest rank is the 60th smallest, so it equals max_us, 7000. */
static void test_slt01_sample_stats_per_window(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    const uint32_t reads_per_window = GT_SOIL_STATS_WINDOW_MS / HARNESS_PERIOD_MS;
    CHECK_EQ(reads_per_window, 60);

    /* Invariant: slots 0..slot_index-1 each read once, and no line was logged. */
    for (uint32_t slot_index = 0; slot_index < reads_per_window; slot_index++) {
        harness_push_raw(&harness, 400);
        uint64_t lateness_us = slot_index == 30 ? 7000 : 3000;
        CHECK_EQ(tick_late(&harness, (uint64_t)slot_index * HARNESS_PERIOD_MS, lateness_us),
                 GT_OK);
    }
    CHECK_EQ(harness.sock.n_sent, reads_per_window);
    CHECK_EQ(harness_count(&harness, "sample_stats"), 0);

    harness_push_raw(&harness, 400);
    CHECK_EQ(tick_late(&harness, GT_SOIL_STATS_WINDOW_MS, 3000), GT_OK);
    const char *fields = stats_fields(&harness);
    CHECK(fields != NULL &&
          strcmp(fields, "samples=60 p50_us=3000 p99_us=7000 max_us=7000") == 0);
    int line = harness_find(&harness, "sample_stats");
    CHECK(line >= 0 && harness.logs.level[line] == GT_LOG_INFO);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLT-02: lateness counts from the slot's due time ----
 * The loop is created at 5000 ms, so slots fall at 5000, 65000, 125000 ...
 * Reads at 5000 ms + 400 µs and 65000 ms + 1200 µs, then a tick at
 * 185000 ms + 2500 µs: an overrun that skips the 125000 slot and reads the
 * 185000 one, 2500 µs after its due time (not 60 s late). finish reports
 * the 3 reads: p50 (2nd smallest) 1200, p99 and max 2500. */
static void test_slt02_lateness_from_slot_due_time(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 5000);
    harness_push_raw(&harness, 300);
    harness_push_raw(&harness, 500);
    harness_push_raw(&harness, 700);

    CHECK_EQ(tick_late(&harness, 5000, 400), GT_OK);
    CHECK_EQ(tick_late(&harness, 65000, 1200), GT_OK);
    CHECK_EQ(tick_late(&harness, 185000, 2500), GT_OK);
    CHECK_EQ(harness_count(&harness, "sample_overrun"), 1);

    gt_soil_loop_finish(harness.loop, 190000);
    const char *fields = stats_fields(&harness);
    CHECK(fields != NULL &&
          strcmp(fields, "samples=3 p50_us=1200 p99_us=2500 max_us=2500") == 0);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLT-03: a slot with no read tried adds no sample ----
 * The open fails at 0 ms, so slot 0 comes due with no sensor: no read, so
 * no lateness. The open at 5000 ms works but isn't a scheduled read either.
 * Only the 60000 ms read, 1000 µs late, is in the window. */
static void test_slt03_no_read_no_sample(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness.bus.fail_opens = 1;

    CHECK_EQ(tick_late(&harness, 0, 0), GT_OK);
    CHECK_EQ(tick_late(&harness, GT_HEALTH_RETRY_MS, 0), GT_OK);
    CHECK_EQ(harness_count(&harness, "sensor_online"), 1);
    harness_push_raw(&harness, 390);
    CHECK_EQ(tick_late(&harness, HARNESS_PERIOD_MS, 1000), GT_OK);

    gt_soil_loop_finish(harness.loop, HARNESS_PERIOD_MS + 500);
    const char *fields = stats_fields(&harness);
    CHECK(fields != NULL &&
          strcmp(fields, "samples=1 p50_us=1000 p99_us=1000 max_us=1000") == 0);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLT-04: finish logs the partial window, once ----
 * A stop 3 reads into a window (95, 110 and 300 µs late) still reports
 * them: finish logs one sample_stats line for those 3. A second finish has
 * an empty window and logs nothing, and a NULL loop is a no-op. */
static void test_slt04_finish_logs_partial_window(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    const uint64_t lateness_us[3] = { 95, 110, 300 };
    /* Invariant: slots 0..slot_index-1 each read once. */
    for (uint32_t slot_index = 0; slot_index < 3; slot_index++) {
        harness_push_raw(&harness, 400);
        CHECK_EQ(tick_late(&harness, (uint64_t)slot_index * HARNESS_PERIOD_MS,
                           lateness_us[slot_index]), GT_OK);
    }

    gt_soil_loop_finish(harness.loop, 150000);
    const char *fields = stats_fields(&harness);
    CHECK(fields != NULL && strcmp(fields, "samples=3 p50_us=110 p99_us=300 max_us=300") == 0);

    gt_soil_loop_finish(harness.loop, 160000);
    CHECK_EQ(harness_count(&harness, "sample_stats"), 1);
    gt_soil_loop_finish(NULL, 160000);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLT-05: finish sends the pending GAP ----
 * DATA 0 goes out at 0 ms; the reads at 60000 and 120000 ms fail, so 2
 * slots wait in the missed tracker. A stop at 150000 ms must not drop them
 * (the rest of loss path 1, SoakTargets.md): finish sends one GAP {counter
 * 1, 2 readings, read_ms 60000} and moves the counter to 3 = 1 DATA + 2 GAP
 * readings, so soil_stop counter= still matches the log. A second finish
 * has nothing pending and sends nothing. */
static void test_slt05_finish_sends_pending_gap(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 400);
    CHECK_EQ(tick_late(&harness, 0, 0), GT_OK);
    harness_fail_next_read(&harness);
    CHECK_EQ(tick_late(&harness, HARNESS_PERIOD_MS, 0), GT_OK);
    harness_fail_next_read(&harness);
    CHECK_EQ(tick_late(&harness, 2 * HARNESS_PERIOD_MS, 0), GT_OK);
    CHECK_EQ(harness.sock.n_sent, 1);
    CHECK_EQ(gt_soil_loop_counter(harness.loop), 1);

    gt_soil_loop_finish(harness.loop, 150000);
    CHECK_EQ(harness.sock.n_sent, 2);
    gt_msg message;
    CHECK_EQ(harness_sent(&harness, 1, &message), GT_OK);
    CHECK_EQ(message.type, GT_MSG_GAP);
    CHECK_EQ(message.sensor_id, GT_SENSOR_SOIL);
    CHECK_EQ(message.counter, 1);
    CHECK_EQ(message.value, 2);
    CHECK_EQ(message.read_ms, HARNESS_PERIOD_MS);
    CHECK_EQ(gt_soil_loop_counter(harness.loop), 3);

    gt_soil_loop_finish(harness.loop, 160000);
    CHECK_EQ(harness.sock.n_sent, 2);
    CHECK_EQ(gt_soil_loop_counter(harness.loop), 3);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLT-06: finish with nothing pending sends nothing ----
 * Two good reads (DATA 0 and 1), then a stop: no skipped slots, so finish
 * sends no message and leaves the counter at 2. */
static void test_slt06_finish_nothing_pending(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 400);
    harness_push_raw(&harness, 410);
    CHECK_EQ(tick_late(&harness, 0, 0), GT_OK);
    CHECK_EQ(tick_late(&harness, HARNESS_PERIOD_MS, 0), GT_OK);
    CHECK_EQ(harness.sock.n_sent, 2);

    gt_soil_loop_finish(harness.loop, 90000);
    CHECK_EQ(harness.sock.n_sent, 2);
    CHECK_EQ(gt_soil_loop_counter(harness.loop), 2);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLT-07: ms-only tick counts whole ms; NULL rejected ----
 * gt_soil_loop_tick(loop, now_ms) is gt_soil_loop_tick_us with now_us =
 * now_ms * 1000, so a read at 60004 ms is 4000 µs late. A NULL loop gives
 * GT_ERR_INVAL from gt_soil_loop_tick_us. */
static void test_slt07_ms_tick_and_null(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 400);
    harness_push_raw(&harness, 410);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 0), GT_OK);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, HARNESS_PERIOD_MS + 4), GT_OK);

    gt_soil_loop_finish(harness.loop, 90000);
    const char *fields = stats_fields(&harness);
    CHECK(fields != NULL && strcmp(fields, "samples=2 p50_us=0 p99_us=4000 max_us=4000") == 0);

    CHECK_EQ(gt_soil_loop_tick_us(NULL, 0, 0), GT_ERR_INVAL);

    gt_soil_loop_destroy(harness.loop);
}

/* Index of the last `event` logged, or -1 if it never was. */
static int last_logged(const soil_harness *harness, const char *event)
{
    int found = -1;
    /* Invariant: found is the last match in logs[0..log_index-1], or -1. */
    for (int log_index = 0; log_index < harness->logs.count; log_index++) {
        if (strcmp(harness->logs.event[log_index], event) == 0) {
            found = log_index;
        }
    }
    return found;
}

/* ---- SLT-08: i2c_stats comes with each stats line ----
 * 60 reads in the first window; slot 5's first attempt fails and its
 * retry works. The window's end logs sample_stats, then i2c_stats at INFO
 * with reads=60 first_fail=1 failed=0 (one read per slot, retries
 * included). That tick reads too, so finish logs reads=61. */
static void test_slt08_i2c_stats_with_stats_line(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    const uint32_t reads_per_window = GT_SOIL_STATS_WINDOW_MS / HARNESS_PERIOD_MS;

    /* Invariant: slots 0..slot_index-1 each made one counted read. */
    for (uint32_t slot_index = 0; slot_index < reads_per_window; slot_index++) {
        harness_push_raw(&harness, 400);
        if (slot_index == 5) {
            harness.bus.i2c.fail_reads = 1;   /* first attempt fails, the retry works */
        }
        CHECK_EQ(gt_soil_loop_tick(harness.loop, (uint64_t)slot_index * HARNESS_PERIOD_MS),
                 GT_OK);
    }
    CHECK_EQ(harness_count(&harness, "i2c_stats"), 0);

    harness_push_raw(&harness, 400);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, GT_SOIL_STATS_WINDOW_MS), GT_OK);
    CHECK_EQ(harness_count(&harness, "i2c_stats"), 1);
    int stats_line = harness_find(&harness, "sample_stats");
    int i2c_line = harness_find(&harness, "i2c_stats");
    CHECK(stats_line >= 0 && i2c_line > stats_line);
    CHECK(i2c_line >= 0 && harness.logs.level[i2c_line] == GT_LOG_INFO);
    CHECK(i2c_line >= 0 &&
          strcmp(harness.logs.fields[i2c_line], "reads=60 first_fail=1 failed=0") == 0);

    gt_soil_loop_finish(harness.loop, GT_SOIL_STATS_WINDOW_MS + 30000);
    CHECK_EQ(harness_count(&harness, "i2c_stats"), 2);
    int last_line = last_logged(&harness, "i2c_stats");
    CHECK(last_line >= 0 &&
          strcmp(harness.logs.fields[last_line], "reads=61 first_fail=1 failed=0") == 0);

    gt_soil_loop_destroy(harness.loop);
}

/* ---- SLT-09: offline probes don't count; next read does ----
 * Slot 0 reads, then slots 1..10 fail and the sensor goes offline: 11 / 10
 * / 10. Two probes 5 s apart are NACKed at the reset, then a third
 * reinit works and the sensor is online: a probe is a reinit, never a
 * sample read, so still 11 / 10 / 10. The next slot's read is a sample
 * read and counts, so finish logs reads=12 first_fail=10 failed=10. */
static void test_slt09_probes_not_counted(void)
{
    soil_harness harness;
    harness_start(&harness, HARNESS_PERIOD_MS, 0);
    harness_push_raw(&harness, 400);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, 0), GT_OK);
    uint64_t offline_at = 0;
    /* Invariant: slots 1..slot_index-1 each failed one counted read. */
    for (int slot_index = 1; slot_index <= GT_HEALTH_OFFLINE_AFTER; slot_index++) {
        offline_at = (uint64_t)slot_index * HARNESS_PERIOD_MS;
        harness_fail_next_read(&harness);
        CHECK_EQ(gt_soil_loop_tick(harness.loop, offline_at), GT_OK);
    }
    CHECK_EQ(harness_count(&harness, "sensor_offline"), 1);

    harness.bus.i2c.fail_writes = 2;   /* the next two probes are NACKed at the reset */
    CHECK_EQ(gt_soil_loop_tick(harness.loop, offline_at + GT_HEALTH_RETRY_MS), GT_OK);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, offline_at + 2 * GT_HEALTH_RETRY_MS), GT_OK);
    CHECK_EQ(harness_count(&harness, "sensor_online"), 0);
    harness_push_hw_id(&harness);
    CHECK_EQ(gt_soil_loop_tick(harness.loop, offline_at + 3 * GT_HEALTH_RETRY_MS), GT_OK);
    CHECK_EQ(harness_count(&harness, "sensor_online"), 1);

    harness_push_raw(&harness, 820);
    uint64_t next_slot_ms = offline_at + HARNESS_PERIOD_MS;
    CHECK_EQ(gt_soil_loop_tick(harness.loop, next_slot_ms), GT_OK);

    gt_soil_loop_finish(harness.loop, next_slot_ms + 1000);
    int last_line = last_logged(&harness, "i2c_stats");
    CHECK(last_line >= 0 &&
          strcmp(harness.logs.fields[last_line], "reads=12 first_fail=10 failed=10") == 0);

    gt_soil_loop_destroy(harness.loop);
}

static const test_case_t tests[] = {
    {"SLT-01", "one sample_stats line per 60 min window",
     test_slt01_sample_stats_per_window},
    {"SLT-02", "lateness counts from the slot's due time",
     test_slt02_lateness_from_slot_due_time},
    {"SLT-03", "a slot with no read tried adds no sample",
     test_slt03_no_read_no_sample},
    {"SLT-04", "finish logs the partial window, once",
     test_slt04_finish_logs_partial_window},
    {"SLT-05", "finish sends the pending GAP",
     test_slt05_finish_sends_pending_gap},
    {"SLT-06", "finish with nothing pending sends nothing",
     test_slt06_finish_nothing_pending},
    {"SLT-07", "ms-only tick counts whole ms; NULL rejected",
     test_slt07_ms_tick_and_null},
    {"SLT-08", "i2c_stats comes with each stats line",
     test_slt08_i2c_stats_with_stats_line},
    {"SLT-09", "offline probes don't count; next read does",
     test_slt09_probes_not_counted},
};

int main(void)
{
    return RUN_TESTS(tests);
}
