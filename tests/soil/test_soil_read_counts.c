/* Unit tests for the seesaw soil driver's read totals
 * (src/soil/soil_sensor.c) against a fake bus: gt_soil_read_counts, as
 * gt_soil_read fills it.
 *
 * Purpose: the soil i2c_stats line (DESIGN.md "I2C read failure rate") is
 * built from these totals, so prove what they count: attempted reads of
 * the initialized sensor meant to produce a sample, not bus transactions.
 * One gt_soil_read is one read however many retries it takes; first_fail
 * says its first attempt failed (a read error or the seesaw's 0xFFFF error
 * value); failed says every attempt did. gt_soil_reinit, the offline
 * probe, is not a sample read and never counts. Also NULL handling. Run
 * under make test / asan / memcheck. Implements SRC-01 through SRC-06.
 * Reading itself is in test_soil_read.c, reinit in test_soil_reinit.c.
 *
 * What these tests cannot prove: that the loop logs these totals at the
 * right moments (test_soil_loop_stats.c, SLT-08/09) or real bus failure
 * rates (the soak on the Pi). */
#include <stdint.h>

#include "check.h"
#include "fake_i2c.h"
#include "soil_sensor.h"

/* Marker for "the driver must not have written to raw_out". */
#define UNTOUCHED 0xDEADBEEFu

/* Reset `f`, script the seesaw's ID byte, and open a sensor on it; the init
 * traffic is left in `f`. */
static gt_soil_sensor *open_on(fake_i2c *f)
{
    gt_i2c_bus bus = fake_i2c_bus(f);
    const uint8_t hw_id[] = { GT_SEESAW_HW_ID_CODE };
    fake_i2c_push_read(f, hw_id, sizeof hw_id);
    return gt_soil_open_bus(bus);
}

/* The sensor's totals right now. gt_i2c_read_counts (i2c_device.h) is a
 * struct of three uint32_t counters: reads, first_fail and failed. The
 * 99s show whether gt_soil_read_counts wrote anything. */
static gt_i2c_read_counts counts_of(const gt_soil_sensor *s)
{
    gt_i2c_read_counts counts = { .reads = 99, .first_fail = 99, .failed = 99 };
    gt_soil_read_counts(s, &counts);
    return counts;
}

/* ---- SRC-01: a good read counts one read, no failures ----
 * A fresh sensor starts at 0 / 0 / 0 (opening reads the ID byte, which is
 * not a sample read); one read that works first time makes it 1 / 0 / 0. */
static void test_src01_good_read_counts_one(void)
{
    fake_i2c f;
    gt_soil_sensor *s = open_on(&f);
    gt_i2c_read_counts counts = counts_of(s);
    CHECK_EQ(counts.reads, 0);
    CHECK_EQ(counts.first_fail, 0);
    CHECK_EQ(counts.failed, 0);

    const uint8_t data[] = { 0x01, 0x90 };
    fake_i2c_push_read(&f, data, sizeof data);
    uint32_t raw = UNTOUCHED;
    CHECK_EQ(gt_soil_read(s, &raw), GT_OK);

    counts = counts_of(s);
    CHECK_EQ(counts.reads, 1);
    CHECK_EQ(counts.first_fail, 0);
    CHECK_EQ(counts.failed, 0);

    gt_soil_close(s);
}

/* ---- SRC-02: a recovered retry is one read, first_fail 1 ----
 * The first attempt's read fails and the retry works: the bus saw 2 data
 * reads, but it is one attempted read, so 1 / 1 / 0. */
static void test_src02_retry_is_not_a_new_read(void)
{
    fake_i2c f;
    gt_soil_sensor *s = open_on(&f);
    const uint8_t data[] = { 0x01, 0x90 };
    fake_i2c_push_read(&f, data, sizeof data);
    int reads_after_open = f.read_calls;
    f.fail_reads = 1;

    uint32_t raw = UNTOUCHED;
    CHECK_EQ(gt_soil_read(s, &raw), GT_OK);
    CHECK_EQ(f.read_calls - reads_after_open, 2);

    gt_i2c_read_counts counts = counts_of(s);
    CHECK_EQ(counts.reads, 1);
    CHECK_EQ(counts.first_fail, 1);
    CHECK_EQ(counts.failed, 0);

    gt_soil_close(s);
}

/* ---- SRC-03: exhausted retries count one failed read ----
 * Every attempt fails: the bus saw 1 + GT_SOIL_RETRIES data reads, the
 * driver counts one read that failed first time and failed in the end:
 * 1 / 1 / 1. */
static void test_src03_exhausted_counts_one_failed(void)
{
    fake_i2c f;
    gt_soil_sensor *s = open_on(&f);
    int reads_after_open = f.read_calls;
    f.fail_reads = 1 + GT_SOIL_RETRIES;

    uint32_t raw = UNTOUCHED;
    CHECK_EQ(gt_soil_read(s, &raw), GT_ERR_IO);
    CHECK_EQ(f.read_calls - reads_after_open, 1 + GT_SOIL_RETRIES);

    gt_i2c_read_counts counts = counts_of(s);
    CHECK_EQ(counts.reads, 1);
    CHECK_EQ(counts.first_fail, 1);
    CHECK_EQ(counts.failed, 1);

    gt_soil_close(s);
}

/* ---- SRC-04: a 0xFFFF reply is a failed first attempt ----
 * The seesaw answers but reports its error value, then a real reading on
 * the retry: the bus transfer worked, but the attempt produced no sample,
 * so it counts as a first-attempt failure: 1 / 1 / 0. */
static void test_src04_error_value_is_first_fail(void)
{
    fake_i2c f;
    gt_soil_sensor *s = open_on(&f);
    const uint8_t data[] = { 0xFF, 0xFF, 0x01, 0x90 };
    fake_i2c_push_read(&f, data, sizeof data);

    uint32_t raw = UNTOUCHED;
    CHECK_EQ(gt_soil_read(s, &raw), GT_OK);
    CHECK_EQ(raw, 400);

    gt_i2c_read_counts counts = counts_of(s);
    CHECK_EQ(counts.reads, 1);
    CHECK_EQ(counts.first_fail, 1);
    CHECK_EQ(counts.failed, 0);

    gt_soil_close(s);
}

/* ---- SRC-05: NULL sensor gives zeros; NULL out is safe ----
 * A NULL sensor (not open) reports 0 / 0 / 0 over whatever was there; a
 * NULL counts_out is ignored. A read rejected for a NULL raw_out is not
 * an attempted read, so it isn't counted. */
static void test_src05_null_args(void)
{
    gt_i2c_read_counts counts = counts_of(NULL);
    CHECK_EQ(counts.reads, 0);
    CHECK_EQ(counts.first_fail, 0);
    CHECK_EQ(counts.failed, 0);

    fake_i2c f;
    gt_soil_sensor *s = open_on(&f);
    gt_soil_read_counts(s, NULL);
    CHECK_EQ(gt_soil_read(s, NULL), GT_ERR_INVAL);
    CHECK_EQ(counts_of(s).reads, 0);

    gt_soil_close(s);
}

/* ---- SRC-06: reinit (the offline probe) is never counted ----
 * One counted read (1 / 0 / 0), then a reinit that works (it reads the ID
 * byte) and one that is NACKed: neither is a sample read, so the totals
 * stay 1 / 0 / 0. */
static void test_src06_reinit_not_counted(void)
{
    fake_i2c f;
    gt_soil_sensor *s = open_on(&f);
    const uint8_t data[] = { 0x01, 0x90 };
    fake_i2c_push_read(&f, data, sizeof data);
    uint32_t raw = UNTOUCHED;
    CHECK_EQ(gt_soil_read(s, &raw), GT_OK);

    const uint8_t hw_id[] = { GT_SEESAW_HW_ID_CODE };
    fake_i2c_push_read(&f, hw_id, sizeof hw_id);
    CHECK_EQ(gt_soil_reinit(s), GT_OK);
    f.fail_writes = 1;
    CHECK_EQ(gt_soil_reinit(s), GT_ERR_IO);

    gt_i2c_read_counts counts = counts_of(s);
    CHECK_EQ(counts.reads, 1);
    CHECK_EQ(counts.first_fail, 0);
    CHECK_EQ(counts.failed, 0);

    gt_soil_close(s);
}

static const test_case_t tests[] = {
    {"SRC-01", "a good read counts one read, no failures", test_src01_good_read_counts_one},
    {"SRC-02", "a recovered retry is one read, first_fail 1", test_src02_retry_is_not_a_new_read},
    {"SRC-03", "exhausted retries count one failed read", test_src03_exhausted_counts_one_failed},
    {"SRC-04", "a 0xFFFF reply is a failed first attempt", test_src04_error_value_is_first_fail},
    {"SRC-05", "NULL sensor gives zeros; NULL out is safe", test_src05_null_args},
    {"SRC-06", "reinit (the offline probe) is never counted", test_src06_reinit_not_counted},
};

int main(void)
{
    return RUN_TESTS(tests);
}
