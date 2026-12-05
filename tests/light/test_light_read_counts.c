/* Unit tests for the BH1750 driver's read totals (src/light/light_sensor.c)
 * against a fake bus: gt_light_read_counts, as gt_light_read fills it.
 *
 * Purpose: the i2c_stats line (DESIGN.md "I2C read failure rate") is built
 * from these totals, so prove what they count: attempted reads of the
 * initialized sensor meant to produce a sample, not bus transactions. One
 * gt_light_read is one read however many retries it takes; first_fail
 * says its first transaction failed; failed says every one did. Also NULL
 * handling. Run under make test / asan / memcheck. Implements LRC-01
 * through LRC-04. Reading itself is in test_light_read.c; the read that
 * isn't counted (the offline probe's) is in test_light_read_uncounted.c.
 *
 * What these tests cannot prove: that the loop logs these totals at the
 * right moments (test_light_loop.c, LLP-20) or real bus failure rates (the
 * soak on the Pi). */
#include <stdint.h>

#include "check.h"
#include "fake_i2c.h"
#include "light_sensor.h"

/* Marker for "the driver must not have written to raw_out". */
#define UNTOUCHED 0xDEADBEEFu

/* Reset `f` and open a sensor on it; the init traffic is left in `f`. */
static gt_light_sensor *open_on(fake_i2c *f)
{
    return gt_light_open_bus(fake_i2c_bus(f));
}

/* The sensor's totals right now. gt_i2c_read_counts (i2c_device.h) is a
 * struct of three uint32_t counters: reads, first_fail and failed. */
static gt_i2c_read_counts counts_of(const gt_light_sensor *s)
{
    gt_i2c_read_counts counts = { .reads = 99, .first_fail = 99, .failed = 99 };
    gt_light_read_counts(s, &counts);
    return counts;
}

/* ---- LRC-01: a good read counts one read, no failures ----
 * A fresh sensor starts at 0 / 0 / 0; one read that works first time
 * makes it 1 / 0 / 0. */
static void test_lrc01_good_read_counts_one(void)
{
    fake_i2c f;
    gt_light_sensor *s = open_on(&f);
    gt_i2c_read_counts counts = counts_of(s);
    CHECK_EQ(counts.reads, 0);
    CHECK_EQ(counts.first_fail, 0);
    CHECK_EQ(counts.failed, 0);

    const uint8_t data[] = { 0x01, 0x2C };
    fake_i2c_push_read(&f, data, sizeof data);
    uint32_t raw = UNTOUCHED;
    CHECK_EQ(gt_light_read(s, &raw), GT_OK);

    counts = counts_of(s);
    CHECK_EQ(counts.reads, 1);
    CHECK_EQ(counts.first_fail, 0);
    CHECK_EQ(counts.failed, 0);

    gt_light_close(s);
}

/* ---- LRC-02: a recovered retry is one read, first_fail 1 ----
 * The first transaction fails and the retry works: the bus saw 2 reads,
 * but it is one attempted read, so 1 / 1 / 0. */
static void test_lrc02_retry_is_not_a_new_read(void)
{
    fake_i2c f;
    gt_light_sensor *s = open_on(&f);
    const uint8_t data[] = { 0x01, 0x2C };
    fake_i2c_push_read(&f, data, sizeof data);
    f.fail_reads = 1;

    uint32_t raw = UNTOUCHED;
    CHECK_EQ(gt_light_read(s, &raw), GT_OK);
    CHECK_EQ(f.read_calls, 2);

    gt_i2c_read_counts counts = counts_of(s);
    CHECK_EQ(counts.reads, 1);
    CHECK_EQ(counts.first_fail, 1);
    CHECK_EQ(counts.failed, 0);

    gt_light_close(s);
}

/* ---- LRC-03: exhausted retries count one failed read ----
 * Every transaction fails: the bus saw 1 + GT_LIGHT_RETRIES reads, the
 * driver counts one read that failed first time and failed in the end:
 * 1 / 1 / 1. */
static void test_lrc03_exhausted_counts_one_failed(void)
{
    fake_i2c f;
    gt_light_sensor *s = open_on(&f);
    f.fail_reads = 1 + GT_LIGHT_RETRIES;

    uint32_t raw = UNTOUCHED;
    CHECK_EQ(gt_light_read(s, &raw), GT_ERR_IO);
    CHECK_EQ(f.read_calls, 1 + GT_LIGHT_RETRIES);

    gt_i2c_read_counts counts = counts_of(s);
    CHECK_EQ(counts.reads, 1);
    CHECK_EQ(counts.first_fail, 1);
    CHECK_EQ(counts.failed, 1);

    gt_light_close(s);
}

/* ---- LRC-04: NULL sensor gives zeros; NULL out is safe ----
 * A NULL sensor (not open) reports 0 / 0 / 0 over whatever was there; a
 * NULL counts_out is ignored. A read rejected for a NULL raw_out is not
 * an attempted read, so it isn't counted. */
static void test_lrc04_null_args(void)
{
    gt_i2c_read_counts counts = counts_of(NULL);
    CHECK_EQ(counts.reads, 0);
    CHECK_EQ(counts.first_fail, 0);
    CHECK_EQ(counts.failed, 0);

    fake_i2c f;
    gt_light_sensor *s = open_on(&f);
    gt_light_read_counts(s, NULL);
    CHECK_EQ(gt_light_read(s, NULL), GT_ERR_INVAL);
    CHECK_EQ(counts_of(s).reads, 0);

    gt_light_close(s);
}

static const test_case_t tests[] = {
    {"LRC-01", "a good read counts one read, no failures", test_lrc01_good_read_counts_one},
    {"LRC-02", "a recovered retry is one read, first_fail 1", test_lrc02_retry_is_not_a_new_read},
    {"LRC-03", "exhausted retries count one failed read", test_lrc03_exhausted_counts_one_failed},
    {"LRC-04", "NULL sensor gives zeros; NULL out is safe", test_lrc04_null_args},
};

int main(void)
{
    return RUN_TESTS(tests);
}
