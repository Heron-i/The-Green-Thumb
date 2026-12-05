/* Unit tests for the log verifier's spacing check (src/verify/verify_cadence.c):
 * gt_verify_cadence_init and gt_verify_cadence_add.
 *
 * Purpose: prove the stored log can show "light every 1 s, soil every 60 s"
 * end to end, not just by counting records. One tracker per sensor takes
 * the log's records in order and measures the spacing between each DATA
 * record of its sensor and the one before (timestamp_us difference; the
 * hub stamps each with the time it was read, PF-23). A spacing outside
 * period ± tolerance (inclusive) counts in off_period, and first_off_seq
 * names the record that ended the first one. A GAP for this sensor or for
 * GT_SENSOR_ALL means readings are knowingly missing, so the spacing
 * across it isn't measured (skipped_pairs). The other sensor's records are
 * ignored. A sensor restart has no record of its own, so it shows as one
 * off-period spacing: the evidence the restart check (check 4) reads.
 * Run under make test / asan / memcheck. Implements VCD-01 through VCD-07.
 *
 * What these tests cannot prove: the real log's spacing. That is
 * `log_verify --cadence` on the Pi after a run. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "log_record.h"
#include "verify_cadence.h"

#define US_PER_MS     1000u
#define LIGHT_MS      1000u    /* light period */
#define SOIL_MS       60000u   /* soil period */
#define TOLERANCE_MS  10u      /* DESIGN.md: ±10 ms */
#define START_US      1764800000000000ull   /* any wall time, us since epoch */

/* One DATA record from `sensor_id` with `seq`, stamped at_us. */
static gt_record data_at(uint8_t sensor_id, uint32_t seq, uint64_t at_us)
{
    const gt_record record = { .type = GT_REC_DATA, .sensor_id = sensor_id, .seq = seq,
                               .timestamp_us = at_us, .value = 100 };
    return record;
}

/* One GAP record for `sensor_id` with `seq`, covering `readings`. */
static gt_record gap_at(uint8_t sensor_id, uint32_t seq, uint32_t readings, uint64_t at_us)
{
    const gt_record record = { .type = GT_REC_GAP, .sensor_id = sensor_id, .seq = seq,
                               .timestamp_us = at_us, .value = readings };
    return record;
}

/* Feed one record to the tracker (records live only for the call). */
static void feed(gt_verify_cadence *tracker, gt_record record)
{
    gt_verify_cadence_add(tracker, &record);
}

/* ---- VCD-01: a steady 1 s light stream has no off spacing ----
 * 5 light records at 0, 1000.4, 2001, 2999 and 4000 ms: 4 spacings of
 * 998..1001 ms, all within ±10 ms. */
static void test_vcd01_steady_light_stream(void)
{
    gt_verify_cadence tracker;
    gt_verify_cadence_init(&tracker, GT_SENSOR_LIGHT, LIGHT_MS, TOLERANCE_MS);
    const uint64_t offsets_us[5] = { 0, 1000400, 2001000, 2999000, 4000000 };
    /* Invariant: records 0..record_index-1 have been fed, in order. */
    for (uint32_t record_index = 0; record_index < 5; record_index++) {
        feed(&tracker, data_at(GT_SENSOR_LIGHT, record_index, START_US + offsets_us[record_index]));
    }

    CHECK_EQ(tracker.data_records, 5);
    CHECK_EQ(tracker.intervals, 4);
    CHECK_EQ(tracker.off_period, 0);
    CHECK_EQ(tracker.skipped_pairs, 0);
    CHECK_EQ(tracker.min_us, 998000);    /* 2999 - 2001 ms */
    CHECK_EQ(tracker.max_us, 1001000);   /* 4000 - 2999 ms */
}

/* ---- VCD-02: a steady 60 s soil stream has no off spacing ----
 * Spacings of 60009 and 59991 ms (9 ms early and late) are still inside
 * ±10 ms. */
static void test_vcd02_steady_soil_stream(void)
{
    gt_verify_cadence tracker;
    gt_verify_cadence_init(&tracker, GT_SENSOR_SOIL, SOIL_MS, TOLERANCE_MS);
    feed(&tracker, data_at(GT_SENSOR_SOIL, 1, START_US));
    feed(&tracker, data_at(GT_SENSOR_SOIL, 2, START_US + 60009ull * US_PER_MS));
    feed(&tracker, data_at(GT_SENSOR_SOIL, 3, START_US + 120000ull * US_PER_MS));

    CHECK_EQ(tracker.intervals, 2);
    CHECK_EQ(tracker.off_period, 0);
    CHECK_EQ(tracker.min_us, 59991000);
    CHECK_EQ(tracker.max_us, 60009000);
}

/* ---- VCD-03: late, early and backwards spacings are off ----
 * Light spacings of exactly 1010 ms (the edge: still in), 1011 ms (late),
 * 989 ms (early) and -5 ms (a timestamp went backwards). The last three
 * count in off_period; first_off_seq is 3, the record ending the 1011 ms
 * spacing; min_us is the negative spacing. */
static void test_vcd03_late_early_backwards_off(void)
{
    gt_verify_cadence tracker;
    gt_verify_cadence_init(&tracker, GT_SENSOR_LIGHT, LIGHT_MS, TOLERANCE_MS);
    uint64_t at_us = START_US;
    feed(&tracker, data_at(GT_SENSOR_LIGHT, 1, at_us));
    at_us += 1010ull * US_PER_MS;
    feed(&tracker, data_at(GT_SENSOR_LIGHT, 2, at_us));
    at_us += 1011ull * US_PER_MS;
    feed(&tracker, data_at(GT_SENSOR_LIGHT, 3, at_us));
    at_us += 989ull * US_PER_MS;
    feed(&tracker, data_at(GT_SENSOR_LIGHT, 4, at_us));
    at_us -= 5ull * US_PER_MS;
    feed(&tracker, data_at(GT_SENSOR_LIGHT, 5, at_us));

    CHECK_EQ(tracker.intervals, 4);
    CHECK_EQ(tracker.off_period, 3);
    CHECK_EQ(tracker.has_off, 1);
    CHECK_EQ(tracker.first_off_seq, 3);
    CHECK_EQ(tracker.min_us, -5000);
    CHECK_EQ(tracker.max_us, 1011000);
}

/* ---- VCD-04: a GAP for this sensor or ALL breaks the chain ----
 * light 1 at 0 s, light GAP (3 readings), light 5 at 4 s: not measured.
 * light 6 at 5 s: measured (1000 ms). ALL GAP (a storage loss), light 7
 * at 9 s: not measured. 2 skipped pairs, 1 spacing, nothing off. */
static void test_vcd04_gap_breaks_chain(void)
{
    gt_verify_cadence tracker;
    gt_verify_cadence_init(&tracker, GT_SENSOR_LIGHT, LIGHT_MS, TOLERANCE_MS);
    feed(&tracker, data_at(GT_SENSOR_LIGHT, 1, START_US));
    feed(&tracker, gap_at(GT_SENSOR_LIGHT, 2, 3, START_US + 1000ull * US_PER_MS));
    feed(&tracker, data_at(GT_SENSOR_LIGHT, 5, START_US + 4000ull * US_PER_MS));
    feed(&tracker, data_at(GT_SENSOR_LIGHT, 6, START_US + 5000ull * US_PER_MS));
    feed(&tracker, gap_at(GT_SENSOR_ALL, 7, 3, START_US + 6000ull * US_PER_MS));
    feed(&tracker, data_at(GT_SENSOR_LIGHT, 10, START_US + 9000ull * US_PER_MS));

    CHECK_EQ(tracker.data_records, 4);
    CHECK_EQ(tracker.intervals, 1);
    CHECK_EQ(tracker.skipped_pairs, 2);
    CHECK_EQ(tracker.off_period, 0);
    CHECK_EQ(tracker.has_off, 0);
}

/* ---- VCD-05: the other sensor's records are ignored ----
 * Light and soil interleaved, as storage writes them, plus a soil GAP.
 * The light tracker sees 3 light spacings of 1000 ms; the soil tracker
 * sees 1 soil spacing of 60000 ms. Neither is broken by the other's GAP
 * or counts the other's DATA. */
static void test_vcd05_other_sensor_ignored(void)
{
    gt_verify_cadence light;
    gt_verify_cadence soil;
    gt_verify_cadence_init(&light, GT_SENSOR_LIGHT, LIGHT_MS, TOLERANCE_MS);
    gt_verify_cadence_init(&soil, GT_SENSOR_SOIL, SOIL_MS, TOLERANCE_MS);
    const uint64_t minute_us = 60000ull * US_PER_MS;
    const gt_record log[] = {
        data_at(GT_SENSOR_SOIL, 1, START_US),
        data_at(GT_SENSOR_LIGHT, 2, START_US + 100),
        data_at(GT_SENSOR_LIGHT, 3, START_US + 100 + 1000ull * US_PER_MS),
        gap_at(GT_SENSOR_SOIL, 4, 1, START_US + 1500ull * US_PER_MS),
        data_at(GT_SENSOR_LIGHT, 5, START_US + 100 + 2000ull * US_PER_MS),
        data_at(GT_SENSOR_LIGHT, 6, START_US + 100 + 3000ull * US_PER_MS),
        data_at(GT_SENSOR_SOIL, 7, START_US + 2 * minute_us),
        data_at(GT_SENSOR_SOIL, 8, START_US + 3 * minute_us),
    };
    const size_t record_count = sizeof log / sizeof log[0];
    /* Invariant: both trackers have seen log[0..record_index-1]. */
    for (size_t record_index = 0; record_index < record_count; record_index++) {
        gt_verify_cadence_add(&light, &log[record_index]);
        gt_verify_cadence_add(&soil, &log[record_index]);
    }

    CHECK_EQ(light.data_records, 4);
    CHECK_EQ(light.intervals, 3);
    CHECK_EQ(light.skipped_pairs, 0);
    CHECK_EQ(light.off_period, 0);
    CHECK_EQ(soil.data_records, 3);
    CHECK_EQ(soil.intervals, 1);         /* 7 -> 8; 1 -> 7 crosses the soil GAP */
    CHECK_EQ(soil.skipped_pairs, 1);
    CHECK_EQ(soil.off_period, 0);
    CHECK_EQ(soil.min_us, 60000000);
}

/* ---- VCD-06: a restart shows as one off spacing, then steady ----
 * Light at 0, 1, 2 s; the process is killed and restarted, with no GAP
 * (the hub's sensor_restart writes none), so the next record is at
 * 4.3 s; then 5.3 and 6.3 s. One off spacing (2300 ms), first_off_seq 4,
 * and the spacings after it are back to 1000 ms. */
static void test_vcd06_restart_one_off_spacing(void)
{
    gt_verify_cadence tracker;
    gt_verify_cadence_init(&tracker, GT_SENSOR_LIGHT, LIGHT_MS, TOLERANCE_MS);
    const uint64_t offsets_ms[6] = { 0, 1000, 2000, 4300, 5300, 6300 };
    /* Invariant: records 0..record_index-1 have been fed, in order. */
    for (uint32_t record_index = 0; record_index < 6; record_index++) {
        feed(&tracker, data_at(GT_SENSOR_LIGHT, record_index + 1,
                               START_US + offsets_ms[record_index] * US_PER_MS));
    }

    CHECK_EQ(tracker.intervals, 5);
    CHECK_EQ(tracker.off_period, 1);
    CHECK_EQ(tracker.has_off, 1);
    CHECK_EQ(tracker.first_off_seq, 4);
    CHECK_EQ(tracker.max_us, 2300000);
    CHECK_EQ(tracker.min_us, 1000000);
}

/* ---- VCD-07: empty and NULL are safe ----
 * A fresh tracker has no records, no spacings and nothing off. One record
 * makes no spacing. A NULL record or NULL tracker is a no-op, and a NULL
 * init doesn't crash. */
static void test_vcd07_empty_and_null_safe(void)
{
    gt_verify_cadence tracker;
    memset(&tracker, 0x5A, sizeof tracker);
    gt_verify_cadence_init(&tracker, GT_SENSOR_LIGHT, LIGHT_MS, TOLERANCE_MS);
    CHECK_EQ(tracker.data_records, 0);
    CHECK_EQ(tracker.intervals, 0);
    CHECK_EQ(tracker.off_period, 0);
    CHECK_EQ(tracker.skipped_pairs, 0);
    CHECK_EQ(tracker.has_off, 0);

    feed(&tracker, data_at(GT_SENSOR_LIGHT, 1, START_US));
    CHECK_EQ(tracker.data_records, 1);
    CHECK_EQ(tracker.intervals, 0);

    gt_verify_cadence_add(&tracker, NULL);
    CHECK_EQ(tracker.data_records, 1);
    const gt_record record = data_at(GT_SENSOR_LIGHT, 2, START_US + 1000ull * US_PER_MS);
    gt_verify_cadence_add(NULL, &record);
    gt_verify_cadence_init(NULL, GT_SENSOR_LIGHT, LIGHT_MS, TOLERANCE_MS);
}

static const test_case_t tests[] = {
    {"VCD-01", "a steady 1 s light stream has no off spacing",
     test_vcd01_steady_light_stream},
    {"VCD-02", "a steady 60 s soil stream, none off",
     test_vcd02_steady_soil_stream},
    {"VCD-03", "late, early and backwards spacings are off",
     test_vcd03_late_early_backwards_off},
    {"VCD-04", "a GAP for this sensor or ALL breaks chain",
     test_vcd04_gap_breaks_chain},
    {"VCD-05", "the other sensor's records are ignored",
     test_vcd05_other_sensor_ignored},
    {"VCD-06", "a restart shows as one off spacing",
     test_vcd06_restart_one_off_spacing},
    {"VCD-07", "empty and NULL are safe",
     test_vcd07_empty_and_null_safe},
};

int main(void)
{
    return RUN_TESTS(tests);
}
