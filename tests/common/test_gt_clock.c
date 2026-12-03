/* Tests for the shared clock reads (src/common/gt_clock.c): gt_wall_us,
 * gt_monotonic_us, gt_monotonic_ms.
 *
 * Purpose: these three replace private copies in several processes, so
 * the tests pin down what every caller relies on: the monotonic clock
 * never goes backwards and really advances, the ms and us readings come
 * from the same clock, and the wall reading is the real time of day in
 * microseconds. Implements CLK-01 through CLK-04.
 *
 * What these tests cannot prove: behavior across an NTP step on the Pi
 * (CLOCK_MONOTONIC is defined not to jump; that is the kernel's promise). */
#include <stdint.h>
#include <time.h>

#include "check.h"
#include "gt_clock.h"

#define READ_REPEATS     1000
#define SLEEP_MS         10
#define WALL_SLACK_S     2      /* time() and gt_wall_us may straddle a second */

/* ---- CLK-01: monotonic us never goes backwards ---- */
static void test_clk01_monotonic_never_backwards(void)
{
    uint64_t previous_us = gt_monotonic_us();
    /* invariant: previous_us is the latest reading, and no reading so far
     * was smaller than the one before it */
    for (int read_index = 0; read_index < READ_REPEATS; read_index++) {
        uint64_t current_us = gt_monotonic_us();
        CHECK(current_us >= previous_us);
        previous_us = current_us;
    }
}

/* ---- CLK-02: ms reading lies between two us readings ---- */
static void test_clk02_ms_matches_us(void)
{
    uint64_t before_us = gt_monotonic_us();
    uint64_t middle_ms = gt_monotonic_ms();
    uint64_t after_us = gt_monotonic_us();
    CHECK(middle_ms >= before_us / 1000u);
    CHECK(middle_ms <= after_us / 1000u);
}

/* ---- CLK-03: monotonic advances across a sleep ---- */
static void test_clk03_monotonic_advances(void)
{
    /* struct timespec holds a duration as whole seconds (tv_sec) plus
     * nanoseconds (tv_nsec); nanosleep sleeps for at least that long. */
    struct timespec pause = { .tv_sec = 0, .tv_nsec = SLEEP_MS * 1000000L };
    uint64_t start_us = gt_monotonic_us();
    nanosleep(&pause, NULL);
    uint64_t end_us = gt_monotonic_us();
    CHECK(end_us - start_us >= (uint64_t)SLEEP_MS * 1000u);
}

/* ---- CLK-04: wall us agrees with time() ---- */
static void test_clk04_wall_matches_time(void)
{
    /* time_t is the C library's type for seconds since 1970-01-01 UTC. */
    time_t before_s = time(NULL);
    uint64_t wall_s = gt_wall_us() / 1000000u;
    time_t after_s = time(NULL);
    CHECK(wall_s + WALL_SLACK_S >= (uint64_t)before_s);
    CHECK(wall_s <= (uint64_t)after_s + WALL_SLACK_S);
}

static const test_case_t tests[] = {
    { "CLK-01", "monotonic us never goes backwards", test_clk01_monotonic_never_backwards },
    { "CLK-02", "ms reading lies between two us reads", test_clk02_ms_matches_us },
    { "CLK-03", "monotonic advances across a sleep", test_clk03_monotonic_advances },
    { "CLK-04", "wall us agrees with time()", test_clk04_wall_matches_time },
};

int main(void) { return RUN_TESTS(tests); }
