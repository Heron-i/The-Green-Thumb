/* Unit tests for the soil summary's hourly statistics
 * (src/analysis/soil_summary.c): gt_soil_summary_feed with soil DATA
 * records, and the gt_soil_hour each UTC hour reports.
 *
 * Purpose: prove the HOUR numbers plant_analyze prints for DESIGN.md's
 * *Sensor accuracy* Drift row match hand-computed results on synthetic
 * data. Each UTC hour with soil readings is reported once, when the first
 * reading of a later hour arrives (or at finish), with its start time,
 * mean raw count, number of readings, and its lowest and highest reading.
 * Only soil DATA counts: light records and GAPs never change an hour.
 * Steps between readings here stay under the 80-count rise threshold
 * unless a case says otherwise, so no watering rises get in the way.
 * Means are exact in floating point (sums of whole numbers over small
 * counts), so they are compared exactly. Run under make test / asan /
 * memcheck. Implements SMH-01 through SMH-08. */
#include <stdint.h>

#include "check.h"
#include "ipc.h"
#include "soil_summary.h"
#include "soil_summary_harness.h"

#define T0_US     SOIL_HARNESS_T0_US
#define HOUR_US   SOIL_HARNESS_HOUR_US
#define PERIOD_US SOIL_HARNESS_PERIOD_US
#define READINGS_PER_HOUR 60u

/* ---- SMH-01: a full constant hour: mean, count, min, max ----
 * 60 readings of 500 from 00:00 to 00:59. Nothing is reported until
 * finish; then one hour starting at T0, mean 500, count 60, min = max = 500. */
static void test_smh01_constant_hour(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    feed_soil_readings(&summary, T0_US, READINGS_PER_HOUR, 500u);
    CHECK_EQ(rec.hour_total, 0u);

    gt_soil_summary_finish(&summary);
    CHECK_EQ(rec.hour_total, 1u);
    CHECK_EQ(rec.hours[0].hour_start_us, T0_US);
    CHECK(rec.hours[0].mean_raw == 500.0);
    CHECK_EQ(rec.hours[0].count, READINGS_PER_HOUR);
    CHECK_EQ(rec.hours[0].min_raw, 500u);
    CHECK_EQ(rec.hours[0].max_raw, 500u);
}

/* ---- SMH-02: mixed readings: exact mean, lowest, highest ----
 * 500, 510, 530, 560 in one hour: (500 + 510 + 530 + 560) / 4 = 525,
 * min 500, max 560. */
static void test_smh02_mixed_hour_mean_min_max(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t values[] = { 500u, 510u, 530u, 560u };
    feed_soil_values(&summary, T0_US, values, SOIL_COUNT_OF(values));
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 1u);
    CHECK(rec.hours[0].mean_raw == 525.0);
    CHECK_EQ(rec.hours[0].count, 4u);
    CHECK_EQ(rec.hours[0].min_raw, 500u);
    CHECK_EQ(rec.hours[0].max_raw, 560u);
}

/* ---- SMH-03: hour boundary: 00:59 and 01:00 split ----
 * 60 readings of 500 (the last at 00:59), then 700 at 01:00. Hour 0 is
 * reported as soon as the 01:00 reading arrives, before finish, with all
 * 60 readings; hour 1 (just the 700) comes at finish. */
static void test_smh03_hour_boundary(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    uint64_t next_us = feed_soil_readings(&summary, T0_US, READINGS_PER_HOUR, 500u);
    CHECK_EQ(next_us, T0_US + HOUR_US);
    feed_soil_readings(&summary, next_us, 1u, 700u);
    CHECK_EQ(rec.hour_total, 1u);
    CHECK_EQ(rec.hours[0].hour_start_us, T0_US);
    CHECK_EQ(rec.hours[0].count, READINGS_PER_HOUR);

    gt_soil_summary_finish(&summary);
    CHECK_EQ(rec.hour_total, 2u);
    CHECK_EQ(rec.hours[1].hour_start_us, T0_US + HOUR_US);
    CHECK(rec.hours[1].mean_raw == 700.0);
    CHECK_EQ(rec.hours[1].count, 1u);
}

/* ---- SMH-04: light records don't touch the hour ----
 * Soil 500, a light DATA of 9999, a light GAP of 5, then soil 520 and
 * 540. The hour holds only the 3 soil readings: mean 520, min 500, max
 * 540 (the light value 9999 would show up as the max if it counted). */
static void test_smh04_light_records_ignored(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    feed_soil_record(&summary, soil_reading_rec(T0_US, 500u));
    feed_soil_record(&summary, (gt_record){ .type = GT_REC_DATA, .sensor_id = GT_SENSOR_LIGHT,
                                            .timestamp_us = T0_US + 1000000u, .value = 9999u });
    feed_soil_record(&summary, soil_gap_rec(GT_SENSOR_LIGHT, T0_US + 2000000u, 5u));
    feed_soil_record(&summary, soil_reading_rec(T0_US + PERIOD_US, 520u));
    feed_soil_record(&summary, soil_reading_rec(T0_US + 2u * PERIOD_US, 540u));
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 1u);
    CHECK_EQ(rec.hours[0].count, 3u);
    CHECK(rec.hours[0].mean_raw == 520.0);
    CHECK_EQ(rec.hours[0].min_raw, 500u);
    CHECK_EQ(rec.hours[0].max_raw, 540u);
}

/* ---- SMH-05: a soil GAP mid-hour doesn't split the hour ----
 * 500, 520, a soil GAP of 1, 540, 560 (all in hour 0). One hour, 4
 * readings, mean 530: missing readings are left out, not counted as 0. */
static void test_smh05_soil_gap_keeps_hour(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t before_gap[] = { 500u, 520u };
    const uint32_t after_gap[] = { 540u, 560u };
    uint64_t next_us = feed_soil_values(&summary, T0_US, before_gap, SOIL_COUNT_OF(before_gap));
    feed_soil_record(&summary, soil_gap_rec(GT_SENSOR_SOIL, next_us, 1u));
    feed_soil_values(&summary, next_us + PERIOD_US, after_gap, SOIL_COUNT_OF(after_gap));
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 1u);
    CHECK_EQ(rec.hours[0].count, 4u);
    CHECK(rec.hours[0].mean_raw == 530.0);
    CHECK_EQ(rec.hours[0].min_raw, 500u);
    CHECK_EQ(rec.hours[0].max_raw, 560u);
}

/* ---- SMH-06: a log starting mid-hour: hour start is the hour ----
 * 3 readings from 10:30. The hour is reported as starting at 10:00, the
 * UTC hour the readings fall in, not at the first reading. */
static void test_smh06_mid_hour_start(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    feed_soil_readings(&summary, T0_US + 10u * HOUR_US + 30u * PERIOD_US, 3u, 500u);
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 1u);
    CHECK_EQ(rec.hours[0].hour_start_us, T0_US + 10u * HOUR_US);
    CHECK_EQ(rec.hours[0].count, 3u);
    CHECK_EQ(rec.hours[0].min_raw, 500u);
    CHECK_EQ(rec.hours[0].max_raw, 500u);
}

/* ---- SMH-07: min and max restart every hour ----
 * Hour 0: 30 x 450 then 30 x 470 (min 450, max 470, mean 460). Hour 1:
 * 60 x 500. Hour 1's min is 500, not hour 0's 450. */
static void test_smh07_min_max_per_hour(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    uint64_t next_us = feed_soil_readings(&summary, T0_US, 30u, 450u);
    next_us = feed_soil_readings(&summary, next_us, 30u, 470u);
    feed_soil_readings(&summary, next_us, READINGS_PER_HOUR, 500u);
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 2u);
    CHECK(rec.hours[0].mean_raw == 460.0);
    CHECK_EQ(rec.hours[0].min_raw, 450u);
    CHECK_EQ(rec.hours[0].max_raw, 470u);
    CHECK(rec.hours[1].mean_raw == 500.0);
    CHECK_EQ(rec.hours[1].min_raw, 500u);
    CHECK_EQ(rec.hours[1].max_raw, 500u);
}

/* ---- SMH-08: extreme readings 0 and 65535 ----
 * The seesaw's raw count is 16-bit. One hour with 0 and 65535: min 0,
 * max 65535, mean 32767.5. (The jump is also a watering rise; this case
 * only checks the hour.) */
static void test_smh08_extreme_readings(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t values[] = { 0u, 65535u };
    feed_soil_values(&summary, T0_US, values, SOIL_COUNT_OF(values));
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 1u);
    CHECK_EQ(rec.hours[0].count, 2u);
    CHECK(rec.hours[0].mean_raw == 32767.5);
    CHECK_EQ(rec.hours[0].min_raw, 0u);
    CHECK_EQ(rec.hours[0].max_raw, 65535u);
}

static const test_case_t tests[] = {
    { "SMH-01", "constant hour: mean, count, min, max",     test_smh01_constant_hour },
    { "SMH-02", "mixed hour: exact mean, min, max",         test_smh02_mixed_hour_mean_min_max },
    { "SMH-03", "00:59 and 01:00 go to different hours",    test_smh03_hour_boundary },
    { "SMH-04", "light records don't touch the hour",       test_smh04_light_records_ignored },
    { "SMH-05", "soil GAP mid-hour doesn't split it",       test_smh05_soil_gap_keeps_hour },
    { "SMH-06", "mid-hour start: hour starts on the hour",  test_smh06_mid_hour_start },
    { "SMH-07", "min and max restart every hour",           test_smh07_min_max_per_hour },
    { "SMH-08", "extreme readings 0 and 65535",             test_smh08_extreme_readings },
};

int main(void)
{
    return RUN_TESTS(tests);
}
