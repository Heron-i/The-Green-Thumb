/* Unit tests for the BH1750 driver's uncounted read
 * (src/light/light_sensor.c) against a fake bus: gt_light_read_uncounted.
 *
 * Purpose: the light loop's offline probe first checks that the chip
 * answers, with a read whose value it throws away (the chip may have lost
 * its mode). That read isn't meant to produce a sample, so it must not
 * reach the i2c_stats totals (DESIGN.md "I2C read failure rate"). Prove it
 * reads and retries exactly like gt_light_read, never changes the totals,
 * and that gt_light_read still counts afterwards. Run under make test /
 * asan / memcheck. Implements LRU-01 through LRU-03.
 *
 * What these tests cannot prove: that the probe uses it (test_light_loop.c,
 * LLP-20). */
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

/* The sensor's read total. gt_i2c_read_counts (i2c_device.h) is a struct
 * of three uint32_t counters: reads, first_fail and failed. */
static gt_i2c_read_counts counts_of(const gt_light_sensor *s)
{
    gt_i2c_read_counts counts = { 0 };
    gt_light_read_counts(s, &counts);
    return counts;
}

/* ---- LRU-01: reads and retries like gt_light_read ----
 * A good read decodes big-endian (0x01 0x2C = 300); a transient failure is
 * retried after the same gap and recovers; exhausted retries give
 * GT_ERR_IO after 1 + GT_LIGHT_RETRIES attempts with raw_out untouched. */
static void test_lru01_reads_and_retries_like_read(void)
{
    fake_i2c f;
    gt_light_sensor *s = open_on(&f);
    const uint8_t data[] = { 0x01, 0x2C };
    uint32_t raw = UNTOUCHED;

    fake_i2c_push_read(&f, data, sizeof data);
    CHECK_EQ(gt_light_read_uncounted(s, &raw), GT_OK);
    CHECK_EQ(raw, 300);

    fake_i2c_push_read(&f, data, sizeof data);
    int reads_before = f.read_calls;
    uint32_t slept_before = f.slept_ms_total;
    f.fail_reads = 1;
    raw = UNTOUCHED;
    CHECK_EQ(gt_light_read_uncounted(s, &raw), GT_OK);
    CHECK_EQ(raw, 300);
    CHECK_EQ(f.read_calls - reads_before, 2);
    CHECK_EQ(f.slept_ms_total - slept_before, GT_LIGHT_RETRY_GAP_MS);

    reads_before = f.read_calls;
    f.fail_reads = 1 + GT_LIGHT_RETRIES;
    raw = UNTOUCHED;
    CHECK_EQ(gt_light_read_uncounted(s, &raw), GT_ERR_IO);
    CHECK_EQ(raw, UNTOUCHED);
    CHECK_EQ(f.read_calls - reads_before, 1 + GT_LIGHT_RETRIES);

    gt_light_close(s);
}

/* ---- LRU-02: never changes the totals; read still counts ----
 * The three reads of LRU-01 (good, recovered, exhausted) leave the totals
 * at 0 / 0 / 0. A gt_light_read afterwards still counts: 1 / 0 / 0. */
static void test_lru02_totals_unchanged_read_counts(void)
{
    fake_i2c f;
    gt_light_sensor *s = open_on(&f);
    const uint8_t data[] = { 0x01, 0x2C };
    uint32_t raw = UNTOUCHED;

    fake_i2c_push_read(&f, data, sizeof data);
    CHECK_EQ(gt_light_read_uncounted(s, &raw), GT_OK);
    fake_i2c_push_read(&f, data, sizeof data);
    f.fail_reads = 1;
    CHECK_EQ(gt_light_read_uncounted(s, &raw), GT_OK);
    f.fail_reads = 1 + GT_LIGHT_RETRIES;
    CHECK_EQ(gt_light_read_uncounted(s, &raw), GT_ERR_IO);

    gt_i2c_read_counts counts = counts_of(s);
    CHECK_EQ(counts.reads, 0);
    CHECK_EQ(counts.first_fail, 0);
    CHECK_EQ(counts.failed, 0);

    fake_i2c_push_read(&f, data, sizeof data);
    CHECK_EQ(gt_light_read(s, &raw), GT_OK);
    counts = counts_of(s);
    CHECK_EQ(counts.reads, 1);
    CHECK_EQ(counts.first_fail, 0);
    CHECK_EQ(counts.failed, 0);

    gt_light_close(s);
}

/* ---- LRU-03: NULL arguments are rejected ----
 * Rejected without touching the bus or raw_out. */
static void test_lru03_null_args(void)
{
    fake_i2c f;
    gt_light_sensor *s = open_on(&f);
    uint32_t raw = UNTOUCHED;

    CHECK_EQ(gt_light_read_uncounted(NULL, &raw), GT_ERR_INVAL);
    CHECK_EQ(gt_light_read_uncounted(s, NULL), GT_ERR_INVAL);
    CHECK_EQ(f.read_calls, 0);
    CHECK_EQ(raw, UNTOUCHED);

    gt_light_close(s);
}

static const test_case_t tests[] = {
    {"LRU-01", "reads and retries like gt_light_read", test_lru01_reads_and_retries_like_read},
    {"LRU-02", "never changes the totals; read still counts", test_lru02_totals_unchanged_read_counts},
    {"LRU-03", "NULL arguments are rejected", test_lru03_null_args},
};

int main(void)
{
    return RUN_TESTS(tests);
}
