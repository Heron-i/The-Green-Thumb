/* Unit tests for the plant profile on the dashboard (src/web/web_status.c):
 * gt_web_status_set_profile and the "water every N days" reminder that
 * gt_web_status_snapshot adds.
 *
 * Purpose: prove the reminder is due exactly N days after the newer of the
 * last detected watering and the day the plant was set up, that a
 * detected watering restarts the count, that it is never shown for soil
 * that is too wet, that it makes the plant "needs_water" (behind sensor
 * problems), and that the snapshot carries the profile for the page's
 * header. Implements WSW-01 through WSW-06.
 *
 * What these tests cannot prove: that the user's N is right for the plant. */
#include <string.h>

#include "check.h"
#include "plant_profile.h"
#include "web_fixture.h"
#include "web_status.h"

static gt_web_status status;   /* static: the struct is large */
static gt_web_snapshot snapshot;

/* Fern, water every 3 days, set up at WEB_T0. */
static const gt_plant_profile fern = { .name = "Fern", .water_days = 3,
                                       .light = GT_PLANT_LIGHT_INDIRECT, .set_us = WEB_T0 };

/* Fresh soil (800, in range) and light readings at `when_us`, so both
 * sensors are online for a snapshot taken then. */
static void fresh_readings(uint64_t when_us)
{
    web_feed_data(&status, GT_SENSOR_SOIL, when_us, 800);
    web_feed_data(&status, GT_SENSOR_LIGHT, when_us, 1200);
}

/* The active item of `kind`, or NULL. */
static const gt_web_event *active_of(const char *kind)
{
    /* Invariant: none of active[0..index-1] is `kind`. */
    for (uint32_t index = 0; index < snapshot.active_count; index++) {
        if (strcmp(snapshot.active[index].kind, kind) == 0) {
            return &snapshot.active[index];
        }
    }
    return NULL;
}

/* ---- WSW-01: without a profile there is no reminder ---- */
static void test_wsw01_no_profile_no_reminder(void)
{
    web_status_default(&status);
    fresh_readings(WEB_T0 + 30u * WEB_DAY_US);
    gt_web_status_snapshot(&status, WEB_T0 + 30u * WEB_DAY_US, &snapshot);
    CHECK_EQ(snapshot.has_profile, 0);
    CHECK(active_of("water_due") == NULL);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_OK);
}

/* ---- WSW-02: due exactly N days after setup, with the plant's name ---- */
static void test_wsw02_due_after_n_days(void)
{
    web_status_default(&status);
    gt_web_status_set_profile(&status, &fern);
    uint64_t due_us = WEB_T0 + 3u * WEB_DAY_US;
    fresh_readings(due_us - WEB_SEC_US);
    gt_web_status_snapshot(&status, due_us - WEB_SEC_US, &snapshot);
    CHECK(active_of("water_due") == NULL);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_OK);

    fresh_readings(due_us + WEB_DAY_US);
    gt_web_status_snapshot(&status, due_us + WEB_DAY_US, &snapshot);
    const gt_web_event *due = active_of("water_due");
    CHECK(due != NULL);
    CHECK(due != NULL && strcmp(due->text, "Green Thumb: time to water Fern. It needs water "
                                           "every 3 days and it has been 4.") == 0);
    CHECK(due != NULL && due->event_us == due_us);
    CHECK(due != NULL && due->sensor_id == GT_SENSOR_SOIL);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_NEEDS_WATER);
}

/* ---- WSW-03: a detected watering restarts the count ----
 * Baseline 500, then a rise to 900 on day 2: due 3 days after that. */
static void test_wsw03_watering_restarts_count(void)
{
    web_status_default(&status);
    gt_web_status_set_profile(&status, &fern);
    uint64_t base_us = WEB_T0 + 2u * WEB_DAY_US;
    web_feed_soil_run(&status, base_us, GT_WATERING_BASELINE_READINGS, 500);
    uint64_t rise_us = base_us + GT_WATERING_BASELINE_READINGS * WEB_MIN_US;
    web_feed_soil_run(&status, rise_us, 1u + GT_WATERING_CONFIRM_READINGS, 900);
    uint64_t check_us = WEB_T0 + 4u * WEB_DAY_US;   /* 4 days after setup */
    fresh_readings(check_us);
    gt_web_status_snapshot(&status, check_us, &snapshot);
    CHECK_EQ(snapshot.has_watered, 1);
    CHECK(active_of("water_due") == NULL);
    fresh_readings(rise_us + 3u * WEB_DAY_US);
    gt_web_status_snapshot(&status, rise_us + 3u * WEB_DAY_US, &snapshot);
    const gt_web_event *due = active_of("water_due");
    CHECK(due != NULL && due->event_us == rise_us + 3u * WEB_DAY_US);
}

/* ---- WSW-04: never told to water soil that is too wet ---- */
static void test_wsw04_not_when_overwatered(void)
{
    gt_analysis_cfg cfg;
    gt_analysis_cfg_default(&cfg);
    cfg.overwatered_us = 10u * WEB_MIN_US;
    CHECK_EQ(gt_web_status_init(&status, &cfg), GT_OK);
    gt_web_status_set_profile(&status, &fern);
    uint64_t start_us = WEB_T0 + 5u * WEB_DAY_US;
    web_feed_soil_run(&status, start_us, 11, 1500);
    uint64_t last_us = start_us + 10u * WEB_MIN_US;
    web_feed_data(&status, GT_SENSOR_LIGHT, last_us, 1200);
    gt_web_status_snapshot(&status, last_us, &snapshot);
    CHECK(active_of("soil_wet") != NULL);
    CHECK(active_of("water_due") == NULL);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_OVERWATERED);
}

/* ---- WSW-05: a sensor problem still comes first ---- */
static void test_wsw05_sensor_problem_first(void)
{
    web_status_default(&status);
    gt_web_status_set_profile(&status, &fern);
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0 + 5u * WEB_DAY_US, 800);   /* no light at all */
    gt_web_status_snapshot(&status, WEB_T0 + 5u * WEB_DAY_US, &snapshot);
    CHECK_EQ(snapshot.plant, GT_WEB_PLANT_SENSOR_PROBLEM);
    CHECK(active_of("water_due") != NULL);   /* still listed, after the sensor */
    CHECK(strcmp(snapshot.active[0].kind, "sensor_no_data") == 0);
}

/* ---- WSW-06: the snapshot carries the profile; NULL clears it ---- */
static void test_wsw06_snapshot_carries_profile(void)
{
    web_status_default(&status);
    gt_web_status_set_profile(&status, &fern);
    fresh_readings(WEB_T0 + WEB_HOUR_US);
    gt_web_status_snapshot(&status, WEB_T0 + WEB_HOUR_US, &snapshot);
    CHECK_EQ(snapshot.has_profile, 1);
    CHECK(strcmp(snapshot.profile.name, "Fern") == 0);
    CHECK_EQ(snapshot.profile.water_days, 3);
    CHECK_EQ(snapshot.profile.light, GT_PLANT_LIGHT_INDIRECT);
    gt_web_status_set_profile(&status, NULL);
    gt_web_status_snapshot(&status, WEB_T0 + 9u * WEB_DAY_US, &snapshot);
    CHECK_EQ(snapshot.has_profile, 0);
    CHECK(active_of("water_due") == NULL);
    gt_web_status_set_profile(NULL, &fern);   /* a no-op, no crash */
}

static const test_case_t tests[] = {
    {"WSW-01", "without a profile there is no reminder", test_wsw01_no_profile_no_reminder},
    {"WSW-02", "due N days after setup, with the name", test_wsw02_due_after_n_days},
    {"WSW-03", "a detected watering restarts the count", test_wsw03_watering_restarts_count},
    {"WSW-04", "never water soil that is too wet", test_wsw04_not_when_overwatered},
    {"WSW-05", "a sensor problem still comes first", test_wsw05_sensor_problem_first},
    {"WSW-06", "the snapshot carries the profile", test_wsw06_snapshot_carries_profile},
};

int main(void)
{
    return RUN_TESTS(tests);
}
