/* Unit tests for the SMS texts (src/notify/notify_msg.c):
 * gt_notify_msg_format and gt_notify_kind_name.
 *
 * Purpose: pin the exact wording the user receives for each condition the
 * task lists (dry soil, too wet, too little light, watering detected,
 * back in range, sensor unavailable and recovered, no data), and prove a
 * text can never overflow its buffer or one 160-character SMS, whatever
 * the numbers. The rules (notify_msg.h): plain ASCII, at most
 * GT_NOTIFY_SMS_MAX characters; GT_ERR_FULL (out = "") when it doesn't fit
 * out_size; GT_ERR_INVAL for NULL args, an unknown kind, or a sensor kind
 * with no real sensor. Run under make test / asan / memcheck. Implements
 * NMS-01 through NMS-07. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "ipc.h"
#include "notify_msg.h"

/* 2024-10-04 00:00 UTC (day 20000), and the midnight that ends it. */
#define DAY_US       (86400ull * 1000000u)
#define DAY_20000_US (20000ull * DAY_US)

/* Format `msg` into a roomy buffer; 1 if it gave GT_OK and exactly `want`. */
static int formats_as(gt_notify_msg msg, const char *want)
{
    char text[256];
    if (gt_notify_msg_format(&msg, text, sizeof text) != GT_OK) {
        return 0;
    }
    return strcmp(text, want) == 0;
}

/* ---- NMS-01: soil texts ----
 * Dry, back in range after dry, too wet, back in range after wet. */
static void test_nms01_soil_texts(void)
{
    CHECK(formats_as((gt_notify_msg){ .kind = GT_NOTIFY_SOIL_DRY, .value = 380u, .value2 = 400u },
                     "Green Thumb: the soil is dry (reading 380, dry below 400). "
                     "Time to water your plant."));
    CHECK(formats_as((gt_notify_msg){ .kind = GT_NOTIFY_SOIL_DRY_CLEARED, .value = 650u },
                     "Green Thumb: soil moisture is back in the recommended range (reading 650)."));
    CHECK(formats_as((gt_notify_msg){ .kind = GT_NOTIFY_SOIL_WET, .value = 1300u,
                                      .value2 = 1200u, .value3 = 48u },
                     "Green Thumb: the soil has stayed too wet for over 48 h (reading 1300, "
                     "wet above 1200). Hold off watering and check the pot drains."));
    CHECK(formats_as((gt_notify_msg){ .kind = GT_NOTIFY_SOIL_WET_CLEARED, .value = 900u },
                     "Green Thumb: the soil is no longer too wet (reading 900). "
                     "Moisture is back in the recommended range."));
}

/* ---- NMS-02: low light names the day that was judged ----
 * The alert is stamped at the midnight that ends the day, so an event at
 * the end of day 20000 is about 2024-10-04. */
static void test_nms02_low_light_text(void)
{
    gt_notify_msg msg = { .kind = GT_NOTIFY_LOW_LIGHT, .event_us = DAY_20000_US + DAY_US,
                          .value = 2500u, .value2 = 6000u };
    CHECK(formats_as(msg, "Green Thumb: your plant got too little light on 2024-10-04 "
                          "(2500 lux-hours, needs 6000). Try a brighter spot."));
}

/* ---- NMS-03: watering, with and without back in range ---- */
static void test_nms03_watering_text(void)
{
    gt_notify_msg msg = { .kind = GT_NOTIFY_WATERED, .value = 950u, .value2 = 450u };
    CHECK(formats_as(msg, "Green Thumb: watering detected (moisture 450 -> 950)."));
    msg.back_in_range = 1;
    CHECK(formats_as(msg, "Green Thumb: watering detected (moisture 450 -> 950). "
                          "The soil is back in the recommended range."));
}

/* ---- NMS-04: sensor and data texts, test message ---- */
static void test_nms04_sensor_and_data_texts(void)
{
    CHECK(formats_as((gt_notify_msg){ .kind = GT_NOTIFY_SENSOR_OFFLINE,
                                      .sensor_id = GT_SENSOR_SOIL, .value = 10u },
                     "Green Thumb: the soil sensor has sent no data for 10 min. "
                     "Check its cable."));
    CHECK(formats_as((gt_notify_msg){ .kind = GT_NOTIFY_SENSOR_ONLINE,
                                      .sensor_id = GT_SENSOR_LIGHT },
                     "Green Thumb: the light sensor is sending data again."));
    CHECK(formats_as((gt_notify_msg){ .kind = GT_NOTIFY_NO_DATA, .value = 10u },
                     "Green Thumb: no new readings stored for 10 min. The monitor may be "
                     "down; it restarts itself, so check it if this lasts."));
    CHECK(formats_as((gt_notify_msg){ .kind = GT_NOTIFY_DATA_RESUMED },
                     "Green Thumb: readings are being stored again."));
    CHECK(formats_as((gt_notify_msg){ .kind = GT_NOTIFY_TEST },
                     "Green Thumb: test message. Plant alerts by SMS are working."));
}

/* ---- NMS-05: largest numbers still fit one SMS ----
 * Every kind with every number at UINT32_MAX (10 digits) and back in
 * range set: each text is at most GT_NOTIFY_SMS_MAX characters. */
static void test_nms05_largest_numbers_fit(void)
{
    /* Invariant: kinds below kind_index formatted within the limit. */
    for (int kind_index = 0; kind_index < GT_NOTIFY_KIND_COUNT; kind_index++) {
        gt_notify_msg msg = { .kind = (gt_notify_kind)kind_index, .sensor_id = GT_SENSOR_SOIL,
                              .event_us = DAY_20000_US + DAY_US, .value = UINT32_MAX,
                              .value2 = UINT32_MAX, .value3 = UINT32_MAX, .back_in_range = 1 };
        char text[256];
        CHECK_EQ(gt_notify_msg_format(&msg, text, sizeof text), GT_OK);
        CHECK(strlen(text) <= GT_NOTIFY_SMS_MAX);
    }
    CHECK_EQ(GT_NOTIFY_SMS_MAX, 160u);
}

/* ---- NMS-06: a buffer too small, and bad arguments ----
 * A 20-byte buffer: GT_ERR_FULL and an empty string (no half text). NULL
 * msg or out, size 0, an unknown kind, and a sensor kind for sensor 0
 * (all) or 7 are GT_ERR_INVAL. */
static void test_nms06_small_buffer_and_bad_args(void)
{
    gt_notify_msg msg = { .kind = GT_NOTIFY_TEST };
    char small[20];
    memset(small, 'x', sizeof small);
    CHECK_EQ(gt_notify_msg_format(&msg, small, sizeof small), GT_ERR_FULL);
    CHECK_EQ(small[0], '\0');

    char text[256];
    CHECK_EQ(gt_notify_msg_format(NULL, text, sizeof text), GT_ERR_INVAL);
    CHECK_EQ(gt_notify_msg_format(&msg, NULL, sizeof text), GT_ERR_INVAL);
    CHECK_EQ(gt_notify_msg_format(&msg, text, 0), GT_ERR_INVAL);
    msg.kind = GT_NOTIFY_KIND_COUNT;
    CHECK_EQ(gt_notify_msg_format(&msg, text, sizeof text), GT_ERR_INVAL);
    msg.kind = GT_NOTIFY_SENSOR_OFFLINE;
    msg.sensor_id = GT_SENSOR_ALL;
    CHECK_EQ(gt_notify_msg_format(&msg, text, sizeof text), GT_ERR_INVAL);
    msg.sensor_id = 7u;
    CHECK_EQ(gt_notify_msg_format(&msg, text, sizeof text), GT_ERR_INVAL);
}

/* ---- NMS-07: kind names for the log ---- */
static void test_nms07_kind_names(void)
{
    CHECK(strcmp(gt_notify_kind_name(GT_NOTIFY_SOIL_DRY), "soil_dry") == 0);
    CHECK(strcmp(gt_notify_kind_name(GT_NOTIFY_SOIL_DRY_CLEARED), "soil_dry_cleared") == 0);
    CHECK(strcmp(gt_notify_kind_name(GT_NOTIFY_SOIL_WET), "soil_wet") == 0);
    CHECK(strcmp(gt_notify_kind_name(GT_NOTIFY_SOIL_WET_CLEARED), "soil_wet_cleared") == 0);
    CHECK(strcmp(gt_notify_kind_name(GT_NOTIFY_LOW_LIGHT), "low_light") == 0);
    CHECK(strcmp(gt_notify_kind_name(GT_NOTIFY_WATERED), "watered") == 0);
    CHECK(strcmp(gt_notify_kind_name(GT_NOTIFY_SENSOR_OFFLINE), "sensor_offline") == 0);
    CHECK(strcmp(gt_notify_kind_name(GT_NOTIFY_SENSOR_ONLINE), "sensor_online") == 0);
    CHECK(strcmp(gt_notify_kind_name(GT_NOTIFY_NO_DATA), "no_data") == 0);
    CHECK(strcmp(gt_notify_kind_name(GT_NOTIFY_DATA_RESUMED), "data_resumed") == 0);
    CHECK(strcmp(gt_notify_kind_name(GT_NOTIFY_TEST), "test") == 0);
    CHECK(gt_notify_kind_name(GT_NOTIFY_KIND_COUNT) == NULL);
}

static const test_case_t tests[] = {
    { "NMS-01", "soil texts: dry, wet and back in range",   test_nms01_soil_texts },
    { "NMS-02", "low light names the judged day",           test_nms02_low_light_text },
    { "NMS-03", "watering, with and without back in range", test_nms03_watering_text },
    { "NMS-04", "sensor, data and test texts",              test_nms04_sensor_and_data_texts },
    { "NMS-05", "largest numbers still fit one SMS",        test_nms05_largest_numbers_fit },
    { "NMS-06", "buffer too small and bad args",            test_nms06_small_buffer_and_bad_args },
    { "NMS-07", "kind names for the log",                   test_nms07_kind_names },
};

int main(void)
{
    return RUN_TESTS(tests);
}
