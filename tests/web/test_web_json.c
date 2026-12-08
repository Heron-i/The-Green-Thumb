/* Unit tests for the dashboard's JSON (src/web/web_json.c):
 * gt_web_json_status, gt_web_json_history and gt_web_json_string.
 *
 * Purpose: pin the exact text the page reads (web/app.js depends on these
 * field names), prove strings are escaped so a message can never break
 * the JSON, and prove a buffer that is too small gives GT_ERR_FULL with
 * nothing written past its end and no half document left in it.
 * Implements WJS-01 through WJS-06.
 *
 * What these tests cannot prove: that a browser parses it. The local run
 * in the plan's verification (curl, then the page) covers that. */
#include <string.h>

#include "check.h"
#include "web_fixture.h"
#include "web_json.h"
#include "web_status.h"

static gt_web_status status;   /* static: the struct is about 12 KiB */
static gt_web_snapshot snapshot;
static char json[GT_WEB_JSON_HISTORY_MAX];

/* A small fixed snapshot: soil dry, light online, one finished day. */
static void fixed_snapshot(void)
{
    memset(&snapshot, 0, sizeof snapshot);
    snapshot.now_us = 1700000000000000ull;
    snapshot.plant = GT_WEB_PLANT_NEEDS_WATER;
    snapshot.soil = (gt_web_sensor_view){ .state = GT_WEB_SENSOR_ONLINE, .has_data = 1,
                                          .raw = 300, .last_us = 1699999970000000ull,
                                          .age_us = 30000000ull };
    snapshot.light = (gt_web_sensor_view){ .state = GT_WEB_SENSOR_ONLINE, .has_data = 1,
                                           .raw = 1200, .last_us = 1699999999000000ull,
                                           .age_us = 1000000ull, .lux = 1000.0 };
    snapshot.today_lux_hours = 12.3;
    snapshot.today_covered_pct = 98;
    snapshot.days[0] = (gt_web_day){ .day_index = 19675, .lux_hours = 6500.0,
                                     .covered_pct = 100 };
    snapshot.day_count = 1;
    snapshot.active[0] = (gt_web_event){ .kind = "soil_dry", .sensor_id = GT_SENSOR_SOIL,
                                         .event_us = 1699999970000000ull,
                                         .text = "Water me" };
    snapshot.active_count = 1;
    snapshot.soil_dry_raw = 400;
    snapshot.soil_wet_raw = 1200;
    snapshot.low_light_lux_hours = 6000.0;
}

/* ---- WJS-01: a fixed snapshot gives exactly the documented JSON ---- */
static void test_wjs01_status_exact_text(void)
{
    fixed_snapshot();
    size_t length = 0;
    CHECK_EQ(gt_web_json_status(&snapshot, json, sizeof json, &length), GT_OK);
    const char *expected =
        "{\"api\":1,\"now_ms\":1700000000000,\"plant\":\"needs_water\","
        "\"soil\":{\"state\":\"online\",\"raw\":300,\"last_ms\":1699999970000,\"age_s\":30,"
        "\"dry_raw\":400,\"wet_raw\":1200},"
        "\"light\":{\"state\":\"online\",\"raw\":1200,\"lux\":1000.0,"
        "\"last_ms\":1699999999000,\"age_s\":1},"
        "\"sunlight\":{\"today_lux_hours\":12.3,\"today_covered_pct\":98,"
        "\"target_lux_hours\":6000,"
        "\"days\":[{\"date_ms\":1699920000000,\"lux_hours\":6500.0,\"covered_pct\":100}]},"
        "\"active\":[{\"kind\":\"soil_dry\",\"sensor\":\"soil\",\"time_ms\":1699999970000,"
        "\"text\":\"Water me\"}],"
        "\"watered_ms\":0}";
    CHECK(strcmp(json, expected) == 0);
    CHECK_EQ(length, strlen(expected));
    if (strcmp(json, expected) != 0) {
        fprintf(stderr, "    got:      %s\n    expected: %s\n", json, expected);
    }
}

/* ---- WJS-02: a sensor with no data sends nulls, not zeros ----
 * A 0 would show on the page as a real reading of 0. */
static void test_wjs02_no_data_is_null(void)
{
    memset(&snapshot, 0, sizeof snapshot);
    size_t length = 0;
    CHECK_EQ(gt_web_json_status(&snapshot, json, sizeof json, &length), GT_OK);
    CHECK(strstr(json, "\"soil\":{\"state\":\"no_data\",\"raw\":null,\"last_ms\":null,"
                       "\"age_s\":null,") != NULL);
    CHECK(strstr(json, "\"light\":{\"state\":\"no_data\",\"raw\":null,\"lux\":null,"
                       "\"last_ms\":null,\"age_s\":null}") != NULL);
    CHECK(strstr(json, "\"plant\":\"unknown\"") != NULL);
    CHECK(strstr(json, "\"days\":[]") != NULL);
    CHECK(strstr(json, "\"active\":[]") != NULL);
}

/* ---- WJS-03: strings are escaped ---- */
static void test_wjs03_string_escaping(void)
{
    size_t length = 0;
    CHECK_EQ(gt_web_json_string("say \"hi\" \\ now\n\x01", json, sizeof json, &length), GT_OK);
    const char *expected = "\"say \\\"hi\\\" \\\\ now\\u000a\\u0001\"";
    CHECK(strcmp(json, expected) == 0);
    CHECK_EQ(length, strlen(expected));
}

/* ---- WJS-04: the history lists events newest first ---- */
static void test_wjs04_history_newest_first(void)
{
    web_status_default(&status);
    web_feed_soil_run(&status, WEB_T0, GT_ANALYSIS_CONFIRM_READINGS, 300);
    web_feed_soil_run(&status, WEB_T0 + GT_ANALYSIS_CONFIRM_READINGS * WEB_MIN_US,
                      GT_ANALYSIS_CONFIRM_READINGS, 800);
    size_t length = 0;
    CHECK_EQ(gt_web_json_history(&status, json, sizeof json, &length), GT_OK);
    CHECK(web_starts_with(json, "{\"api\":1,\"total\":2,\"events\":[{\"kind\":\"soil_dry_cleared\""));
    const char *cleared = strstr(json, "soil_dry_cleared");
    const char *dry = strstr(json, "\"soil_dry\"");
    CHECK(cleared != NULL && dry != NULL && cleared < dry);
    CHECK_EQ(json[length - 1u], '}');
}

/* ---- WJS-05: a full history fits GT_WEB_JSON_HISTORY_MAX ---- */
static void test_wjs05_full_history_fits(void)
{
    web_status_default(&status);
    uint64_t time_us = WEB_T0;
    /* Invariant: `cycle` dry/cleared pairs have been fed, one reading a minute. */
    for (uint32_t cycle = 0; cycle < 40; cycle++) {
        web_feed_soil_run(&status, time_us, GT_ANALYSIS_CONFIRM_READINGS, 300);
        time_us += GT_ANALYSIS_CONFIRM_READINGS * WEB_MIN_US;
        web_feed_soil_run(&status, time_us, GT_ANALYSIS_CONFIRM_READINGS, 800);
        time_us += GT_ANALYSIS_CONFIRM_READINGS * WEB_MIN_US;
    }
    size_t length = 0;
    CHECK_EQ(status.event_count, GT_WEB_EVENTS_MAX);
    CHECK_EQ(gt_web_json_history(&status, json, sizeof json, &length), GT_OK);
    CHECK(length < GT_WEB_JSON_HISTORY_MAX);
}

/* ---- WJS-06: too small a buffer is GT_ERR_FULL, nothing written past it ----
 * The byte after the buffer the function was given must stay untouched. */
static void test_wjs06_too_small_is_full(void)
{
    fixed_snapshot();
    size_t length = 99;
    memset(json, 'X', sizeof json);
    CHECK_EQ(gt_web_json_status(&snapshot, json, 64, &length), GT_ERR_FULL);
    CHECK_EQ(json[0], '\0');
    CHECK_EQ(json[64], 'X');
    CHECK_EQ(gt_web_json_string("abc", json, 4, &length), GT_ERR_FULL);   /* needs 6 */
    CHECK_EQ(gt_web_json_status(NULL, json, sizeof json, &length), GT_ERR_INVAL);
    CHECK_EQ(gt_web_json_status(&snapshot, json, 0, &length), GT_ERR_INVAL);
    CHECK_EQ(gt_web_json_history(&status, NULL, sizeof json, &length), GT_ERR_INVAL);
}

static const test_case_t tests[] = {
    {"WJS-01", "a fixed snapshot gives the exact JSON", test_wjs01_status_exact_text},
    {"WJS-02", "a sensor with no data sends nulls", test_wjs02_no_data_is_null},
    {"WJS-03", "strings are escaped", test_wjs03_string_escaping},
    {"WJS-04", "the history lists events newest first", test_wjs04_history_newest_first},
    {"WJS-05", "a full history fits its buffer", test_wjs05_full_history_fits},
    {"WJS-06", "too small a buffer is GT_ERR_FULL", test_wjs06_too_small_is_full},
};

int main(void)
{
    return RUN_TESTS(tests);
}
