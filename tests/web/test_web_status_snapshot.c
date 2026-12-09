/* Unit tests for what the dashboard shows at a given time
 * (src/web/web_status.c): gt_web_status_snapshot.
 *
 * Purpose: prove each sensor is shown as no_data / online / stale /
 * offline by the rules in web_status.h, that the plant status follows the
 * active problems in priority order (no data at all, then a sensor
 * problem, needs water, overwatered, low light, ok), and that each active
 * problem is on the notification list with its gt_notify_msg_format wording.
 * Implements WSS-01 through WSS-09.
 *
 * What these tests cannot prove: that the wall clock on the Pi is right.
 * Ages are wall now minus the record's time, as the hub stamped it. */
#include <string.h>

#include "check.h"
#include "web_fixture.h"
#include "web_status.h"

static gt_web_status status;   /* static: the struct is about 12 KiB */
static gt_web_snapshot snapshot;

/* 1 if the snapshot's active list holds an event of `kind`. */
static int has_active(const char *kind)
{
    /* Invariant: entries 0..index-1 are not `kind`. */
    for (uint32_t index = 0; index < snapshot.active_count; index++) {
        if (strcmp(snapshot.active[index].kind, kind) == 0) {
            return 1;
        }
    }
    return 0;
}

/* ---- WSS-01: no records at all is "unknown", both sensors no_data ---- */
static void test_wss01_empty_is_unknown(void)
{
    web_status_default(&status);
    gt_web_status_snapshot(&status, WEB_T0, &snapshot);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_UNKNOWN);
    CHECK_EQ(snapshot.light.state, GT_WEB_SENSOR_NO_DATA);
    CHECK_EQ(snapshot.soil.state, GT_WEB_SENSOR_NO_DATA);
    CHECK_EQ(snapshot.active_count, 0);
    CHECK_EQ(snapshot.now_us, WEB_T0);
    CHECK_EQ(snapshot.soil_dry_raw, GT_ANALYSIS_SOIL_DRY_RAW);
    CHECK_EQ(snapshot.soil_wet_raw, GT_ANALYSIS_SOIL_WET_RAW);
}

/* ---- WSS-02: fresh readings in range are online and "ok" ---- */
static void test_wss02_fresh_readings_are_ok(void)
{
    web_status_default(&status);
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0, 800);
    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0 + WEB_SEC_US, 1200);
    gt_web_status_snapshot(&status, WEB_T0 + 30u * WEB_SEC_US, &snapshot);
    CHECK_EQ(snapshot.light.state, GT_WEB_SENSOR_ONLINE);
    CHECK_EQ(snapshot.soil.state, GT_WEB_SENSOR_ONLINE);
    CHECK_EQ(snapshot.soil.age_us, 30u * WEB_SEC_US);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_OK);
    CHECK_EQ(snapshot.active_count, 0);
}

/* ---- WSS-03: light is stale once its newest reading is over 3 min old ----
 * Exactly at the limit still counts as online. */
static void test_wss03_light_stale_after_limit(void)
{
    web_status_default(&status);
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0, 800);
    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0, 1200);
    gt_web_status_snapshot(&status, WEB_T0 + GT_WEB_LIGHT_STALE_US, &snapshot);
    CHECK_EQ(snapshot.light.state, GT_WEB_SENSOR_ONLINE);
    gt_web_status_snapshot(&status, WEB_T0 + GT_WEB_LIGHT_STALE_US + 1u, &snapshot);
    CHECK_EQ(snapshot.light.state, GT_WEB_SENSOR_STALE);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_SENSOR_PROBLEM);
    CHECK(has_active("sensor_offline"));
}

/* ---- WSS-04: soil is stale once its newest reading is over 5 min old ---- */
static void test_wss04_soil_stale_after_limit(void)
{
    web_status_default(&status);
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0, 800);
    gt_web_status_snapshot(&status, WEB_T0 + GT_WEB_SOIL_STALE_US, &snapshot);
    CHECK_EQ(snapshot.soil.state, GT_WEB_SENSOR_ONLINE);
    gt_web_status_snapshot(&status, WEB_T0 + GT_WEB_SOIL_STALE_US + 1u, &snapshot);
    CHECK_EQ(snapshot.soil.state, GT_WEB_SENSOR_STALE);
    CHECK(has_active("sensor_offline"));
}

/* ---- WSS-05: confirmed dry soil is "needs_water" with the dry text ---- */
static void test_wss05_dry_soil_needs_water(void)
{
    web_status_default(&status);
    web_feed_soil_run(&status, WEB_T0, GT_ANALYSIS_CONFIRM_READINGS, 300);
    uint64_t last_us = WEB_T0 + (GT_ANALYSIS_CONFIRM_READINGS - 1u) * WEB_MIN_US;
    web_feed_data(&status, GT_SENSOR_LIGHT, last_us, 1200);
    gt_web_status_snapshot(&status, last_us, &snapshot);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_NEEDS_WATER);
    CHECK_EQ(snapshot.active_count, 1);
    CHECK(strcmp(snapshot.active[0].kind, "soil_dry") == 0);
    CHECK(web_starts_with(snapshot.active[0].text, "Green Thumb: the soil is dry (reading 300"));
}

/* ---- WSS-06: soil wet for longer than the limit is "overwatered" ----
 * A 10 min limit stands in for the real 48 h, so the test stays short. */
static void test_wss06_wet_soil_is_overwatered(void)
{
    gt_analysis_cfg cfg;
    gt_analysis_cfg_default(&cfg);
    cfg.overwatered_us = 10u * WEB_MIN_US;
    CHECK_EQ(gt_web_status_init(&status, &cfg), GT_OK);
    web_feed_soil_run(&status, WEB_T0, 11, 1500);
    uint64_t last_us = WEB_T0 + 10u * WEB_MIN_US;
    web_feed_data(&status, GT_SENSOR_LIGHT, last_us, 1200);
    gt_web_status_snapshot(&status, last_us, &snapshot);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_OVERWATERED);
    CHECK(has_active("soil_wet"));
    CHECK(web_starts_with(snapshot.active[0].text, "Green Thumb: the soil has stayed too wet"));
}

/* ---- WSS-07: a sensor the analysis saw go quiet is offline ----
 * Light's last reading is 10 s before soil's: past light's 3 s timeout,
 * though not yet stale by wall time. */
static void test_wss07_quiet_sensor_is_offline(void)
{
    web_status_default(&status);
    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0, 1200);
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0 + 10u * WEB_SEC_US, 800);
    gt_web_status_snapshot(&status, WEB_T0 + 10u * WEB_SEC_US, &snapshot);
    CHECK_EQ(snapshot.light.state, GT_WEB_SENSOR_OFFLINE);
    CHECK_EQ(snapshot.soil.state, GT_WEB_SENSOR_ONLINE);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_SENSOR_PROBLEM);
    CHECK_EQ(snapshot.active[0].sensor_id, GT_SENSOR_LIGHT);
    CHECK(web_starts_with(snapshot.active[0].text, "Green Thumb: the light sensor"));
}

/* ---- WSS-08: a sensor problem outranks dry soil; both are listed ---- */
static void test_wss08_sensor_problem_comes_first(void)
{
    web_status_default(&status);
    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0, 1200);
    web_feed_soil_run(&status, WEB_T0 + WEB_MIN_US, GT_ANALYSIS_CONFIRM_READINGS, 300);
    uint64_t last_us = WEB_T0 + GT_ANALYSIS_CONFIRM_READINGS * WEB_MIN_US;
    gt_web_status_snapshot(&status, last_us, &snapshot);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_SENSOR_PROBLEM);
    CHECK_EQ(snapshot.active_count, 2);
    CHECK(strcmp(snapshot.active[0].kind, "sensor_offline") == 0);
    CHECK(strcmp(snapshot.active[1].kind, "soil_dry") == 0);
}

/* ---- WSS-09: a low-light verdict for yesterday shows today only ----
 * A full day at 10 lux is 240 lux-hours, far under the 6000 threshold. */
static void test_wss09_low_light_shows_next_day(void)
{
    web_status_default(&status);
    web_feed_light_run(&status, WEB_T0, 86400u, WEB_RAW_FOR_LUX(10));
    uint64_t next_day_us = WEB_T0 + WEB_DAY_US;
    web_feed_data(&status, GT_SENSOR_LIGHT, next_day_us, WEB_RAW_FOR_LUX(10));
    web_feed_data(&status, GT_SENSOR_SOIL, next_day_us, 800);

    gt_web_status_snapshot(&status, next_day_us + WEB_SEC_US, &snapshot);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_LOW_LIGHT);
    CHECK(has_active("low_light"));

    /* A day later the verdict is old news: not active any more. */
    uint64_t later_us = next_day_us + WEB_DAY_US;
    web_feed_data(&status, GT_SENSOR_LIGHT, later_us, WEB_RAW_FOR_LUX(10));
    web_feed_data(&status, GT_SENSOR_SOIL, later_us, 800);
    gt_web_status_snapshot(&status, later_us, &snapshot);
    CHECK(!has_active("low_light"));
}

static const test_case_t tests[] = {
    {"WSS-01", "no records is unknown, sensors no_data", test_wss01_empty_is_unknown},
    {"WSS-02", "fresh readings in range are ok", test_wss02_fresh_readings_are_ok},
    {"WSS-03", "light stale over 3 min old", test_wss03_light_stale_after_limit},
    {"WSS-04", "soil stale over 5 min old", test_wss04_soil_stale_after_limit},
    {"WSS-05", "confirmed dry soil is needs_water", test_wss05_dry_soil_needs_water},
    {"WSS-06", "long-wet soil is overwatered", test_wss06_wet_soil_is_overwatered},
    {"WSS-07", "a quiet sensor is offline", test_wss07_quiet_sensor_is_offline},
    {"WSS-08", "sensor problem outranks dry soil", test_wss08_sensor_problem_comes_first},
    {"WSS-09", "low light shows on the next day only", test_wss09_low_light_shows_next_day},
};

int main(void)
{
    return RUN_TESTS(tests);
}
