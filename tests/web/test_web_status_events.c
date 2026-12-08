/* Unit tests for the dashboard's notification history
 * (src/web/web_status.c): the events gt_web_status_feed records, read with
 * gt_web_status_event.
 *
 * Purpose: prove every plant-care notification the issue lists reaches the
 * history with the same wording as its SMS (gt_notify_msg_format):
 * watering reminders (soil_dry), overwatering, low light and its
 * not-enough-data variant, automatic watering detection, and sensor
 * failure and recovery. No SMS settings or network are involved, so the
 * page keeps working when texts can't be sent. Also that the history is a
 * ring of the newest GT_WEB_EVENTS_MAX events.
 * Implements WSE-01 through WSE-07.
 *
 * What these tests cannot prove: that a real plant triggers these alerts.
 * The alert rules themselves are tested in tests/analysis/. */
#include <string.h>

#include "check.h"
#include "web_fixture.h"
#include "web_status.h"

static gt_web_status status;   /* static: the struct is about 12 KiB */

/* 1 if the newest event is `kind` and its text starts with `prefix`. */
static int newest_is(const char *kind, const char *prefix)
{
    const gt_web_event *event = gt_web_status_event(&status, 0);
    return event != NULL && strcmp(event->kind, kind) == 0 && web_starts_with(event->text, prefix);
}

/* ---- WSE-01: soil dry and its clearing reach the history ---- */
static void test_wse01_dry_and_cleared(void)
{
    web_status_default(&status);
    CHECK(gt_web_status_event(&status, 0) == NULL);
    web_feed_soil_run(&status, WEB_T0, GT_ANALYSIS_CONFIRM_READINGS, 300);
    CHECK(newest_is("soil_dry", "Green Thumb: the soil is dry (reading 300, dry below 400)"));
    CHECK_EQ(gt_web_status_event(&status, 0)->sensor_id, GT_SENSOR_SOIL);
    CHECK_EQ(gt_web_status_event(&status, 0)->event_us,
             WEB_T0 + (GT_ANALYSIS_CONFIRM_READINGS - 1u) * WEB_MIN_US);

    /* The next readings carry straight on, a minute apart (no offline spell). */
    web_feed_soil_run(&status, WEB_T0 + GT_ANALYSIS_CONFIRM_READINGS * WEB_MIN_US,
                      GT_ANALYSIS_CONFIRM_READINGS, 800);
    CHECK(newest_is("soil_dry_cleared", "Green Thumb: soil moisture is back"));
    CHECK_EQ(status.event_count, 2);
}

/* ---- WSE-02: overwatering and its clearing reach the history ---- */
static void test_wse02_overwatered_and_cleared(void)
{
    gt_analysis_cfg cfg;
    gt_analysis_cfg_default(&cfg);
    cfg.overwatered_us = 10u * WEB_MIN_US;
    CHECK_EQ(gt_web_status_init(&status, &cfg), GT_OK);
    web_feed_soil_run(&status, WEB_T0, 11, 1500);
    CHECK(newest_is("soil_wet", "Green Thumb: the soil has stayed too wet"));
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0 + 11u * WEB_MIN_US, 800);
    CHECK(newest_is("soil_wet_cleared", "Green Thumb: the soil is no longer too wet"));
}

/* ---- WSE-03: a low-light day reaches the history with its date ---- */
static void test_wse03_low_light(void)
{
    web_status_default(&status);
    web_feed_light_run(&status, WEB_T0, 86400u, WEB_RAW_FOR_LUX(10));
    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0 + WEB_DAY_US, WEB_RAW_FOR_LUX(10));
    CHECK(newest_is("low_light",
                    "Green Thumb: your plant got too little light on 2024-10-04 (240 lux-hours"));
    CHECK_EQ(gt_web_status_event(&status, 0)->sensor_id, GT_SENSOR_LIGHT);
}

/* ---- WSE-04: a day with too few light readings says so instead ----
 * Not a low-light warning: missing readings are not darkness. */
static void test_wse04_insufficient_light_data(void)
{
    web_status_default(&status);
    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0, WEB_RAW_FOR_LUX(10));
    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0 + WEB_DAY_US, WEB_RAW_FOR_LUX(10));
    int found = 0;
    /* Invariant: none of events 0..index-1 was insufficient_data. */
    for (uint32_t index = 0; index < status.event_count && !found; index++) {
        const gt_web_event *event = gt_web_status_event(&status, index);
        found = strcmp(event->kind, "insufficient_data") == 0
                && web_starts_with(event->text, "Green Thumb: not enough light readings on 2024-10-04");
    }
    CHECK(found);
}

/* ---- WSE-05: an automatic watering detection reaches the history ----
 * Baseline 500; the rise to 900 is over 30% of the 400..1200 span. */
static void test_wse05_watering_detected(void)
{
    web_status_default(&status);
    web_feed_soil_run(&status, WEB_T0, GT_WATERING_BASELINE_READINGS, 500);
    uint64_t rise_us = WEB_T0 + GT_WATERING_BASELINE_READINGS * WEB_MIN_US;
    web_feed_soil_run(&status, rise_us, 1u + GT_WATERING_CONFIRM_READINGS, 900);
    CHECK(newest_is("watered", "Green Thumb: watering detected (moisture 500 -> 900)"));
    CHECK_EQ(gt_web_status_event(&status, 0)->event_us, rise_us);

    gt_web_snapshot snapshot;
    gt_web_status_snapshot(&status, rise_us + WEB_HOUR_US, &snapshot);
    CHECK_EQ(snapshot.has_watered, 1);
    CHECK_EQ(snapshot.last_watered_us, rise_us);
}

/* ---- WSE-06: a sensor going offline and coming back reach the history ---- */
static void test_wse06_sensor_offline_and_online(void)
{
    web_status_default(&status);
    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0, 1200);
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0 + 10u * WEB_SEC_US, 800);
    CHECK(newest_is("sensor_offline", "Green Thumb: the light sensor has sent no data"));
    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0 + 20u * WEB_SEC_US, 1200);
    CHECK(newest_is("sensor_online", "Green Thumb: the light sensor is sending data again."));
}

/* ---- WSE-07: the history keeps the newest 64 events ----
 * Each dry / cleared cycle adds two events; 35 cycles add 70. */
static void test_wse07_history_ring_wraps(void)
{
    web_status_default(&status);
    uint64_t time_us = WEB_T0;
    /* Invariant: `cycle` dry/cleared pairs have been fed, one reading a minute. */
    for (uint32_t cycle = 0; cycle < 35; cycle++) {
        web_feed_soil_run(&status, time_us, GT_ANALYSIS_CONFIRM_READINGS, 300);
        time_us += GT_ANALYSIS_CONFIRM_READINGS * WEB_MIN_US;
        web_feed_soil_run(&status, time_us, GT_ANALYSIS_CONFIRM_READINGS, 800);
        time_us += GT_ANALYSIS_CONFIRM_READINGS * WEB_MIN_US;
    }
    CHECK_EQ(status.events_total, 70);
    CHECK_EQ(status.event_count, GT_WEB_EVENTS_MAX);
    CHECK(newest_is("soil_dry_cleared", "Green Thumb"));
    const gt_web_event *oldest = gt_web_status_event(&status, GT_WEB_EVENTS_MAX - 1u);
    CHECK(oldest != NULL && strcmp(oldest->kind, "soil_dry") == 0);   /* event 7 of 70 */
    CHECK(gt_web_status_event(&status, GT_WEB_EVENTS_MAX) == NULL);
    /* Newest first: each event is no older than the one after it. */
    int ordered = 1;
    /* Invariant: events 0..index are in newest-first order. */
    for (uint32_t index = 0; index + 1u < GT_WEB_EVENTS_MAX; index++) {
        ordered = ordered && gt_web_status_event(&status, index)->event_us
                                 >= gt_web_status_event(&status, index + 1u)->event_us;
    }
    CHECK(ordered);
}

static const test_case_t tests[] = {
    {"WSE-01", "soil dry and cleared reach the history", test_wse01_dry_and_cleared},
    {"WSE-02", "overwatered and cleared reach history", test_wse02_overwatered_and_cleared},
    {"WSE-03", "a low-light day reaches the history", test_wse03_low_light},
    {"WSE-04", "too few light readings say so instead", test_wse04_insufficient_light_data},
    {"WSE-05", "a detected watering reaches the history", test_wse05_watering_detected},
    {"WSE-06", "sensor offline and online reach history", test_wse06_sensor_offline_and_online},
    {"WSE-07", "the history keeps the newest 64 events", test_wse07_history_ring_wraps},
};

int main(void)
{
    return RUN_TESTS(tests);
}
