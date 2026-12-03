/* Unit tests for the shared I2C driver open (src/common/i2c_device.c):
 * gt_i2c_device_open.
 *
 * Purpose: the soil and light drivers both open the same way: take
 * ownership of a bus, allocate their state, run their chip's init, and on
 * any failure close the bus so the caller never has to clean up. This
 * proves the one shared open stores the bus as the state's first member,
 * runs init exactly once on it, and closes the bus exactly once on every
 * failure. Uses a made-up device and init, not a real driver's (SSO and LSO
 * pin those). Run under make test / asan / memcheck, so leaks and
 * double-closes also fail. Implements IDO-01 through IDO-04. Re-running
 * init is in test_i2c_device_reinit.c.
 *
 * What these tests cannot prove: that a real chip starts. That needs the Pi. */
#include <stdlib.h>

#include "check.h"
#include "fake_i2c.h"
#include "i2c_device.h"

/* A made-up driver state; like every driver's, the bus is the first member. */
typedef struct {
    gt_i2c_bus bus;
    int        extra_field;   /* proves state_size, not just the bus, is allocated */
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

/* Close the bus and free the state, as a driver's close would. */
static void sample_close(sample_device *device)
{
    device->bus.ops->close(device->bus.ctx);
    free(device);
}

/* ---- IDO-01: a good init returns state holding the bus ----
 * Init ran once, on this bus; the bus is the first member and stays open. */
static void test_ido01_good_init_returns_state(void)
{
    fake_i2c f;
    gt_i2c_bus bus = fake_i2c_bus(&f);
    init_call_count = 0;

    sample_device *device = gt_i2c_device_open(bus, sizeof(sample_device), sample_init);
    CHECK(device != NULL);
    CHECK_EQ(init_call_count, 1);
    CHECK_EQ(f.write_calls, 1);
    CHECK_EQ(f.written[0], SAMPLE_INIT_BYTE);
    CHECK(device != NULL && device->bus.ops == bus.ops && device->bus.ctx == bus.ctx);
    CHECK_EQ(f.closed, 0);

    if (device != NULL) {
        device->extra_field = 1;   /* the whole struct is writable (asan checks) */
        sample_close(device);
    }
    CHECK_EQ(f.closed, 1);
}

/* ---- IDO-02: a failed init closes the bus once ----
 * The chip NACKs: NULL, and the bus is closed exactly once. */
static void test_ido02_failed_init_closes_bus(void)
{
    fake_i2c f;
    gt_i2c_bus bus = fake_i2c_bus(&f);
    f.fail_writes = 1;
    init_call_count = 0;

    CHECK(gt_i2c_device_open(bus, sizeof(sample_device), sample_init) == NULL);
    CHECK_EQ(init_call_count, 1);
    CHECK_EQ(f.closed, 1);
}

/* ---- IDO-03: a bus with no ops is rejected ----
 * Nothing to close and nothing to init through. */
static void test_ido03_no_ops_rejected(void)
{
    gt_i2c_bus bus = { NULL, NULL };
    init_call_count = 0;

    CHECK(gt_i2c_device_open(bus, sizeof(sample_device), sample_init) == NULL);
    CHECK_EQ(init_call_count, 0);
}

/* ---- IDO-04: state too small for the bus is rejected ----
 * The bus must fit as the first member; init never runs and the bus is
 * still closed exactly once, since open took ownership of it. */
static void test_ido04_too_small_state_rejected(void)
{
    fake_i2c f;
    gt_i2c_bus bus = fake_i2c_bus(&f);
    init_call_count = 0;

    CHECK(gt_i2c_device_open(bus, sizeof(gt_i2c_bus) - 1, sample_init) == NULL);
    CHECK_EQ(init_call_count, 0);
    CHECK_EQ(f.closed, 1);
}

static const test_case_t tests[] = {
    {"IDO-01", "a good init returns state holding the bus", test_ido01_good_init_returns_state},
    {"IDO-02", "a failed init closes the bus once", test_ido02_failed_init_closes_bus},
    {"IDO-03", "a bus with no ops is rejected", test_ido03_no_ops_rejected},
    {"IDO-04", "state too small for the bus is rejected", test_ido04_too_small_state_rejected},
};

int main(void)
{
    return RUN_TESTS(tests);
}
