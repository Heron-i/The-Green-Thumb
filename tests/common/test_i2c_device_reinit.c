/* Unit tests for the shared I2C driver re-init (src/common/i2c_device.c):
 * gt_i2c_device_reinit.
 *
 * Purpose: the soil and light drivers both re-run their chip's init on an
 * already-open sensor (DESIGN.md failure-mode table, "Sensor replugged or
 * browned out" row). This proves the one shared reinit runs init once on
 * the state's bus, returns init's result, never closes the bus (the sensor
 * is still the caller's), and rejects NULL state. Uses a made-up device
 * and init (SSI and LSI pin the real drivers). Run under make test / asan /
 * memcheck. Implements IDR-01 through IDR-03. Opening is in
 * test_i2c_device_open.c.
 *
 * What these tests cannot prove: that a real replugged chip comes back.
 * That needs the Pi. */
#include <stdlib.h>

#include "check.h"
#include "fake_i2c.h"
#include "i2c_device.h"

/* A made-up driver state; like every driver's, the bus is the first member. */
typedef struct {
    gt_i2c_bus bus;
} sample_device;

#define SAMPLE_INIT_BYTE 0xA5u

/* How many times sample_init ran; reset by each test. */
static int init_call_count;

/* A made-up init: writes one byte, so the fake shows which bus it ran on,
 * and returns the write's status (a NACK makes init fail). */
static gt_status sample_init(const gt_i2c_bus *bus)
{
    const uint8_t init_byte = SAMPLE_INIT_BYTE;
    init_call_count++;
    return bus->ops->write(bus->ctx, &init_byte, 1);
}

/* ---- IDR-01: reinit runs init on the state's bus ----
 * GT_OK, init ran once more on the same bus, and the bus stays open. */
static void test_idr01_reinit_runs_init(void)
{
    fake_i2c f;
    sample_device device = { fake_i2c_bus(&f) };
    init_call_count = 0;

    CHECK_EQ(gt_i2c_device_reinit(&device, sample_init), GT_OK);
    CHECK_EQ(init_call_count, 1);
    CHECK_EQ(f.write_calls, 1);
    CHECK_EQ(f.written[0], SAMPLE_INIT_BYTE);
    CHECK_EQ(f.closed, 0);
}

/* ---- IDR-02: a failed reinit keeps the bus open ----
 * Init's GT_ERR_IO comes back, and unlike a failed open nothing is closed:
 * the caller can probe again later. */
static void test_idr02_failed_reinit_keeps_bus(void)
{
    fake_i2c f;
    sample_device device = { fake_i2c_bus(&f) };
    f.fail_writes = 1;
    init_call_count = 0;

    CHECK_EQ(gt_i2c_device_reinit(&device, sample_init), GT_ERR_IO);
    CHECK_EQ(init_call_count, 1);
    CHECK_EQ(f.closed, 0);
}

/* ---- IDR-03: reinit of NULL state is rejected ----
 * Rejected rather than dereferenced; init never runs. */
static void test_idr03_reinit_null_rejected(void)
{
    init_call_count = 0;

    CHECK_EQ(gt_i2c_device_reinit(NULL, sample_init), GT_ERR_INVAL);
    CHECK_EQ(init_call_count, 0);
}

static const test_case_t tests[] = {
    {"IDR-01", "reinit runs init on the state's bus", test_idr01_reinit_runs_init},
    {"IDR-02", "a failed reinit keeps the bus open", test_idr02_failed_reinit_keeps_bus},
    {"IDR-03", "reinit of NULL state is rejected", test_idr03_reinit_null_rejected},
};

int main(void)
{
    return RUN_TESTS(tests);
}
