/* Unit tests for the analysis engine's sensor_offline / sensor_online rule
 * by timeout (src/analysis/analysis.c): gt_analysis_feed with DATA records
 * spaced past a sensor's timeout.
 *
 * Purpose: prove DESIGN.md's *Plant-care alert correctness* sensor-offline
 * row and analysis.h's rule: when a record arrives more than a sensor's
 * timeout (the hub's: 3 s light, 180 s soil) after that sensor's last
 * DATA, one sensor_offline is raised, stamped when the timeout ran out
 * (last DATA + timeout), not when it was noticed. It is held, not
 * repeated, until a DATA from that sensor comes back, which raises one
 * sensor_online at that DATA's time. A sensor never seen is never offline.
 * Every case checks every alert kind, so a duplicate or stray alert fails
 * it. Pure logic: scripted records, no log on disk. Run under make test /
 * asan / memcheck. Implements AOF-01 through AOF-06.
 *
 * The engine checks timeouts only when a record arrives, on any sensor.
 * So a light DATA arriving late raises sensor_offline then at once
 * sensor_online; to see offline on its own, most cases let the *other*
 * sensor's record notice the silence. Soil readings used here are 500
 * (between the dry and wet lines: no soil alerts), and every script stays
 * inside one UTC day (no day judged). Offline from a GAP record is AGP. */
#include <stdint.h>

#include "analysis.h"
#include "analysis_harness.h"
#include "check.h"
#include "ipc.h"

#define SECOND_US        1000000ull
#define LIGHT_TIMEOUT_US GT_ANALYSIS_LIGHT_TIMEOUT_US   /* 3 s */
#define SOIL_TIMEOUT_US  GT_ANALYSIS_SOIL_TIMEOUT_US    /* 180 s */
#define SOIL_OK_RAW      500u
#define LIGHT_RAW        1200u

/* ---- AOF-01: light silent 4 s: one sensor_offline at last + 3 s ----
 * Light DATA at T0, then a soil record at T0 + 4 s notices it. */
static void test_aof01_light_silent_goes_offline(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed(&analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US, LIGHT_RAW));
    feed(&analysis, data_rec(GT_SENSOR_SOIL, HARNESS_T0_US + 4u * SECOND_US, SOIL_OK_RAW));

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SENSOR_OFFLINE] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].kind, GT_ALERT_SENSOR_OFFLINE);
    CHECK_EQ(rec.alerts[0].sensor_id, GT_SENSOR_LIGHT);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + LIGHT_TIMEOUT_US);
    CHECK_EQ(rec.alerts[0].value, 0u);
}

/* ---- AOF-02: exactly 3 s silent is not offline ----
 * The rule is now > last + timeout: a record at T0 + 3 s raises nothing,
 * one at T0 + 3 s + 1 us raises the offline (still stamped T0 + 3 s). */
static void test_aof02_exactly_timeout_not_offline(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed(&analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US, LIGHT_RAW));
    feed(&analysis, data_rec(GT_SENSOR_SOIL, HARNESS_T0_US + LIGHT_TIMEOUT_US, SOIL_OK_RAW));
    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);

    feed(&analysis, data_rec(GT_SENSOR_SOIL, HARNESS_T0_US + LIGHT_TIMEOUT_US + 1u, SOIL_OK_RAW));
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SENSOR_OFFLINE] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + LIGHT_TIMEOUT_US);
}

/* ---- AOF-03: light DATA returns: one sensor_online at its time ----
 * Light at T0, offline noticed by soil at T0 + 10 s, light back at
 * T0 + 20 s. Alerts in order: offline (T0 + 3 s), online (T0 + 20 s). */
static void test_aof03_data_returns_online(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed(&analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US, LIGHT_RAW));
    feed(&analysis, data_rec(GT_SENSOR_SOIL, HARNESS_T0_US + 10u * SECOND_US, SOIL_OK_RAW));
    feed(&analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US + 20u * SECOND_US, LIGHT_RAW));

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SENSOR_OFFLINE] = 1,
                                                     [GT_ALERT_SENSOR_ONLINE] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].kind, GT_ALERT_SENSOR_OFFLINE);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + LIGHT_TIMEOUT_US);
    CHECK_EQ(rec.alerts[1].kind, GT_ALERT_SENSOR_ONLINE);
    CHECK_EQ(rec.alerts[1].sensor_id, GT_SENSOR_LIGHT);
    CHECK_EQ(rec.alerts[1].timestamp_us, HARNESS_T0_US + 20u * SECOND_US);
    CHECK_EQ(rec.alerts[1].value, 0u);
}

/* ---- AOF-04: offline is held across later records, not repeated ----
 * Light at T0, then 10 soil readings a minute apart: one light offline.
 * Light comes back (online), then goes silent again for 10 more soil
 * readings: that is a new outage, so exactly one more offline. */
static void test_aof04_offline_held_no_duplicate(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed(&analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US, LIGHT_RAW));
    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US + 60u * SECOND_US, 10u,
                                     SOIL_OK_RAW);
    const uint32_t held[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SENSOR_OFFLINE] = 1 };
    EXPECT_ALERTS(&rec, held);

    uint64_t back_us = next_us;
    feed(&analysis, data_rec(GT_SENSOR_LIGHT, back_us, LIGHT_RAW));
    feed_soil_run(&analysis, back_us + 60u * SECOND_US, 10u, SOIL_OK_RAW);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SENSOR_OFFLINE] = 2,
                                                     [GT_ALERT_SENSOR_ONLINE] = 1 };
    EXPECT_ALERTS(&rec, expected);
    const gt_alert *second = harness_find_alert(&rec, GT_ALERT_SENSOR_OFFLINE, 1);
    CHECK(second != NULL);
    if (second != NULL) {
        CHECK_EQ(second->timestamp_us, back_us + LIGHT_TIMEOUT_US);
    }
}

/* ---- AOF-05: soil silent > 180 s while light flows: only soil offline ----
 * Soil at T0, then light every second from T0 + 1 s to T0 + 200 s. The
 * light record at T0 + 181 s notices soil's silence: one soil offline,
 * stamped T0 + 180 s. Light is never offline. Soil DATA then returns:
 * one soil online. */
static void test_aof05_soil_offline_light_unaffected(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed(&analysis, data_rec(GT_SENSOR_SOIL, HARNESS_T0_US, SOIL_OK_RAW));
    uint64_t next_us = feed_light_run(&analysis, HARNESS_T0_US + SECOND_US, 200u, LIGHT_RAW);
    const uint32_t offline_only[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SENSOR_OFFLINE] = 1 };
    EXPECT_ALERTS(&rec, offline_only);
    CHECK_EQ(rec.alerts[0].sensor_id, GT_SENSOR_SOIL);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + SOIL_TIMEOUT_US);

    feed(&analysis, data_rec(GT_SENSOR_SOIL, next_us, SOIL_OK_RAW));
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SENSOR_OFFLINE] = 1,
                                                     [GT_ALERT_SENSOR_ONLINE] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[1].sensor_id, GT_SENSOR_SOIL);
    CHECK_EQ(rec.alerts[1].timestamp_us, next_us);
}

/* ---- AOF-06: a sensor never seen is never offline ----
 * 10 minutes of soil readings and no light DATA at all: light has no
 * "last DATA" to time out from, so nothing is raised. */
static void test_aof06_unseen_sensor_never_offline(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed_soil_run(&analysis, HARNESS_T0_US, 10u, SOIL_OK_RAW);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
}

static const test_case_t tests[] = {
    { "AOF-01", "light silent 4 s: offline at last + 3 s",  test_aof01_light_silent_goes_offline },
    { "AOF-02", "exactly 3 s silent is not offline",        test_aof02_exactly_timeout_not_offline },
    { "AOF-03", "light DATA returns: one sensor_online",    test_aof03_data_returns_online },
    { "AOF-04", "offline held across records, no repeat",   test_aof04_offline_held_no_duplicate },
    { "AOF-05", "soil silent 180+ s: only soil offline",    test_aof05_soil_offline_light_unaffected },
    { "AOF-06", "a sensor never seen is never offline",     test_aof06_unseen_sensor_never_offline },
};

int main(void)
{
    return RUN_TESTS(tests);
}
