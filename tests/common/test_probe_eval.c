/* Unit tests for the probes' evaluation math (src/common/sensor_probe.c):
 * gt_probe_mean, gt_probe_stddev, gt_probe_cv_percent,
 * gt_probe_repeat_passes, gt_probe_error_percent and
 * gt_probe_accuracy_passes.
 *
 * Purpose: light_probe and soil_probe print the DESIGN.md "Sensor accuracy"
 * lines under check 4: repeatability (coefficient of variation, CV < 2%
 * light, < 5% soil) and, with -r, accuracy (% error of the mean, within
 * +/-20% for light). This proves the mean, sample standard deviation, CV
 * and % error match values worked out by hand (and checked with Python's
 * statistics module), and that the PASS/FAIL verdicts use the right
 * boundaries: CV strictly below its limit, error within the tolerance
 * inclusive. Pure arithmetic: no bus, no clock. Run under make test /
 * asan / memcheck.
 * Implements PEV-01 through PEV-08.
 *
 * What these tests cannot prove: that a real sensor meets the targets (the
 * on-Pi probe runs against a lamp and a reference meter do). */
#include <math.h>
#include <stdint.h>

#include "check.h"
#include "sensor_probe.h"

/* Comparisons of computed doubles allow this much rounding error. */
#define TOLERANCE 1e-6

/* 1 if `actual` is within `tolerance` of `expected`. check.h's CHECK_EQ
 * compares integers, so floating-point results go through CHECK(near(...)). */
static int near(double actual, double expected, double tolerance)
{
    return fabs(actual - expected) <= tolerance;
}

/* Start `stats` empty, then fold in `count` good reads from `raw_values`. */
static void fill_stats(gt_probe_stats *stats, const uint32_t *raw_values, int count)
{
    gt_probe_stats_init(stats);
    /* Invariant: raw_values[0..index-1] have been folded into *stats. */
    for (int index = 0; index < count; index++) {
        gt_probe_stats_add_good(stats, raw_values[index]);
    }
}

/* Element count of a fixed-size array (not a pointer). */
#define COUNT_OF(array) ((int)(sizeof(array) / sizeof((array)[0])))

/* Two hand-worked data sets used by several cases.
 * STEADY {100,102,98,101,99}: mean 100; deviations 0,2,-2,1,-1 square to
 *   10; sample variance 10/4 = 2.5; sd sqrt(2.5) = 1.5811388; CV 1.5811388%.
 * TEXTBOOK {2,4,4,4,5,5,7,9}: mean 5; squared deviations sum to 32; sample
 *   variance 32/7; sd 2.1380899; CV 42.7617987%. */
static const uint32_t STEADY[] = { 100, 102, 98, 101, 99 };
static const uint32_t TEXTBOOK[] = { 2, 4, 4, 4, 5, 5, 7, 9 };

/* ---- PEV-01: the mean of the good reads ---- */
static void test_pev01_mean(void)
{
    gt_probe_stats stats;

    fill_stats(&stats, STEADY, COUNT_OF(STEADY));
    CHECK(near(gt_probe_mean(&stats), 100.0, TOLERANCE));

    fill_stats(&stats, TEXTBOOK, COUNT_OF(TEXTBOOK));
    CHECK(near(gt_probe_mean(&stats), 5.0, TOLERANCE));
}

/* ---- PEV-02: the sample standard deviation (n - 1) ----
 * Dividing by n instead would give 1.4142136 and 2.0 here. */
static void test_pev02_sample_stddev(void)
{
    gt_probe_stats stats;

    fill_stats(&stats, STEADY, COUNT_OF(STEADY));
    CHECK(near(gt_probe_stddev(&stats), 1.5811388301, TOLERANCE));

    fill_stats(&stats, TEXTBOOK, COUNT_OF(TEXTBOOK));
    CHECK(near(gt_probe_stddev(&stats), 2.1380899353, TOLERANCE));
}

/* ---- PEV-03: CV is sd / mean * 100 ----
 * Five identical reads have no spread, so CV 0. */
static void test_pev03_cv_percent(void)
{
    const uint32_t identical[] = { 500, 500, 500, 500, 500 };
    gt_probe_stats stats;

    fill_stats(&stats, STEADY, COUNT_OF(STEADY));
    CHECK(near(gt_probe_cv_percent(&stats), 1.5811388301, TOLERANCE));

    fill_stats(&stats, TEXTBOOK, COUNT_OF(TEXTBOOK));
    CHECK(near(gt_probe_cv_percent(&stats), 42.7617987060, TOLERANCE));

    fill_stats(&stats, identical, COUNT_OF(identical));
    CHECK(near(gt_probe_cv_percent(&stats), 0.0, TOLERANCE));
}

/* ---- PEV-04: CV refuses too few reads or a 0 mean ----
 * 0 or 1 good reads have no spread to measure and a 0 mean can't be
 * divided by: each gives -1. Failed reads between good ones change
 * nothing: STEADY with errors mixed in still gives 1.5811388%. */
static void test_pev04_cv_refuses_bad_input(void)
{
    const uint32_t one_read[] = { 100 };
    const uint32_t zeros[] = { 0, 0 };
    gt_probe_stats stats;

    gt_probe_stats_init(&stats);
    CHECK(near(gt_probe_cv_percent(&stats), -1.0, TOLERANCE));

    fill_stats(&stats, one_read, COUNT_OF(one_read));
    CHECK(near(gt_probe_cv_percent(&stats), -1.0, TOLERANCE));

    fill_stats(&stats, zeros, COUNT_OF(zeros));
    CHECK(near(gt_probe_cv_percent(&stats), -1.0, TOLERANCE));

    gt_probe_stats_init(&stats);
    /* Invariant: STEADY[0..index-1] are folded in, each followed by an error. */
    for (int index = 0; index < COUNT_OF(STEADY); index++) {
        gt_probe_stats_add_good(&stats, STEADY[index]);
        gt_probe_stats_add_error(&stats);
    }
    CHECK(near(gt_probe_cv_percent(&stats), 1.5811388301, TOLERANCE));
}

/* ---- PEV-05: CV stays precise near the 16-bit top ----
 * {65530,65535,65532}: mean 65532.3333; squared deviations sum to 12.6667;
 * sample variance 6.3333; sd 2.5166115; CV 0.0038402592%. The running
 * sum of squares is about 1.3e10 here, so this catches lost precision. */
static void test_pev05_cv_large_counts(void)
{
    const uint32_t near_full_scale[] = { 65530, 65535, 65532 };
    gt_probe_stats stats;

    fill_stats(&stats, near_full_scale, COUNT_OF(near_full_scale));
    CHECK(near(gt_probe_mean(&stats), 65532.3333333333, TOLERANCE));
    CHECK(near(gt_probe_cv_percent(&stats), 0.0038402592, TOLERANCE));
}

/* ---- PEV-06: repeatability passes only below limit ----
 * DESIGN.md: CV < 2% light, < 5% soil. STEADY's 1.58% passes light;
 * exactly 2.0% fails it. Soil {1000,1100,900,1000}: mean 1000, sd
 * sqrt(20000/3) = 81.6496581, CV 8.1649658%, which fails 5%. */
static void test_pev06_repeatability_verdict(void)
{
    const uint32_t soil_spread[] = { 1000, 1100, 900, 1000 };
    gt_probe_stats stats;

    fill_stats(&stats, STEADY, COUNT_OF(STEADY));
    CHECK_EQ(gt_probe_repeat_passes(gt_probe_cv_percent(&stats), 2.0), 1);
    CHECK_EQ(gt_probe_repeat_passes(2.0, 2.0), 0);
    CHECK_EQ(gt_probe_repeat_passes(1.99, 2.0), 1);

    fill_stats(&stats, soil_spread, COUNT_OF(soil_spread));
    CHECK(near(gt_probe_cv_percent(&stats), 8.1649658093, TOLERANCE));
    CHECK_EQ(gt_probe_repeat_passes(gt_probe_cv_percent(&stats), 5.0), 0);
    CHECK_EQ(gt_probe_repeat_passes(4.99, 5.0), 1);
}

/* ---- PEV-07: % error against the reference ----
 * (measured - reference) / reference * 100: 110 vs 100 is +10, 80 vs 100
 * is -20. Light: raw 600 is 600 / 1.2 = 500 lux, against a 400 lux meter
 * reading that is +25. A 0 reference gives 0 (parse_opts refuses it). */
static void test_pev07_error_percent(void)
{
    CHECK(near(gt_probe_error_percent(110.0, 100.0), 10.0, TOLERANCE));
    CHECK(near(gt_probe_error_percent(80.0, 100.0), -20.0, TOLERANCE));
    CHECK(near(gt_probe_error_percent(600.0 / 1.2, 400.0), 25.0, TOLERANCE));
    CHECK(near(gt_probe_error_percent(50.0, 0.0), 0.0, TOLERANCE));
}

/* ---- PEV-08: accuracy passes within +/-20 inclusive ----
 * DESIGN.md: "within +/-20% of the reference". +20 and -20 pass; +20.01
 * and -25 fail. */
static void test_pev08_accuracy_verdict(void)
{
    CHECK_EQ(gt_probe_accuracy_passes(20.0, 20.0), 1);
    CHECK_EQ(gt_probe_accuracy_passes(-20.0, 20.0), 1);
    CHECK_EQ(gt_probe_accuracy_passes(0.0, 20.0), 1);
    CHECK_EQ(gt_probe_accuracy_passes(20.01, 20.0), 0);
    CHECK_EQ(gt_probe_accuracy_passes(-25.0, 20.0), 0);
}

static const test_case_t tests[] = {
    {"PEV-01", "the mean of the good reads", test_pev01_mean},
    {"PEV-02", "the sample standard deviation (n - 1)", test_pev02_sample_stddev},
    {"PEV-03", "CV is sd / mean * 100", test_pev03_cv_percent},
    {"PEV-04", "CV refuses too few reads or a 0 mean", test_pev04_cv_refuses_bad_input},
    {"PEV-05", "CV stays precise near the 16-bit top", test_pev05_cv_large_counts},
    {"PEV-06", "repeatability passes only below limit", test_pev06_repeatability_verdict},
    {"PEV-07", "% error against the reference", test_pev07_error_percent},
    {"PEV-08", "accuracy passes within +/-20 inclusive", test_pev08_accuracy_verdict},
};

int main(void)
{
    return RUN_TESTS(tests);
}
