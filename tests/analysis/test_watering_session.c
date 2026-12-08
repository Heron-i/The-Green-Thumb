/* Unit tests for one-event-per-session in the watering detector
 * (src/analysis/watering_detect.c): the 2 h lockout after a watering.
 *
 * Purpose: the "prevent multiple watering events for a single watering
 * session" requirement: wet soil staying wet, or a second pour soon after
 * the first, must not text the user again. The rules (watering_detect.h),
 * with dry 400 / wet 1200 (rise 240): after an event the baseline starts
 * empty, readings rebuild it, and no candidate can start while a reading's
 * time is before the event's start_us + 2 h. Readings are 60 s apart, so
 * the lockout is 120 periods. Run under make test / asan / memcheck.
 * Implements AWL-01 through AWL-04. */
#include <stdint.h>

#include "check.h"
#include "ipc.h"
#include "watering_detect.h"
#include "watering_harness.h"

#define T0_US     SOIL_HARNESS_T0_US
#define PERIOD_US SOIL_HARNESS_PERIOD_US

/* ---- AWL-01: soil that stays wet raises one event ----
 * 5 x 450, then 900 for 3 hours: one event, nothing more. */
static void test_awl01_staying_wet_one_event(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    watering_feed_readings(&detector, next_us, 180u, 900u);

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(detector.events, 1u);
}

/* ---- AWL-02: a second pour inside the lockout is the same session ----
 * A watering to 900, 10 more 900s, then a second pour to 1200 (+300 over
 * the rebuilt 900 baseline) for 10 readings, all within 2 h: one event. */
static void test_awl02_second_pour_same_session(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    next_us = watering_feed_readings(&detector, next_us, 14u, 900u);
    watering_feed_readings(&detector, next_us, 10u, 1200u);

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(detector.candidate, 0);
}

/* ---- AWL-03: a watering after the lockout is a new event ----
 * A watering starting at T0 + 5 periods, then 130 x 450 (the pot dries
 * past the lockout), then 4 x 900: two events, the second starting at the
 * first of those 900s. */
static void test_awl03_new_session_after_lockout(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    next_us = watering_feed_readings(&detector, next_us, 4u, 900u);
    next_us = watering_feed_readings(&detector, next_us, 130u, 450u);
    uint64_t second_start_us = next_us;
    watering_feed_readings(&detector, next_us, 4u, 900u);

    CHECK_EQ(rec.event_total, 2u);
    CHECK_EQ(rec.events[1].start_us, second_start_us);
    CHECK_EQ(rec.events[1].before_raw, 450u);
    CHECK_EQ(detector.events, 2u);
}

/* ---- AWL-04: the lockout ends exactly 2 h after the event's start ----
 * The first event starts at S = T0 + 5 periods, so the lockout runs until
 * S + 120 periods = T0 + 125. 450s fill up to T0 + 123; a 900 at T0 + 124
 * is still locked out (it joins the baseline: median stays 450); the 900
 * at T0 + 125 is the first allowed candidate, and three more confirm a
 * second event starting there. */
static void test_awl04_lockout_boundary(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    next_us = watering_feed_readings(&detector, next_us, 4u, 900u);
    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(next_us, T0_US + 9u * PERIOD_US);

    next_us = watering_feed_readings(&detector, next_us, 115u, 450u);   /* T0+9 .. T0+123 */
    next_us = watering_feed_readings(&detector, next_us, 1u, 900u);     /* T0+124: locked */
    CHECK_EQ(detector.candidate, 0);
    watering_feed_readings(&detector, next_us, 4u, 900u);               /* T0+125 .. */

    CHECK_EQ(rec.event_total, 2u);
    CHECK_EQ(rec.events[1].start_us, T0_US + 125u * PERIOD_US);
}

static const test_case_t tests[] = {
    { "AWL-01", "soil that stays wet raises one event",     test_awl01_staying_wet_one_event },
    { "AWL-02", "second pour inside lockout: same session", test_awl02_second_pour_same_session },
    { "AWL-03", "watering after lockout is a new event",    test_awl03_new_session_after_lockout },
    { "AWL-04", "lockout ends exactly 2 h after start",     test_awl04_lockout_boundary },
};

int main(void)
{
    return RUN_TESTS(tests);
}
